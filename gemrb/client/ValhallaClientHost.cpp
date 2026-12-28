// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// gemrb-valhalla-client-host (fork/CLIENT.md, M5): client.wasm's own exports
// (ValhallaClientExports.cpp: valhalla_init, valhalla_update, valhalla_render) built natively and
// driven by a scripted Valhalla host, so the module's display, pointer and frame handling can be
// tested and profiled without wasm:
//
// - the host's files are a ROM folder (--rom: manifest.toml, client/gemrb.cfg), its views and
//   events a recorded session (--views, gemrb-server --dump-views);
// - init sees the manifest's logical_size, as Valhalla's hosts give it (the window's size comes
//   with the first render); renders see --display, which can change (--resize-at);
// - the seat's pointer is scripted in safe-area units (--pointer), as the host measures it on the
//   presented frame (Valhalla's touch::map_point);
// - --live SOCKET instead of --views: a live session (gemrb-valhalla-smoke --play N --live SOCKET),
//   in lockstep: a record (view and events) for every update, the update's command back to the
//   server, so several of these, one per seat, play one session together;
// - it reports what a test checks: the presented frame's size, where the GUI sees the mouse, the
//   open windows' frames against the screen, the game's viewport over time;
// - --type U:TEXT: the seat's keyboard (SPEC §7.3, the 32-byte key set) types TEXT from update U on,
//   one key down for an update and up for the next (Shift held for capitals, '^' is Backspace,
//   '|' is Enter, '~' Escape), as a keyboard player does: the client must turn the keys into text
//   itself. While the client has the system keyboard open (text_request, SPEC §7.8) the keys type
//   into it instead, as Valhalla's front ends do: every key is a live change of the whole text,
//   Enter is done, Escape cancels (--no-text-entry: a host without it);
// - the other optional features (SPEC §5.2a): large messages (message_send: over --live, the
//   server gets them in its inbox; --no-messages: a host without them), file_save (--save-to DIR
//   keeps the files there, never over one; otherwise the player cancels), the host cursor
//   (--host-cursor: cursor_set is taken and logged, the frame then has no cursor).

#include "ie_stats.h"

#include "Game.h"
#include "Gfx2dReference.h"
#include "Interface.h"
#include "Inventory.h"
#include "ScriptEngine.h"
#include "Spellbook.h"
#include "ValhallaDisplay.h"
#include "ValhallaServer.h"

#include "GUI/EventMgr.h"
#include "GUI/GUIScriptInterface.h"
#include "GUI/GameControl.h"
#include "GUI/Window.h"
#include "GUI/WindowManager.h"
#include "Scriptable/Actor.h"
#include "Video/Video.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <clocale>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

using namespace GemRB;

extern "C"
{
	void valhalla_init(void);
	void valhalla_update(void);
	void valhalla_render(void);
}

namespace {

struct Record {
	uint32_t tick = 0;
	std::vector<uint8_t> view;
	std::vector<std::vector<uint8_t>> events;
};

struct PointerAt {
	unsigned long update = 0;
	double x = 0;
	double y = 0;
	uint8_t buttons = 0;
};

struct PythonAt {
	unsigned long update = 0;
	std::string code;
};

struct TypeAt {
	unsigned long update = 0;
	std::string text;
};

struct ShotAt {
	unsigned long update = 0;
	std::string file;
};

struct ResizeAt {
	unsigned long render = 0;
	Size size;
};

// --pick-file KIND:PATH: the player's answer to the next request of that kind (PATH "-": cancelled)
struct PickAnswer {
	std::string kind;
	std::string path;
};

// the system keyboard's box (SPEC §7.8), open while the client's request is
struct TextBox {
	bool open = false;
	uint8_t mode = 0;
	size_t maxChars = 0;
	std::string text; // UTF-8 (the script types ASCII)
	std::vector<uint8_t> event; // this update's event (one a tick), text_event's record
	unsigned long requests = 0;
};

struct Host {
	std::string rom;
	bool textEntry = true; // the optional features this host has (SPEC §5.2a)
	bool messages = true;
	bool hostCursor = false;
	bool fixedClock = false;
	unsigned long renders = 0; // renders so far (--fixed-clock)
	double gfxMs = 0; // time in the gfx2d imports (the reference renderer)
	bool gfx2d = false; // --gfx2d: Valhalla's 2D drawing service (Gfx2dReference draws it)
	bool gfx2dCpu = false; // --gfx2d-cpu: the same, reported as drawing on the CPU (the client then keeps fb_present)
	bool gfx2dMask = true; // SET_MASK (feature 26); --gfx2d-no-mask: without it (walls shaded in the module)
	Gfx2dReference gfx;
	std::string saveTo; // --save-to: file_save writes here (otherwise the player cancels)
	TextBox box;
	int32_t saveHandle = 0;
	int32_t saveStatus = -1;
	std::vector<uint8_t> message; // a large message waiting for the next --live frame
	int32_t messageHandle = 0;
	int32_t messageStatus = -1; // 0 sending, 1 delivered (once sent), 3 failed
	size_t messageSize = 0;
	int32_t tickHz = 15; // the manifest's requirements.tick_hz
	Size lastRenderDisplay; // display_changed: the display at the previous render
	std::deque<PickAnswer> picks;
	int32_t fileHandle = 0; // the open request (one at a time)
	int32_t fileStatus = -1;
	std::string fileName;
	std::vector<uint8_t> fileBytes;
	std::vector<Record> records;
	size_t current = 0; // the record whose view is the latest
	std::deque<std::vector<uint8_t>> events;
	Size display; // what display_size gives now
	std::vector<uint32_t> frame;
	Size presented;
	unsigned long presents = 0;
	bool hasPointer = false;
	int32_t seat = 0; // the session seat this client plays (--seat)
	PointerAt pointer;
	std::array<uint8_t, 32> keys {}; // the key set keys() gives (USB HID usages, as SDL scancodes)
	bool keyboard = false; // --type: the player has a keyboard
	unsigned long commands = 0;
	int liveFd = -1; // --live: the session server's socket
	std::vector<uint8_t> command; // the update's command_send (latest wins), for --live
};

Host host;

bool ReadDump(const std::string& path, std::vector<Record>& records)
{
	std::ifstream in(path, std::ios::binary);
	const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	size_t at = 0;
	const auto u32 = [&](uint32_t& v) {
		if (bytes.size() - at < 4) return false;
		v = uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24;
		at += 4;
		return true;
	};
	const auto take = [&](uint32_t n, size_t limit, std::vector<uint8_t>& out) {
		if (n > limit || bytes.size() - at < n) return false;
		out.assign(bytes.begin() + std::ptrdiff_t(at), bytes.begin() + std::ptrdiff_t(at + n));
		at += n;
		return true;
	};
	if (bytes.size() < 4 || std::string(bytes.begin(), bytes.begin() + 4) != "GVD1") return false;
	at = 4;
	while (at < bytes.size()) {
		Record record;
		uint32_t size = 0;
		uint32_t count = 0;
		if (!u32(record.tick) || !u32(size) || !take(size, Valhalla::MaxViewSize, record.view) || !u32(count) || count > 4096) return false;
		record.events.resize(count);
		for (auto& event : record.events) {
			if (!u32(size) || !take(size, Valhalla::MaxEventSize, event)) return false;
		}
		records.push_back(std::move(record));
	}
	return true;
}

bool ReadAsset(const char* path, size_t length, std::vector<char>& out)
{
	const std::string name(path, length);
	if (name.empty() || name.find("..") != std::string::npos || name[0] == '/') return false;
	std::ifstream in(host.rom + "/" + name, std::ios::binary);
	if (!in) return false;
	out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	return true;
}

bool ParseSize(const std::string& s, Size& out)
{
	int w = 0;
	int h = 0;
	if (sscanf(s.c_str(), "%dx%d", &w, &h) != 2 || w <= 0 || h <= 0 || w > 8192 || h > 8192) return false;
	out = Size(w, h);
	return true;
}

bool LiveIO(bool reading, void* data, size_t n)
{
	uint8_t* at = static_cast<uint8_t*>(data);
	while (n) {
		const ssize_t done = reading ? read(host.liveFd, at, n) : write(host.liveFd, at, n);
		if (done < 0 && errno == EINTR) continue;
		if (done <= 0) return false;
		at += done;
		n -= size_t(done);
	}
	return true;
}

bool LiveU32(uint32_t& v)
{
	uint8_t b[4];
	if (!LiveIO(true, b, 4)) return false;
	v = uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
	return true;
}

bool LiveSend32(uint32_t v)
{
	uint8_t b[4] = { uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24) };
	return LiveIO(false, b, 4);
}

bool LiveConnect(const std::string& path)
{
	sockaddr_un addr {};
	if (path.size() >= sizeof(addr.sun_path)) return false;
	addr.sun_family = AF_UNIX;
	memcpy(addr.sun_path, path.c_str(), path.size() + 1);
	host.liveFd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (host.liveFd < 0 || connect(host.liveFd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) return false;
	return LiveSend32(uint32_t(host.seat));
}

// the next record from the server (false: it ended the session)
bool LiveRecord(Record& record)
{
	uint32_t size = 0;
	uint32_t count = 0;
	if (!LiveU32(record.tick) || !LiveU32(size) || size > Valhalla::MaxViewSize) return false;
	record.view.resize(size);
	if (!LiveIO(true, record.view.data(), size) || !LiveU32(count) || count > 4096) return false;
	record.events.resize(count);
	for (auto& event : record.events) {
		if (!LiveU32(size) || size > Valhalla::MaxEventSize) return false;
		event.resize(size);
		if (!LiveIO(true, event.data(), size)) return false;
	}
	return true;
}

void WritePPM(const std::string& path)
{
	FILE* f = fopen(path.c_str(), "wb");
	if (!f) return;
	// gfx2d: the screen as the batches left it
	const std::vector<uint32_t>& frame = host.gfx2d ? host.gfx.Screen() : host.frame;
	const Size size = host.gfx2d ? Size(int(host.gfx.ScreenW()), int(host.gfx.ScreenH())) : host.presented;
	fprintf(f, "P6\n%d %d\n255\n", size.w, size.h);
	for (uint32_t px : frame) {
		const unsigned char rgb[3] = { uint8_t(px), uint8_t(px >> 8), uint8_t(px >> 16) };
		fwrite(rgb, 1, 3, f);
	}
	fclose(f);
}

void Put16(uint8_t* at, int v)
{
	at[0] = uint8_t(v);
	at[1] = uint8_t(v >> 8);
}

// what the mirror holds of the party: what the windows show (fork/CLIENT.md §9)
void ReportParty()
{
	const Game* game = core->GetGame();
	if (!game) return;
	fmt::print("party {}, gold {}, reputation {}, journal {} entries\n", game->GetPartySize(false), game->PartyGold, game->Reputation,
		   game->GetJournalCount());
	for (int i = 0; i < game->GetPartySize(false); ++i) {
		const Actor* pc = game->GetPC(size_t(i), false);
		if (!pc) continue;
		fmt::print("pc {} id {} {}: class {} levels {}/{}/{} xp {} hp {}/{} str {} dex {} int {} wis {} ac {} thac0 {}\n", i, pc->GetGlobalID(),
			   fmt::WideToChar { pc->GetName() }, pc->GetStat(IE_CLASS), pc->GetStat(IE_LEVEL), pc->GetStat(IE_LEVEL2), pc->GetStat(IE_LEVEL3),
			   pc->GetStat(IE_XP), int(pc->GetStat(IE_HITPOINTS)), int(pc->GetStat(IE_MAXHITPOINTS)), pc->GetStat(IE_STR), pc->GetStat(IE_DEX),
			   pc->GetStat(IE_INT), pc->GetStat(IE_WIS), pc->AC.GetTotal(), pc->ToHit.GetTotal());
		std::string items;
		int count = 0;
		for (int slot = 0; slot < int(pc->inventory.GetSlotCount()); ++slot) {
			const CREItem* item = pc->inventory.GetSlotItem(ieDword(slot));
			if (!item) continue;
			++count;
			items += fmt::format(" {}:{}", slot, item->ItemResRef);
		}
		fmt::print("   items {} (equipped {}):{}\n", count, pc->inventory.GetEquipped(), items);
		for (int type = 0; type < 2; ++type) {
			const int book = type == 0 ? IE_SPELL_TYPE_WIZARD : IE_SPELL_TYPE_PRIEST;
			unsigned int known = 0;
			for (unsigned int level = 0; level < 9; ++level) {
				known += pc->spellbook.GetKnownSpellsCount(book, level);
			}
			fmt::print("   {} spells: {} known, {} memorised\n", type == 0 ? "wizard" : "priest", known, pc->spellbook.GetMemorizedSpellsCount(book, false));
		}
	}
	fflush(stdout);
}
}

// the time a render spends in the gfx2d imports (the host's drawing, not the module's)
struct HostTimer {
	std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
	~HostTimer() { host.gfxMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(); }
};

// the client's imports (Valhalla guest/sdk-c/valhalla.h), as a host gives them; declared by
// ValhallaClientExports.cpp, which uses them
#pragma GCC diagnostic ignored "-Wmissing-declarations"
extern "C"
{
	void vh_log(const char* text, size_t length)
	{
		fprintf(stderr, "[rom] %.*s\n", int(length), text);
	}
	int64_t vh_asset_size64(const char* path, size_t length)
	{
		std::vector<char> data;
		return ReadAsset(path, length, data) ? int64_t(data.size()) : -1;
	}
	int64_t vh_asset_read_at(const char* path, size_t length, int64_t offset, void* dst, size_t cap)
	{
		std::vector<char> data;
		if (!ReadAsset(path, length, data)) return -1;
		const size_t at = std::min(data.size(), size_t(offset));
		const size_t n = std::min(cap, data.size() - at);
		if (n) memcpy(dst, data.data() + at, n);
		return int64_t(n);
	}
	int32_t vh_session_player(void)
	{
		return host.seat;
	}
	void vh_command_send(const void* data, size_t length)
	{
		++host.commands;
		const uint8_t* bytes = static_cast<const uint8_t*>(data);
		host.command.assign(bytes, bytes + std::min<size_t>(length, 1024));
	}
	int32_t vh_view_read(void* dst, size_t cap)
	{
		if (host.records.empty()) return 0;
		const std::vector<uint8_t>& view = host.records[host.current].view;
		memcpy(dst, view.data(), std::min(cap, view.size()));
		return int32_t(view.size());
	}
	int64_t vh_view_tick(void)
	{
		return host.records.empty() ? -1 : int64_t(host.records[host.current].tick);
	}
	int32_t vh_event_recv(void* dst, size_t cap)
	{
		if (host.events.empty()) return 0;
		const std::vector<uint8_t> event = std::move(host.events.front());
		host.events.pop_front();
		memcpy(dst, event.data(), std::min(cap, event.size()));
		return int32_t(event.size());
	}
	int32_t vh_display_size(uint32_t* w, uint32_t* h)
	{
		*w = uint32_t(host.display.w);
		*h = uint32_t(host.display.h);
		return 1;
	}
	void vh_fb_present(const void* rgba, uint32_t w, uint32_t h)
	{
		host.presented = Size(int(w), int(h));
		host.frame.assign(static_cast<const uint32_t*>(rgba), static_cast<const uint32_t*>(rgba) + size_t(w) * h);
		++host.presents;
	}
	void vh_scratch(const void*, size_t) {}
	int32_t vh_input_raw(int32_t, void*)
	{
		return 0;
	}
	int32_t vh_pointer_raw(int32_t player, void* out16)
	{
		if (player != 0 || !host.hasPointer) return 0;
		uint8_t* out = static_cast<uint8_t*>(out16);
		memset(out, 0, 16);
		const double fx = std::floor(host.pointer.x);
		const double fy = std::floor(host.pointer.y);
		Put16(out, int(fx));
		Put16(out + 2, int(fy));
		out[8] = host.pointer.buttons;
		out[10] = 1; // over the frame
		out[11] = uint8_t(std::floor((host.pointer.x - fx) * 256));
		out[12] = uint8_t(std::floor((host.pointer.y - fy) * 256));
		return 1;
	}
	int32_t vh_keys_raw(int32_t player, void* out32)
	{
		memcpy(out32, host.keys.data(), host.keys.size());
		return player == 0 && host.keyboard ? 1 : 0;
	}
	int32_t vh_touches_raw(void*, int32_t)
	{
		return 0;
	}
	int32_t vh_audio_stream(int32_t, const int16_t*, uint32_t frames)
	{
		return int32_t(frames);
	}
	int32_t vh_tick_hz(void)
	{
		return host.tickHz;
	}
	int32_t vh_display_changed(void)
	{
		const bool changed = !host.lastRenderDisplay.IsInvalid() && host.lastRenderDisplay != host.display;
		host.lastRenderDisplay = host.display;
		return changed ? 1 : 0;
	}
	int32_t vh_render_time_raw(void* out16)
	{
		// --fixed-clock: 60 Hz presentation times (the same frames whatever a render costs)
		const uint64_t ns = host.fixedClock ? 1000000000ull + host.renders * 16666667ull : uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
		uint8_t* out = static_cast<uint8_t*>(out16);
		memset(out, 0, 16);
		for (int i = 0; i < 8; ++i) {
			out[i] = uint8_t(ns >> (8 * i));
		}
		Put16(out + 8, 60000 & 0xFFFF); // refresh_mhz, 60 Hz
		out[10] = uint8_t(60000 >> 16);
		return 0;
	}
	// players' own files (SPEC §20.11): answered at once from --pick-file
	int32_t vh_file_request_n(const char* kind, size_t length)
	{
		const std::string k(kind, length);
		if (k != "character" && k != "portrait" && k != "voice") return -1;
		if (host.fileHandle && host.fileStatus == 0) return -2;
		host.fileHandle += 1;
		host.fileStatus = 2; // cancelled, unless a --pick-file answers
		host.fileBytes.clear();
		host.fileName.clear();
		for (auto it = host.picks.begin(); it != host.picks.end(); ++it) {
			if (it->kind != k) continue;
			if (it->path != "-") {
				std::ifstream in(it->path, std::ios::binary);
				host.fileBytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
				const size_t slash = it->path.rfind('/');
				host.fileName = slash == std::string::npos ? it->path : it->path.substr(slash + 1);
				host.fileStatus = host.fileBytes.empty() ? 5 : 1;
			}
			host.picks.erase(it);
			break;
		}
		fprintf(stderr, "[host] file request %s: %s\n", k.c_str(), host.fileStatus == 1 ? host.fileName.c_str() : "cancelled");
		return host.fileHandle;
	}
	int32_t vh_file_status(int32_t handle)
	{
		return handle == host.fileHandle ? host.fileStatus : -1;
	}
	int32_t vh_file_size(int32_t handle)
	{
		return handle == host.fileHandle && host.fileStatus == 1 ? int32_t(host.fileBytes.size()) : -1;
	}
	int32_t vh_file_name(int32_t handle, void* dst, size_t cap)
	{
		if (handle != host.fileHandle || host.fileStatus != 1) return -1;
		memcpy(dst, host.fileName.data(), std::min(cap, host.fileName.size()));
		return int32_t(host.fileName.size());
	}
	int32_t vh_file_read(int32_t handle, int64_t offset, void* dst, size_t cap)
	{
		if (handle != host.fileHandle || host.fileStatus != 1 || offset < 0) return -1;
		const size_t at = std::min(size_t(offset), host.fileBytes.size());
		const size_t n = std::min(cap, host.fileBytes.size() - at);
		memcpy(dst, host.fileBytes.data() + at, n);
		return int32_t(n);
	}
	int32_t vh_file_close(int32_t handle)
	{
		if (handle != host.fileHandle) return -1;
		host.fileStatus = -1;
		host.fileBytes.clear();
		return 0;
	}
	// gfx2d (SPEC §6.3) when --gfx2d: the reference renderer at the display's size
	int32_t vh_gfx_caps(void* out, size_t cap)
	{
		if (!host.gfx2d) return -1;
		host.gfx.SetScreen(uint32_t(host.display.w), uint32_t(host.display.h));
		return host.gfx.Caps(out, cap);
	}
	int32_t vh_gfx_texture_create(uint32_t w, uint32_t h, uint32_t format, const void* data)
	{
		const HostTimer timer;
		return host.gfx2d ? host.gfx.TextureCreate(w, h, format, data) : -1;
	}
	int32_t vh_gfx_texture_update(uint32_t tex, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data, size_t len, uint32_t stride)
	{
		const HostTimer timer;
		return host.gfx2d ? host.gfx.TextureUpdate(tex, x, y, w, h, data, len, stride) : -1;
	}
	int32_t vh_gfx_palette_create(const void* entries, uint32_t count)
	{
		const HostTimer timer;
		return host.gfx2d ? host.gfx.PaletteCreate(entries, count) : -1;
	}
	int32_t vh_gfx_destroy(uint32_t kind, uint32_t handle)
	{
		const HostTimer timer;
		return host.gfx2d ? host.gfx.Destroy(kind, handle) : -1;
	}
	int32_t vh_gfx_batch(const void* data, size_t len)
	{
		const HostTimer timer;
		if (!host.gfx2d) return -1;
		host.gfx.SetScreen(uint32_t(host.display.w), uint32_t(host.display.h));
		const int32_t r = host.gfx.Batch(data, len);
		if (host.gfx.TakeDrawn()) {
			host.presented = Size(int(host.gfx.ScreenW()), int(host.gfx.ScreenH()));
			++host.presents;
		}
		return r;
	}
	int32_t vh_gfx_last_error(char* out, size_t cap)
	{
		return host.gfx2d ? host.gfx.LastError(out, cap) : -1;
	}
	// the optional features (SPEC §5.2a): 1 gfx2d (--gfx2d), 2 gfx2d_gpu, 7 text_entry, 9 file_save, 23 text_live, 24 client_messages, 25 host_cursor,
	// 26 gfx2d_mask
	int32_t vh_feature_available(int32_t id)
	{
		switch (id) {
			case 1:
				return host.gfx2d ? 1 : 0;
			case 2: // gfx2d_gpu: the reference renderer stands in for a GPU one unless --gfx2d-cpu
				return host.gfx2d && !host.gfx2dCpu ? 1 : 0;
			case 7:
			case 23:
				return host.textEntry ? 1 : 0;
			case 9:
				return 1;
			case 24:
				return host.messages ? 1 : 0;
			case 25:
				return host.hostCursor ? 1 : 0;
			case 26:
				return host.gfx2d && host.gfx2dMask ? 1 : 0;
			default:
				return 0;
		}
	}
	// the system keyboard (SPEC §7.8), checked as Valhalla checks it
	int32_t vh_text_request(int32_t player, const void* req, size_t len)
	{
		if (!host.textEntry) return -4;
		if (player != 0) return -2;
		const uint8_t* r = static_cast<const uint8_t*>(req);
		if (len < 12 || len > 1164) return -3;
		const auto u16 = [r](size_t at) { return size_t(r[at] | (r[at + 1] << 8)); };
		const uint8_t flags = r[5];
		if (u16(0) != 0 || u16(2) != len || r[4] > 3 || flags > 2 || u16(6) < 1 || u16(6) > 256) return -1;
		if (u16(8) > 1024 || u16(10) > 128 || 12 + u16(8) + u16(10) != len) return -3;
		host.box.open = true;
		host.box.mode = r[4];
		host.box.maxChars = u16(6);
		host.box.text.assign(reinterpret_cast<const char*>(r + 12), u16(8));
		if (host.box.text.size() > host.box.maxChars) return -1;
		host.box.event.clear();
		++host.box.requests;
		fprintf(stderr, "[host] keyboard open (mode %d, at most %zu characters): '%s'\n", int(host.box.mode), host.box.maxChars, host.box.text.c_str());
		return flags; // live edits, inline as asked
	}
	int32_t vh_text_event(int32_t player, void* out, size_t cap)
	{
		if (!host.textEntry) return -4;
		if (player != 0) return -2;
		if (host.box.event.empty()) return 0;
		const std::vector<uint8_t> event = std::move(host.box.event);
		host.box.event.clear();
		memcpy(out, event.data(), std::min(cap, event.size()));
		return int32_t(event.size());
	}
	int32_t vh_text_cancel(int32_t player)
	{
		if (!host.textEntry) return -4;
		if (player != 0) return -2;
		if (host.box.open) fprintf(stderr, "[host] keyboard closed by the game\n");
		host.box.open = false;
		host.box.event.clear();
		return 0;
	}
	// the host cursor (SPEC §7.3c): taken and logged; the frame then shows none
	int32_t vh_cursor_set(const void*, int32_t w, int32_t h, int32_t hotX, int32_t hotY)
	{
		if (!host.hostCursor) return -4;
		if (w < 1 || h < 1 || w > 128 || h > 128 || hotX < 0 || hotY < 0 || hotX >= w || hotY >= h) return -1;
		fprintf(stderr, "[host] cursor %dx%d, hotspot %d,%d\n", w, h, hotX, hotY);
		return 0;
	}
	// a file the player keeps (SPEC §6.5): into --save-to as Valhalla's headless run does, else cancelled
	int32_t vh_file_save_n(const char* name, size_t nameLength, const char* type, size_t typeLength, const void* data, size_t length)
	{
		if (host.saveHandle > 0 && host.saveStatus == 0) return -2;
		if (!nameLength || !typeLength || !length || typeLength > 8) return -1;
		if (length > (32u << 20)) return -3;
		std::string base(name, nameLength);
		for (char& c : base) {
			if (uint8_t(c) < 0x20 || strchr("<>:\"|?*\\/`$;&", c)) c = '_';
		}
		if (base.find("..") != std::string::npos || base.size() > 64) return -1;
		const std::string ext(type, typeLength);
		if (!std::all_of(ext.begin(), ext.end(), [](char c) { return std::islower(uint8_t(c)) || std::isdigit(uint8_t(c)); })) return -1;
		++host.saveHandle;
		host.saveStatus = 2;
		if (!host.saveTo.empty()) {
			std::string file = host.saveTo + "/" + base + "." + ext;
			for (int n = 1; access(file.c_str(), F_OK) == 0 && n < 100; ++n) {
				file = host.saveTo + "/" + base + " (" + std::to_string(n) + ")." + ext;
			}
			FILE* f = fopen(file.c_str(), "wbx");
			host.saveStatus = f && fwrite(data, 1, length, f) == length ? 1 : 3;
			if (f) fclose(f);
			fprintf(stderr, "[host] file_save %s.%s, %zu bytes: %s\n", base.c_str(), ext.c_str(), length, host.saveStatus == 1 ? file.c_str() : "failed");
		} else {
			fprintf(stderr, "[host] file_save %s.%s, %zu bytes: cancelled\n", base.c_str(), ext.c_str(), length);
		}
		return host.saveHandle;
	}
	int32_t vh_file_save_status(int32_t handle)
	{
		if (handle != host.saveHandle || host.saveStatus < 0) return -1;
		const int32_t status = host.saveStatus;
		host.saveStatus = -1; // reported once
		return status;
	}
	// one large message (SPEC §20.11a): sent with the next --live command frame
	int32_t vh_message_send_n(const char* kind, size_t kindLength, const void* data, size_t length)
	{
		if (!host.messages) return -4;
		if (std::string(kind, kindLength) != "upload") return -1;
		if (host.messageHandle > 0 && host.messageStatus == 0) return -2;
		if (length == 0 || length > (4u << 20)) return -3;
		const uint8_t* bytes = static_cast<const uint8_t*>(data);
		host.message.assign(bytes, bytes + length);
		host.messageSize = length;
		host.messageStatus = host.liveFd >= 0 ? 0 : 3;
		fprintf(stderr, "[host] message of %zu bytes\n", length);
		return ++host.messageHandle;
	}
	int32_t vh_message_status(int32_t handle)
	{
		if (handle != host.messageHandle || host.messageStatus < 0) return -1;
		const int32_t status = host.messageStatus;
		if (status != 0) host.messageStatus = -1; // a finished one is reported once
		return status;
	}
	int32_t vh_message_progress(int32_t handle)
	{
		if (handle != host.messageHandle || host.messageStatus < 0) return -1;
		return host.messageStatus == 0 && !host.message.empty() ? 0 : int32_t(host.messageSize);
	}
}

// the keyboard's event record (SPEC §7.8): version 0, size, kind, mode, text_len, chars, caret, text
static void SendTextEvent(uint8_t kind)
{
	const std::string text = kind == 3 ? std::string() : host.box.text;
	std::vector<uint8_t>& e = host.box.event;
	e.assign(12, 0);
	e[2] = uint8_t((12 + text.size()) & 0xFF);
	e[3] = uint8_t((12 + text.size()) >> 8);
	e[4] = kind;
	e[5] = host.box.mode;
	e[6] = uint8_t(text.size());
	e[7] = uint8_t(text.size() >> 8);
	e[8] = e[10] = uint8_t(text.size());
	e[9] = e[11] = uint8_t(text.size() >> 8);
	e.insert(e.end(), text.begin(), text.end());
}

// a key typed into the open box: a live change, Enter done, Escape cancelled (the box then closes)
static void TypeIntoBox(char c)
{
	if (c == '|' || c == '~') {
		SendTextEvent(c == '|' ? 2 : 3);
		host.box.open = false;
		fprintf(stderr, "[host] keyboard %s: '%s'\n", c == '|' ? "done" : "cancelled", host.box.text.c_str());
		return;
	}
	if (c == '^') {
		if (!host.box.text.empty()) host.box.text.pop_back();
	} else if (host.box.text.size() < host.box.maxChars && (host.box.mode != 1 || std::isdigit(uint8_t(c)) || c == '.' || c == '-')) {
		host.box.text += c;
	}
	SendTextEvent(1);
}

// --type: a character's key (USB HID usage): letters, digits, space, '^' Backspace, '|' Enter; 0 for others
static int UsageOf(char c)
{
	if (c >= 'a' && c <= 'z') return 4 + (c - 'a');
	if (c >= 'A' && c <= 'Z') return 4 + (c - 'A');
	if (c >= '1' && c <= '9') return 30 + (c - '1');
	if (c == '0') return 39;
	if (c == ' ') return 44;
	if (c == '^') return 42;
	if (c == '|') return 40;
	if (c == '~') return 41; // Escape
	if (c == '-') return 45;
	return 0;
}

int main(int argc, char* argv[])
{
	setlocale(LC_ALL, "C");
	std::string viewsFile;
	std::string shot;
	Size display(1280, 720);
	std::vector<ResizeAt> resizes;
	std::vector<PointerAt> pointers;
	std::vector<unsigned long> viewportAt;
	std::vector<PythonAt> pythons;
	std::vector<TypeAt> typing;
	std::vector<ShotAt> shots;
	bool reportParty = false;
	unsigned long rendersPerUpdate = 4;
	unsigned long updates = 0;
	bool reportWindows = false;
	bool bench = false;
	std::string liveSocket;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		const bool hasValue = i + 1 < argc;
		bool ok = true;
		if (arg == "--rom" && hasValue) {
			host.rom = argv[++i];
		} else if (arg == "--views" && hasValue) {
			viewsFile = argv[++i];
		} else if (arg == "--live" && hasValue) {
			liveSocket = argv[++i];
		} else if (arg == "--display" && hasValue) {
			ok = ParseSize(argv[++i], display);
		} else if (arg == "--resize-at" && hasValue) {
			ResizeAt r;
			const std::string v = argv[++i];
			const size_t colon = v.find(':');
			ok = colon != std::string::npos && ParseSize(v.substr(colon + 1), r.size);
			r.render = std::strtoul(v.c_str(), nullptr, 10);
			resizes.push_back(r);
		} else if (arg == "--pointer" && hasValue) {
			// U:X,Y[,BUTTONS]: from update U on, in safe-area units (fractions allowed)
			PointerAt p;
			unsigned int buttons = 0;
			const int n = sscanf(argv[++i], "%lu:%lf,%lf,%u", &p.update, &p.x, &p.y, &buttons);
			ok = n >= 3;
			p.buttons = uint8_t(buttons);
			pointers.push_back(p);
		} else if (arg == "--python" && hasValue) {
			// U:CODE: GUIScript run after update U (opens windows, as a player's clicks would)
			const std::string v = argv[++i];
			const size_t colon = v.find(':');
			ok = colon != std::string::npos;
			if (ok) pythons.push_back({ std::strtoul(v.c_str(), nullptr, 10), v.substr(colon + 1) });
		} else if (arg == "--type" && hasValue) {
			// U:TEXT: typed on the keyboard from update U on, a key per two updates
			const std::string v = argv[++i];
			const size_t colon = v.find(':');
			ok = colon != std::string::npos;
			if (ok) typing.push_back({ std::strtoul(v.c_str(), nullptr, 10), v.substr(colon + 1) });
			host.keyboard = true;
		} else if (arg == "--shot-at" && hasValue) {
			// U:FILE.ppm: the frame presented after update U's renders
			const std::string v = argv[++i];
			const size_t colon = v.find(':');
			ok = colon != std::string::npos;
			if (ok) shots.push_back({ std::strtoul(v.c_str(), nullptr, 10), v.substr(colon + 1) });
		} else if (arg == "--report-party") {
			reportParty = true;
		} else if (arg == "--viewport-at" && hasValue) {
			viewportAt.push_back(std::strtoul(argv[++i], nullptr, 10));
		} else if (arg == "--renders-per-update" && hasValue) {
			rendersPerUpdate = std::strtoul(argv[++i], nullptr, 10);
		} else if (arg == "--updates" && hasValue) {
			updates = std::strtoul(argv[++i], nullptr, 10);
		} else if (arg == "--report-windows") {
			reportWindows = true;
		} else if (arg == "--bench") {
			bench = true;
		} else if (arg == "--shot" && hasValue) {
			shot = argv[++i];
		} else if (arg == "--pick-file" && hasValue) {
			// KIND:PATH: what the player picks at the next request of that kind ("-": cancels)
			const std::string v = argv[++i];
			const size_t colon = v.find(':');
			ok = colon != std::string::npos;
			if (ok) host.picks.push_back({ v.substr(0, colon), v.substr(colon + 1) });
		} else if (arg == "--no-text-entry") {
			host.textEntry = false;
		} else if (arg == "--no-messages") {
			host.messages = false;
		} else if (arg == "--host-cursor") {
			host.hostCursor = true;
		} else if (arg == "--gfx2d") {
			host.gfx2d = true;
		} else if (arg == "--gfx2d-cpu") {
			host.gfx2d = host.gfx2dCpu = true;
		} else if (arg == "--gfx2d-no-mask") {
			host.gfx2dMask = false;
		} else if (arg == "--fixed-clock") {
			host.fixedClock = true;
		} else if (arg == "--save-to" && hasValue) {
			host.saveTo = argv[++i];
		} else if (arg == "--seat" && hasValue) {
			host.seat = int32_t(std::strtol(argv[++i], nullptr, 10));
			ok = host.seat >= 0 && host.seat < 16;
		} else {
			ok = false;
		}
		if (!ok) {
			fprintf(stderr, "usage: gemrb-valhalla-client-host --rom DIR (--views FILE | --live SOCKET) [--display WxH] [--resize-at R:WxH]\n"
					"  [--pointer U:X,Y[,BUTTONS]]... [--viewport-at U]... [--renders-per-update N] [--updates N]\n"
					"  [--python U:CODE]... [--shot-at U:FILE.ppm]... [--report-party]\n"
					"  [--report-windows] [--bench] [--shot FILE.ppm] [--seat N] [--pick-file KIND:PATH]...\n"
					"  [--type U:TEXT]... [--no-text-entry] [--no-messages] [--host-cursor] [--gfx2d] [--gfx2d-cpu] [--gfx2d-no-mask] [--fixed-clock] [--save-to DIR]\n");
			return 2;
		}
	}
	const bool live = !liveSocket.empty();
	if (host.rom.empty() || viewsFile.empty() == !live || rendersPerUpdate < 1 || rendersPerUpdate > 100) return 2;
	if (!live && (!ReadDump(viewsFile, host.records) || host.records.empty())) {
		fprintf(stderr, "gemrb-valhalla-client-host: cannot read %s\n", viewsFile.c_str());
		return 1;
	}
	if (!updates) updates = live ? ~0ul : host.records.size();

	// init sees logical_size (Valhalla's hosts set the window's size before the first render)
	std::vector<char> manifest;
	ReadAsset("manifest.toml", 13, manifest);
	const std::string manifestText(manifest.begin(), manifest.end());
	const Valhalla::DisplaySpec spec = Valhalla::ParseManifestDisplay(manifestText);
	const size_t hzAt = manifestText.find("\ntick_hz");
	if (hzAt != std::string::npos) {
		const size_t eq = manifestText.find('=', hzAt);
		if (eq != std::string::npos) host.tickHz = std::max(1, std::min(1000, int(std::strtol(manifestText.c_str() + eq + 1, nullptr, 10))));
	}
	host.display = spec.logical;
	valhalla_init();
	if (!core) {
		fprintf(stderr, "gemrb-valhalla-client-host: the engine did not start\n");
		return 1;
	}
	host.display = display;
	// a live session: join once the engine is up (the server waits for this seat's commands)
	if (live) signal(SIGPIPE, SIG_IGN);
	if (live && !LiveConnect(liveSocket)) {
		fprintf(stderr, "gemrb-valhalla-client-host: cannot connect to %s\n", liveSocket.c_str());
		return 1;
	}

	unsigned long renders = 0;
	std::vector<double> renderMs;
	std::vector<double> guestMs; // renderMs without the time in the gfx2d imports
	int status = 0;
	for (unsigned long u = 1; u <= updates; ++u) {
		if (live) {
			Record record;
			if (!LiveRecord(record)) {
				fprintf(stderr, "gemrb-valhalla-client-host: the session ended after %lu updates\n", u - 1);
				break;
			}
			host.records.assign(1, std::move(record));
			host.current = 0;
			for (const auto& event : host.records[0].events) {
				host.events.push_back(event);
			}
		} else if (u - 1 < host.records.size()) {
			host.current = u - 1;
			for (const auto& event : host.records[host.current].events) {
				host.events.push_back(event);
			}
		}
		for (const PointerAt& p : pointers) {
			if (p.update == u) {
				host.pointer = p;
				host.hasPointer = true;
			}
		}
		host.keys.fill(0);
		for (const TypeAt& t : typing) {
			// a key down on even updates after U, up on odd ones
			if (u < t.update || (u - t.update) % 2 != 0 || (u - t.update) / 2 >= t.text.size()) continue;
			if (host.box.open) { // the system keyboard has the keys
				TypeIntoBox(t.text[(u - t.update) / 2]);
				continue;
			}
			const int usage = UsageOf(t.text[(u - t.update) / 2]);
			if (usage <= 0) continue;
			host.keys[size_t(usage) / 8] |= uint8_t(1u << (usage % 8));
			if (std::isupper(static_cast<unsigned char>(t.text[(u - t.update) / 2]))) host.keys[225 / 8] |= uint8_t(1u << (225 % 8)); // left Shift
		}
		valhalla_update();
		for (const PythonAt& p : pythons) {
			if (p.update != u) continue;
			if (!core->GetGUIScriptEngine() || !core->GetGUIScriptEngine()->ExecString(p.code)) {
				fprintf(stderr, "gemrb-valhalla-client-host: update %lu: the GUIScript failed: %s\n", u, p.code.c_str());
				status = 4;
			}
		}
		if (live) {
			// a large message first (bit 31 of its length), whole: the server's inbox has it this tick
			if (!host.message.empty()) {
				const bool sent = LiveSend32(0x80000000u | uint32_t(host.message.size())) && LiveIO(false, host.message.data(), host.message.size());
				host.message.clear();
				if (host.messageStatus == 0) host.messageStatus = sent ? 1 : 3;
				if (!sent) {
					fprintf(stderr, "gemrb-valhalla-client-host: the session server is gone\n");
					break;
				}
			}
			// the update's command (none: an empty frame), as Valhalla sends one per player and tick
			if (!LiveSend32(uint32_t(host.command.size())) || !LiveIO(false, host.command.data(), host.command.size())) {
				fprintf(stderr, "gemrb-valhalla-client-host: the session server is gone\n");
				break;
			}
			host.command.clear();
		}
		for (unsigned long r = 0; r < rendersPerUpdate; ++r) {
			for (const ResizeAt& resize : resizes) {
				if (resize.render == renders) host.display = resize.size;
			}
			const auto start = std::chrono::steady_clock::now();
			const double gfxBefore = host.gfxMs;
			valhalla_render();
			renderMs.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
			guestMs.push_back(renderMs.back() - (host.gfxMs - gfxBefore));
			++renders;
			host.renders = renders;
		}
		for (const ShotAt& shotAt : shots) {
			if (shotAt.update == u) WritePPM(shotAt.file);
		}
		for (unsigned long at : viewportAt) {
			const GameControl* gc = core->GetGameControl();
			if (at == u && gc) fprintf(stdout, "viewport %lu %d %d\n", u, gc->Viewport().x, gc->Viewport().y);
		}
	}

	const Size screen = VideoDriver ? VideoDriver->GetScreenSize() : Size();
	fprintf(stdout, "display %dx%d screen %dx%d presented %dx%d (%lu frames)\n", host.display.w, host.display.h, screen.w, screen.h,
		host.presented.w, host.presented.h, host.presents);
	const Point mouse = EventMgr::MousePos();
	fprintf(stdout, "mouse %d %d\n", mouse.x, mouse.y);
	if (reportParty) ReportParty();
	if (reportWindows && core->GetWindowManager()) {
		const Region whole(Point(), screen);
		for (const Window* win : core->GetWindowManager()->OpenWindows()) {
			const Region& f = win->Frame();
			if (!win->IsVisible()) {
				fprintf(stdout, "window (hidden) at %d,%d %dx%d\n", f.x, f.y, f.w, f.h);
				continue;
			}
			const auto* ref = win->GetScriptingRef();
			const bool inside = whole.RectInside(f);
			fprintf(stdout, "window %s %lu at %d,%d %dx%d %s\n", ref ? ref->ScriptingGroup().c_str() : "-", ref ? (unsigned long) ref->Id : 0ul,
				f.x, f.y, f.w, f.h, inside ? "inside" : "OUTSIDE");
			if (!inside) status = 3;
		}
	}
	if (bench && !renderMs.empty()) {
		// the steady frame: the second half of the renders (the game's start is in the first)
		std::vector<double> late(renderMs.begin() + std::ptrdiff_t(renderMs.size() / 2), renderMs.end());
		std::sort(late.begin(), late.end());
		double sum = 0;
		for (double v : late) {
			sum += v;
		}
		fprintf(stdout, "render: mean %.3f ms, median %.3f ms, p95 %.3f ms (%zu late renders of %zu)\n", sum / double(late.size()),
			late[late.size() / 2], late[late.size() * 95 / 100], late.size(), renderMs.size());
		if (host.gfx2d) {
			// the module's share: a host draws the batches on its GPU or with its own CPU renderer
			std::vector<double> guest(guestMs.begin() + std::ptrdiff_t(guestMs.size() / 2), guestMs.end());
			std::sort(guest.begin(), guest.end());
			double guestSum = 0;
			for (double v : guest) {
				guestSum += v;
			}
			fprintf(stdout, "render without the gfx2d imports: mean %.3f ms, median %.3f ms, p95 %.3f ms\n", guestSum / double(guest.size()),
				guest[guest.size() / 2], guest[guest.size() * 95 / 100]);
			fprintf(stdout, "gfx2d: %llu batches, %llu quads (%llu masked; all renders); %u textures (%.1f MiB), %u palettes at the end (%llu made)\n",
				(unsigned long long) host.gfx.batches, (unsigned long long) host.gfx.quads, (unsigned long long) host.gfx.maskedQuads, host.gfx.LiveTextures(),
				double(host.gfx.TextureBytes()) / 1048576.0, host.gfx.LivePalettes(), (unsigned long long) host.gfx.palettesMade);
		}
	}
	if (!shot.empty()) WritePPM(shot);
	fflush(stdout);
	// as when Valhalla drops the module: no teardown
	_exit(status);
}
