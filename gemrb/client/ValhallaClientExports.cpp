// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// client.wasm (fork/CLIENT.md §2, M5): GemRB itself as Valhalla's client module. The engine
// starts as gemrb-client does (the GUI scripts, the "fb" software video driver), with a
// PresentationClient fed from the host's imports instead of a socket:
//
// - valhalla_init: the engine from the ROM's files (client/gemrb.cfg), a framebuffer in declared
//   scratch memory sized for the display;
// - valhalla_update (tick_hz): the events and the latest view into the mirror world, the seat's
//   pad, pointer and keys into the GUI's events, the GUI's commands out;
// - valhalla_render (display rate): one engine frame (Interface::RunFrame) at a presentation clock
//   that runs on between ticks, presented with fb_present.
//
// Everything here is the view: nothing feeds back into the simulation except the commands.

#include "CacheDir.h"
#include "ClientPresenter.h"
#include "ClientWorld.h"
#include "Command.h"
#include "Game.h"
#include "Interface.h"
#include "InterfaceConfig.h"
#include "PresentationClient.h"
#include "SaveGameIterator.h"
#include "ValhallaExports.h" // the import declarations, VALHALLA_IMPORT/EXPORT
#include "ValhallaServer.h"

#include "Audio/MixerOutput.h"
#include "Input/HostInput.h"
#include "Logging/Logging.h"
#include "Strings/StringConversion.h"
#include "Video/FramebufferHost.h"
#include "Video/Video.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

using namespace GemRB;

extern "C"
{
	VALHALLA_IMPORT(session_player)
	int32_t vh_session_player(void);
	VALHALLA_IMPORT(command_send)
	void vh_command_send(const void* data, size_t length);
	VALHALLA_IMPORT(view_read)
	int32_t vh_view_read(void* dst, size_t cap);
	VALHALLA_IMPORT(view_tick)
	int64_t vh_view_tick(void);
	VALHALLA_IMPORT(event_recv)
	int32_t vh_event_recv(void* dst, size_t cap);
	VALHALLA_IMPORT(display_size)
	int32_t vh_display_size(uint32_t* w, uint32_t* h);
	VALHALLA_IMPORT(fb_present)
	void vh_fb_present(const void* rgba, uint32_t w, uint32_t h);
	VALHALLA_IMPORT(scratch)
	void vh_scratch(const void* ptr, size_t length);
	VALHALLA_IMPORT(input)
	int32_t vh_input_raw(int32_t player, void* out16);
	VALHALLA_IMPORT(pointer)
	int32_t vh_pointer_raw(int32_t player, void* out16);
	VALHALLA_IMPORT(keys)
	int32_t vh_keys_raw(int32_t player, void* out32);
	VALHALLA_IMPORT(touches)
	int32_t vh_touches_raw(void* out, int32_t cap);
	VALHALLA_IMPORT(audio_stream_track)
	int32_t vh_audio_stream_track(int32_t track, const int16_t* stereo, uint32_t frames);
}

namespace {

// the manifest's display: logical_size is the safe area pointers are measured in, max_size the
// largest frame fb_present takes (platforms/wasm/valhalla/manifest.toml)
constexpr int LogicalW = 640;
constexpr int LogicalH = 480;
constexpr int MaxW = 1920;
constexpr int MaxH = 1080;
// Valhalla's command_max default; the manifest may raise it to 1024
constexpr size_t CommandMax = 1024;
// the manifest's [[audio.tracks]]: effects (sounds, ambients, speech) first, then music
constexpr int32_t EffectsTrack = 0;
constexpr int32_t MusicTrack = 1;
// audio queued ahead of the host's mixer, so a late tick does not leave a gap (it buffers 0.5 s)
constexpr uint32_t AudioLeadFrames = MixerOutput::Rate / 10;

class HostLogWriter : public Logger::LogWriter {
public:
	using LogWriter::LogWriter;
	void WriteLogMessage(const Logger::LogMessage& msg) override
	{
		if (msg.level > level) return;
		const std::string line = fmt::format("[{}] {}", msg.owner, msg.message);
		vh_log(line.data(), line.size());
	}
};

void HostLog(const std::string& line)
{
	vh_log(line.data(), line.size());
}

// The mirror of the server's game, as ClientPlay keeps it, fed by valhalla_update.
class ValhallaPlay : public PresentationClient {
public:
	void GameEntered(Game& game) override
	{
		// a game the session loaded in play replaces the one the mirrors lived in: they and the
		// presenter's maps went with it, and the new game restarted the global IDs
		if (entered) { // (the new game may sit where the old one was)
			presenter.reset();
			presenter = std::make_unique<ClientPresenter>();
		}
		entered = &game;
		applied = 0;
		// whatever the GUI queued for the local game it made is not the server's business
		CommandQueue& queue = game.GetCommandQueue();
		queue.Clear();
		queue.networked = true;
	}

	bool Running() const override { return true; }

	bool SendSessionCommand(const Command& cmd) override
	{
		if (sessionCommands.size() >= 8) return false; // a player hammering save
		sessionCommands.push_back(cmd);
		return true;
	}

	void Frame(Game* game, tick_t now) override
	{
		if (!game || game != entered) return; // still in the GUI's start screens
		if (world.HasView() && world.Views() != applied) {
			applied = world.Views();
			presenter->Apply(world, *game);
		}
		if (!world.HasView()) return;
		// sounds, text and overhead text of the ticks the views showed, then the details
		presenter->PresentEvents(world.TakeEvents());
		// a chapter screen pauses the game until a player closes it: this seat's GUI shows it
		presenter->PresentTextScreen(world, *game);
		const std::vector<uint32_t> changed = world.TakeChangedDetails();
		if (!changed.empty()) presenter->ApplyDetails(world, *game, changed);
		presenter->Interpolate(world, world.Alpha(now, tickMs));
	}

	/** The commands the GUI queued, as one list of at most maxBytes (the rest waits). */
	std::vector<uint8_t> TakeCommands(size_t maxBytes)
	{
		std::vector<uint8_t> list;
		// the session's own (saving, loading) first, alone: they need no game here
		if (!sessionCommands.empty()) {
			list = SerializeCommands({ sessionCommands.front() });
			sessionCommands.erase(sessionCommands.begin());
			if (list.size() <= maxBytes) return list;
			list.clear();
		}
		Game* game = core ? core->GetGame() : nullptr;
		if (!game || game != entered) return list;
		CommandQueue& queue = game->GetCommandQueue();
		if (!queue.Pending()) return list;
		std::vector<Command> pending = queue.PendingCommands();
		size_t take = std::min<size_t>(pending.size(), Valhalla::MaxCommandsPerSubmit);
		while (take > 0) {
			list = SerializeCommands(std::vector<Command>(pending.begin(), pending.begin() + std::ptrdiff_t(take)));
			if (list.size() <= maxBytes) break;
			--take;
		}
		if (take == 0) { // a single command too long to send: dropped
			list.clear();
			take = 1;
		}
		queue.Clear();
		for (size_t i = take; i < pending.size(); ++i) {
			queue.Insert(pending[i]);
		}
		return list;
	}

	ClientWorld world;
	unsigned int tickMs = 1000 / 15;

private:
	std::unique_ptr<ClientPresenter> presenter = std::make_unique<ClientPresenter>();
	Game* entered = nullptr;
	uint64_t applied = 0;
	std::vector<Command> sessionCommands;
};

// The save channel's receiving end (fork/VALHALLA.md, "Saves"): the server's SaveFile chunks
// put together into a savegame folder in memory. Untrusted: counts, sizes, offsets and names are
// checked, a transfer holds at most MaxSaveTransfer bytes, and anything out of order drops it.
class SaveReceiver {
public:
	struct Folder {
		std::string name; // the folder's name
		std::string master;
		Valhalla::SaveAction action = Valhalla::SaveAction::Saved;
		std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
	};

	/** Takes a save channel event; true when it completed a folder, moved into done. */
	bool Add(const Valhalla::EventData& event, Folder& done)
	{
		if (event.type == Valhalla::EventType::SaveFile) {
			AddChunk(event);
			return false;
		}
		if (event.type != Valhalla::EventType::SaveReady || !receiving || event.subject != transfer) return false;
		receiving = false;
		if (event.chunks != count || current.files.size() != count || event.total != declared) return false;
		for (size_t i = 0; i < current.files.size(); ++i) {
			if (current.files[i].second.size() != sizes[i]) return false;
		}
		if (!GoodName(event.text, Valhalla::MaxSaveFolderName)) return false;
		current.name = event.text;
		current.master = event.resource;
		current.action = Valhalla::SaveAction(event.kind);
		done = std::move(current);
		current = Folder();
		return true;
	}

	static bool GoodName(const std::string& name, size_t max)
	{
		if (name.empty() || name.size() > max || name[0] == '.') return false;
		return std::none_of(name.begin(), name.end(), [](char c) { return uint8_t(c) < 0x20 || c == '/' || c == '\\' || c == ':' || uint8_t(c) == 0x7F; });
	}

private:
	void AddChunk(const Valhalla::EventData& event)
	{
		const uint16_t index = event.chunk;
		const uint32_t offset = event.serial;
		if (index == 0 && offset == 0) { // a new transfer (one in progress is dropped)
			receiving = true;
			transfer = event.subject;
			count = event.chunks;
			declared = 0;
			current = Folder();
			sizes.clear();
		}
		if (!receiving || event.subject != transfer || event.chunks != count) return;
		if (offset == 0 && index == current.files.size()) { // the next file
			if (!GoodName(event.resource, Valhalla::MaxSaveNameSize) || event.total > Valhalla::MaxSaveTransfer - declared) {
				receiving = false;
				return;
			}
			declared += event.total;
			sizes.push_back(event.total);
			current.files.emplace_back(event.resource, std::vector<uint8_t>());
			current.files.back().second.reserve(event.total);
		} else if (current.files.empty() || index + 1 != current.files.size() || offset != current.files.back().second.size()) {
			receiving = false; // out of order
			return;
		}
		std::vector<uint8_t>& bytes = current.files.back().second;
		if (event.payload.size() > sizes.back() - bytes.size()) {
			receiving = false;
			return;
		}
		bytes.insert(bytes.end(), event.payload.begin(), event.payload.end());
	}

	bool receiving = false;
	uint32_t transfer = 0;
	uint16_t count = 0;
	size_t declared = 0;
	std::vector<size_t> sizes;
	Folder current;
};

// What the "fb" video driver composes into and presents through, and where its input comes from.
class HostFramebuffer : public FramebufferHost {
public:
	uint32_t* FrameStorage(const Size& size) override
	{
		if (size.w <= 0 || size.h <= 0 || size.w > MaxW || size.h > MaxH || pixels.empty()) return nullptr;
		return pixels.data();
	}

	void FrameReady(const Size& size) override
	{
		// only render may present: a frame composed elsewhere (init's loading screens) waits
		ready = size;
		if (rendering) Present();
	}

	void Present()
	{
		if (ready.w <= 0 || ready.h <= 0 || ready.w > MaxW || ready.h > MaxH) return;
		vh_fb_present(pixels.data(), uint32_t(ready.w), uint32_t(ready.h));
		presented = true;
	}

	void PollInput(const Dispatch& dispatch) override
	{
		if (!VideoDriver) return;
		mapper.Dispatch(GetMilliseconds(), VideoDriver->GetScreenSize(), VideoDriver->InTextInput(), dispatch);
	}

	std::vector<uint32_t> pixels;
	HostInputMapper mapper;
	Size ready;
	bool rendering = false;
	bool presented = false;
};

struct ClientState {
	std::unique_ptr<Interface> engine;
	ValhallaPlay* play = nullptr; // owned by the engine
	HostFramebuffer frame;
	Size screen; // the engine's screen
	std::vector<uint8_t> viewBuffer = std::vector<uint8_t>(Valhalla::MaxViewSize);
	std::vector<uint8_t> eventBuffer = std::vector<uint8_t>(Valhalla::MaxEventSize);
	int64_t lastViewTick = -1;
	// the presentation clock (µs): whole ticks, and renders between them
	uint64_t tickUs = 1000000 / 15;
	uint64_t updates = 0;
	uint64_t shown = 0; // the clock of the last frame (never runs backwards)
	unsigned int rendersSinceUpdate = 0;
	float rendersPerUpdate = 4.0F; // a running mean: 60 Hz displays at 15 Hz ticks
	// audio: 48 kHz frames owed to the host (whole frames per tick, the rest carried)
	uint64_t audioOwed = 0;
	std::vector<int16_t> music;
	std::vector<int16_t> effects;
	// a touch screen without a mouse: the first finger is the left button
	bool touching = false;
	Point touchAt;
	bool running = false;
	// benchmarks only (ValhallaBenchRenders): frames drawn per render, so that `valhalla check`'s
	// render mean separates the steady frame from the game's start
	unsigned int renderRepeat = 1;
	size_t memoryLogged = 0; // MiB of linear memory last logged
	// the save channel, and the save this client joined from its own files (if any): the
	// server's first one is that save again, nothing to load
	SaveReceiver saves;
	std::string joinedLocal;
};

// the module's linear memory, logged in 16 MiB steps as it grows (fork/CLIENT.md, measurements)
void LogMemory(ClientState& state)
{
#ifdef __wasm__
	const size_t mib = __builtin_wasm_memory_size(0) * 65536 / (1024 * 1024);
	if (mib >= state.memoryLogged + 16) {
		state.memoryLogged = mib;
		HostLog(fmt::format("linear memory: {} MiB", mib));
	}
#else
	(void) state;
#endif
}

ClientState& State()
{
	static ClientState state;
	return state;
}

// KEY = VALUE lines, # comments (as gemrb.cfg); at most ValhallaMaxConfigSize bytes
void ReadConfig(InterfaceConfig& settings)
{
	static const char cfgPath[] = "client/gemrb.cfg";
	const int32_t size = vh_asset_size(cfgPath, sizeof(cfgPath) - 1);
	if (size <= 0) return;
	if (size > ValhallaMaxConfigSize) {
		HostLog("client/gemrb.cfg is too large");
		return;
	}
	std::string text(size_t(size), '\0');
	if (vh_asset_read(cfgPath, sizeof(cfgPath) - 1, &text[0], text.size()) != size) {
		HostLog("client/gemrb.cfg could not be read");
		return;
	}
	const auto trim = [](const std::string& v) {
		const size_t a = v.find_first_not_of(" \t\r");
		const size_t b = v.find_last_not_of(" \t\r");
		return a == std::string::npos ? std::string() : v.substr(a, b - a + 1);
	};
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos) end = text.size();
		std::string line = text.substr(at, end - at);
		at = end + 1;
		const size_t hash = line.find('#');
		if (hash != std::string::npos) line.resize(hash);
		const size_t eq = line.find('=');
		if (eq == std::string::npos) continue;
		const std::string key = trim(line.substr(0, eq));
		if (!key.empty()) settings.Set(key, trim(line.substr(eq + 1)));
	}
}

// The engine's screen for a display: whole display pixels per engine pixel (vh_pixel_frame), at
// least 640x480 and at most max_size; the host scales the frame to the display.
Size ScreenFor(uint32_t w, uint32_t h)
{
	if (w == 0 || h == 0 || w > 16384 || h > 16384) return Size(LogicalW, LogicalH);
	const uint32_t k = std::max(1u, std::min(w / LogicalW, h / LogicalH));
	const int fw = int(Clamp<uint32_t>(w / k, LogicalW, MaxW));
	const int fh = int(Clamp<uint32_t>(h / k, LogicalH, MaxH));
	return Size(fw, fh);
}

// Valhalla's pointer (safe-area units and 1/256ths) in engine screen pixels: the safe area sits
// centred in the display, and the host shows the engine's screen fitted into the display,
// aspect-correct and centred (SPEC §6.2), so a game's larger minimum size (the demo's 800x600)
// is pillarboxed or letterboxed.
Point PointerToScreen(int16_t x, int16_t y, uint8_t xf, uint8_t yf, const Size& screen)
{
	uint32_t dw = 0;
	uint32_t dh = 0;
	vh_display_size(&dw, &dh);
	if (dw == 0 || dh == 0 || dw > 16384 || dh > 16384) {
		dw = uint32_t(screen.w);
		dh = uint32_t(screen.h);
	}
	if (screen.w <= 0 || screen.h <= 0) return Point();
	const double scale = std::min(double(dw) / LogicalW, double(dh) / LogicalH);
	const double ox = (double(dw) - LogicalW * scale) * 0.5;
	const double oy = (double(dh) - LogicalH * scale) * 0.5;
	const double fx = ox + (double(x) + double(xf) / 256.0) * scale;
	const double fy = oy + (double(y) + double(yf) / 256.0) * scale;
	const double fit = std::min(double(dw) / double(screen.w), double(dh) / double(screen.h));
	const double sx = (double(dw) - double(screen.w) * fit) * 0.5;
	const double sy = (double(dh) - double(screen.h) * fit) * 0.5;
	const double px = (fx - sx) / fit;
	const double py = (fy - sy) / fit;
	return Point(int(Clamp(px, -1.0, double(screen.w))), int(Clamp(py, -1.0, double(screen.h))));
}

// This tick's audio from the mixer driver onto the host's two tracks (and a lead at the start).
void StreamAudio(ClientState& state)
{
	MixerOutput* mixer = MixerOutput::Get();
	if (!mixer) return;
	core->PumpAudio(GetMilliseconds());
	state.audioOwed += uint64_t(MixerOutput::Rate) * state.tickUs;
	uint64_t frames = state.audioOwed / 1000000;
	state.audioOwed -= frames * 1000000;
	if (state.music.empty()) frames += AudioLeadFrames; // the first tick
	frames = std::min<uint64_t>(frames, MixerOutput::MaxFrames);
	state.music.resize(size_t(frames) * 2);
	state.effects.resize(size_t(frames) * 2);
	mixer->Mix(state.music.data(), state.effects.data(), uint32_t(frames));
	// what the host does not take (its buffer is full) is dropped: the mixer runs on
	vh_audio_stream_track(EffectsTrack, state.effects.data(), uint32_t(frames));
	vh_audio_stream_track(MusicTrack, state.music.data(), uint32_t(frames));
}

int16_t ReadI16(const uint8_t* bytes)
{
	return int16_t(uint16_t(bytes[0] | (bytes[1] << 8)));
}

void ReadInput(ClientState& state)
{
	HostInputState input;
	// vh_pad: u32 buttons, i16 lx, ly, rx, ry, u8 lt, rt
	std::array<uint8_t, 16> pad {};
	input.pad = vh_input_raw(0, pad.data()) == 1;
	if (input.pad) {
		input.buttons = uint32_t(pad[0]) | (uint32_t(pad[1]) << 8) | (uint32_t(pad[2]) << 16) | (uint32_t(pad[3]) << 24);
		input.lx = ReadI16(&pad[4]);
		input.ly = ReadI16(&pad[6]);
		input.rx = ReadI16(&pad[8]);
		input.ry = ReadI16(&pad[10]);
		input.lt = pad[12];
		input.rt = pad[13];
	}
	// vh_pointer: i16 x, y, dx, dy, u8 buttons, i8 wheel, u8 flags, u8 x_frac, y_frac
	std::array<uint8_t, 16> pointer {};
	input.pointer = vh_pointer_raw(0, pointer.data()) == 1;
	if (input.pointer) {
		input.position = PointerToScreen(ReadI16(&pointer[0]), ReadI16(&pointer[2]), pointer[11], pointer[12], state.screen);
		input.mouseButtons = pointer[8] & 7;
		input.wheel = int8_t(pointer[9]);
	}
	if (!input.pointer) {
		// vh_touch: u16 id, u8 phase (1 down, 2 move, 3 up, 4 cancel), u8 flags, i16 x, y, u8 x_frac, y_frac
		constexpr int32_t MaxTouches = 10;
		std::array<uint8_t, 16 * MaxTouches> touches {};
		const int32_t active = vh_touches_raw(touches.data(), MaxTouches);
		if (active > 0) {
			const uint8_t phase = touches[2];
			state.touchAt = PointerToScreen(ReadI16(&touches[4]), ReadI16(&touches[6]), touches[8], touches[9], state.screen);
			input.pointer = true;
			input.position = state.touchAt;
			input.mouseButtons = (phase == 1 || phase == 2) ? 1 : 0;
			state.touching = input.mouseButtons != 0;
		} else if (state.touching) {
			// the finger left without an up phase: release where it was
			input.pointer = true;
			input.position = state.touchAt;
			state.touching = false;
		}
	}
	input.keyboard = vh_keys_raw(0, input.keys.data()) == 1;
	state.frame.mapper.SetState(input);
}
}

// The tokens ValhallaJoin.py reads: the slot folder, the folder of saves it is in, the master script.
static void JoinSavedGame(std::string folder, const std::string& master)
{
	while (folder.size() > 1 && folder.back() == '/') folder.pop_back();
	const size_t slash = folder.rfind('/');
	const std::string slot = slash == std::string::npos ? folder : folder.substr(slash + 1);
	std::string saveDir;
	if (slash != std::string::npos && slash > 0) {
		const size_t up = folder.rfind('/', slash - 1);
		saveDir = folder.substr(up == std::string::npos ? 0 : up + 1, slash - (up == std::string::npos ? 0 : up + 1));
	}
	core->GetTokenDictionary()["ValhallaSave"] = StringFromUtf8(slot.c_str());
	core->GetTokenDictionary()["ValhallaSaveDir"] = StringFromUtf8(saveDir.c_str());
	core->GetTokenDictionary()["ValhallaMasterScript"] = StringFromUtf8(master.c_str());
	core->SetNextScript("ValhallaJoin");
}

// A savegame folder from the server: kept in memory where the server has it (the load and save
// windows list it), and for a Join the game this client mirrors from now on.
static void TakeSaveFolder(ClientState& state, SaveReceiver::Folder& received)
{
	const path_t folder = PathJoin(PathJoin(core->config.SavePath, "save"), received.name);
	const bool join = received.action == Valhalla::SaveAction::Join;
	size_t bytes = 0;
	for (const auto& file : received.files) {
		bytes += file.second.size();
	}
	if (join && !state.joinedLocal.empty()) {
		// the first join: the save this client already loaded from the ROM, if the same
		const std::string local = state.joinedLocal;
		state.joinedLocal.clear();
		bool same = ExtractFileFromPath(local) == received.name;
		std::vector<uint8_t> mine;
		for (size_t i = 0; same && i < received.files.size(); ++i) {
			same = SaveGameIterator::ReadSaveFile(local, received.files[i].first, mine, Valhalla::MaxSaveTransfer) && mine == received.files[i].second;
		}
		if (same) return;
	}
	state.joinedLocal.clear();
	std::unique_ptr<CacheDir> files = MakeMemoryCache(Valhalla::MaxSaveTransfer + (1u << 20));
	for (const auto& file : received.files) {
		std::unique_ptr<DataStream> out { files->Create(file.first) };
		if (!out || out->Write(file.second.data(), file.second.size()) != static_cast<strret_t>(file.second.size())) {
			HostLog(fmt::format("the server's savegame {} could not be kept", received.name));
			return;
		}
	}
	SaveGameIterator::RegisterMemoryFolder(folder, std::shared_ptr<const CacheDir>(std::move(files)));
	HostLog(fmt::format("the server's savegame {}: {} files, {} bytes{}", received.name, received.files.size(), bytes, join ? "; loading it" : ""));
	if (!join) return;
	if (!core->GetGame()) {
		JoinSavedGame(folder, received.master); // from the start screens: ValhallaJoin.py
		return;
	}
	// in a game (a seat loaded a save): what GUILOAD's quick load does, without changing the
	// GUI's script, whose windows and callbacks stay the game's
	Holder<SaveGame> save = SaveGameIterator::OpenFolder(folder);
	if (!save) {
		HostLog(fmt::format("the server's savegame {} cannot be opened", received.name));
		return;
	}
	std::vector<std::string> parts;
	size_t at = 0;
	while (at <= received.master.size() && parts.size() < 3) {
		size_t comma = received.master.find(',', at);
		if (comma == std::string::npos) comma = received.master.size();
		std::string part = received.master.substr(at, comma - at);
		part.erase(0, part.find_first_not_of(' '));
		part.erase(part.find_last_not_of(' ') + 1);
		if (!part.empty() && part.size() <= 8) parts.push_back(part);
		at = comma + 1;
	}
	if (!parts.empty()) {
		core->GlobalScript = ResRef(parts[0]);
		if (parts.size() > 1) core->WorldMapName[0] = ResRef(parts[1]);
		core->WorldMapName[1] = parts.size() > 2 ? ResRef(parts[2]) : ResRef();
	}
	core->SetupLoadGame(save, GAMVersion::GemRB);
	core->QuitFlag |= QF_ENTERGAME;
}

extern "C"
{
	VALHALLA_EXPORT(valhalla_init)
	void valhalla_init(void)
	{
		ClientState& state = State();
		ToggleLogging(true, false, true);
		SetMainLogLevel(FATAL);
		AddLogWriter(std::make_shared<HostLogWriter>(ERROR));

		// the frame: as large as the manifest allows, render-private (scratch)
		state.frame.pixels.assign(size_t(MaxW) * size_t(MaxH), 0);
		vh_scratch(state.frame.pixels.data(), state.frame.pixels.size() * sizeof(uint32_t));
		uint32_t dw = 0;
		uint32_t dh = 0;
		vh_display_size(&dw, &dh);
		state.screen = ScreenFor(dw, dh);

		// the ROM's layout (platforms/wasm/valhalla): game data, GemRB's data, nothing writable
		InterfaceConfig settings;
		settings.Set("GameType", "demo");
		settings.Set("GamePath", "/server/game");
		settings.Set("GemRBPath", "/server/gemrb");
		settings.Set("CachePath", "/cache");
		settings.Set("SavePath", "/cache");
		settings.Set("CacheInMemory", "1");
		ReadConfig(settings);
		// what only this module decides
		settings.Set("VideoDriver", "fb");
		settings.Set("AudioDriver", "mixer");
		settings.Set("Width", std::to_string(state.screen.w));
		settings.Set("Height", std::to_string(state.screen.h));
		settings.Set("Fullscreen", "0");
		settings.Set("CapFPS", "0");
		settings.Set("UseAsLibrary", "0");
		unsigned long tickHz = 15;
		if (const std::string* hz = settings.Get("ValhallaTickHz")) {
			tickHz = Clamp<unsigned long>(std::strtoul(hz->c_str(), nullptr, 10), 1, 1000);
		}
		state.tickUs = 1000000 / tickHz;
		if (const std::string* repeat = settings.Get("ValhallaBenchRenders")) {
			state.renderRepeat = Clamp<unsigned int>(unsigned(std::strtoul(repeat->c_str(), nullptr, 10)), 1, 100);
		}
		// CPython's standard library subset in the ROM (platforms/wasm/valhalla/pack-rom.sh);
		// nothing is written back to the read-only ROM
		setenv("PYTHONHOME", "/python", 1);
		setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
		setenv("PYTHONNOUSERSITE", "1", 1);

		// a game started from a save (fork/VALHALLA.md, "A real game"): the server loads
		// ValhallaLoadSave, a save folder <SavePath>/<save dir>/<slot>; this client loads the same
		// one through ValhallaJoin.py instead of showing the start screen
		std::string joinSave;
		std::string joinMaster;
		if (const std::string* save = settings.Get("ValhallaLoadSave")) joinSave = *save;
		if (const std::string* master = settings.Get("ValhallaMasterScript")) joinMaster = *master;

		FramebufferHost::Set(&state.frame);
		state.updates = 1;
		SetPresentationClock(state.updates * state.tickUs);
		try {
			state.engine = std::make_unique<Interface>(LoadFromDictionary(std::move(settings)));
		} catch (const CoreInitializationException& cie) {
			HostLog(std::string("engine start failed: ") + cie.what());
			state.engine.reset();
			return;
		}
		// auto: the newest save among the ROM's (SaveGameIterator::LatestSaveFolder), what the
		// server picks unless its save layer has a newer one; the server sends the one it
		// played from on the save channel anyway, and this client switches to it if it differs
		if (joinSave == "auto") {
			const path_t saves = PathJoin(core->config.SavePath, "save");
			joinSave = SaveGameIterator::LatestSaveFolder(saves);
			if (joinSave.empty()) HostLog("no savegame in " + saves + " yet: waiting for the server's");
		}
		if (joinMaster == "auto") {
			joinMaster = joinSave.empty() ? std::string() : SaveGameIterator::MasterScriptFor(SaveGameIterator::ReadFolderInfo(joinSave));
		}
		if (!joinSave.empty()) {
			JoinSavedGame(joinSave, joinMaster);
			state.joinedLocal = joinSave;
		}
		auto play = std::make_unique<ValhallaPlay>();
		// the size the engine settled on (at least the game's minimum, e.g. the demo's 800x600)
		if (VideoDriver) state.screen = VideoDriver->GetScreenSize();
		play->tickMs = unsigned(state.tickUs / 1000);
		state.play = play.get();
		state.engine->SetPresentationClient(std::move(play));
		state.engine->SetFrameDriven(true);
		state.engine->StartFrames();
		state.running = true;
		(void) vh_session_player(); // this seat: the views are already this seat's
	}

	VALHALLA_EXPORT(valhalla_update)
	void valhalla_update(void)
	{
		ClientState& state = State();
		if (!state.running) return;
		// the clock: one tick on; the renders of the last tick update the mean
		if (state.rendersSinceUpdate) {
			state.rendersPerUpdate = state.rendersPerUpdate * 0.9F + float(state.rendersSinceUpdate) * 0.1F;
		}
		state.rendersSinceUpdate = 0;
		++state.updates;
		state.shown = std::max(state.shown, state.updates * state.tickUs);
		SetPresentationClock(state.shown);
		const uint64_t nowMs = state.shown / 1000;

		// events first: details complete before the view that needs them is applied
		ClientWorld& world = state.play->world;
		for (int i = 0; i < 1024; ++i) {
			const int32_t n = vh_event_recv(state.eventBuffer.data(), state.eventBuffer.size());
			if (n <= 0) break;
			if (size_t(n) > state.eventBuffer.size()) continue;
			const uint8_t type = state.eventBuffer[0];
			if (type == uint8_t(Valhalla::EventType::SaveFile) || type == uint8_t(Valhalla::EventType::SaveReady)) {
				Valhalla::EventData event;
				SaveReceiver::Folder folder;
				if (Valhalla::DecodeEvent(state.eventBuffer.data(), size_t(n), event) && state.saves.Add(event, folder)) {
					TakeSaveFolder(state, folder);
				}
				continue;
			}
			world.ApplyEvent(state.eventBuffer.data(), size_t(n));
		}
		const int64_t tick = vh_view_tick();
		if (tick != state.lastViewTick) {
			const int32_t n = vh_view_read(state.viewBuffer.data(), state.viewBuffer.size());
			// a view longer than the buffer was cut: never applied
			if (n > 0 && size_t(n) <= state.viewBuffer.size()) {
				state.lastViewTick = tick;
				world.ApplyView(std::vector<uint8_t>(state.viewBuffer.begin(), state.viewBuffer.begin() + n), nowMs);
			}
		}

		// input now, so the render that follows shows what it did
		ReadInput(state);
		if (VideoDriver) VideoDriver->PumpEvents();

		const std::vector<uint8_t> list = state.play->TakeCommands(CommandMax);
		if (!list.empty()) vh_command_send(list.data(), list.size());

		StreamAudio(state);
	}

	VALHALLA_EXPORT(valhalla_render)
	void valhalla_render(void)
	{
		ClientState& state = State();
		if (!state.running) return;
		// between ticks the clock runs on by the share of a tick this render is at
		const float share = std::min(1.0F, float(state.rendersSinceUpdate) / std::max(1.0F, state.rendersPerUpdate));
		const uint64_t now = state.updates * state.tickUs + uint64_t(double(share) * double(state.tickUs));
		state.shown = std::max(state.shown, now);
		SetPresentationClock(state.shown);
		++state.rendersSinceUpdate;

		state.frame.rendering = true;
		state.frame.presented = false;
		bool more = state.engine->RunFrame();
		for (unsigned int i = 1; more && i < state.renderRepeat; ++i) {
			more = state.engine->RunFrame();
		}
		// a frame composed outside render (init's loading screens) is shown now
		if (!state.frame.presented) state.frame.Present();
		state.frame.rendering = false;
		LogMemory(state);
		if (!more) {
			// the player quit: the last frame stays
			state.running = false;
			HostLog("the client quit");
		}
	}
}
