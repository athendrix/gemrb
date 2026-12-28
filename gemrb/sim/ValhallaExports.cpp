// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The Valhalla session server ABI (Valhalla docs/SPEC.md §20.1, fork/VALHALLA.md): the exports
// valhalla_server_init() and valhalla_server_tick() over the native Valhalla::Server, talking to
// the host through Valhalla's real server imports (module "valhalla": log, seed, player_count,
// player_active, command, view_publish, event_send, asset_size64, asset_read_at, and the inbox's
// offered_file_*).
//
// In server.wasm the imports are undefined symbols that wasm-ld turns into wasm imports. A
// driver that links this file together with definitions of them (ValhallaSmoke.cpp, natively or
// as wasm) hosts the server itself: a definition takes precedence over the import.

#include "ValhallaExports.h"

#include "Archive/BIFArchive.h"
#include "Logging/Logging.h"
#include "Streams/ByteSource.h"

#include <cstdlib>
#include <cstring>
#include <fmt/format.h>
#include <memory>
#include <string>
#include <vector>

using namespace GemRB;

namespace {

Valhalla::Server& TheServer()
{
	static Valhalla::Server server;
	return server;
}

// The host keeps at most 64 log lines per call (docs/SPEC.md, the `log` import) and drops the rest silently: the
// engine's messages get the first EngineLinesPerCall, so the server's own lines (notes, hashes)
// are never the ones lost behind a burst of missing-resource warnings.
constexpr unsigned EngineLinesPerCall = 48;
unsigned engineLines = 0;
unsigned engineLinesDropped = 0;

void StartHostCall()
{
	engineLines = 0;
	engineLinesDropped = 0;
}

void HostLog(const std::string& line)
{
	vh_log(line.data(), line.size());
}

void EndHostCall()
{
	if (engineLinesDropped) HostLog(fmt::format("({} more engine log lines dropped)", engineLinesDropped));
}

// engine messages up to a level, to the host's log
class HostLogWriter : public Logger::LogWriter {
public:
	using LogWriter::LogWriter;
	void WriteLogMessage(const Logger::LogMessage& msg) override
	{
		if (msg.level > level) return;
		if (engineLines >= EngineLinesPerCall) {
			++engineLinesDropped;
			return;
		}
		++engineLines;
		const std::string line = fmt::format("[{}] {}", msg.owner, msg.message);
		vh_log(line.data(), line.size());
	}
};

bool ParseUnsigned(const std::string& text, unsigned long long max, unsigned long long& value)
{
	if (text.empty() || text.size() > 20) return false;
	char* end = nullptr;
	const unsigned long long parsed = std::strtoull(text.c_str(), &end, 0);
	if (!end || *end != '\0' || parsed > max) return false;
	value = parsed;
	return true;
}

std::string Trim(const std::string& s)
{
	const size_t begin = s.find_first_not_of(" \t\r");
	if (begin == std::string::npos) return {};
	const size_t end = s.find_last_not_of(" \t\r");
	return s.substr(begin, end - begin + 1);
}

// The inbox (SPEC §20.11a): a client's upload (a character's portraits and voice set) arrives as one
// message of the manifest's kind "upload" and goes to the server whole; anything else there (no
// client of ours offers a file) is dropped unread. Every peer sees the same inbox at the same tick.
void TakeInbox(Valhalla::Server& server)
{
	static const int32_t uploadKind = vh_offered_file_kind_n("upload", 6);
	const int32_t count = vh_offered_file_count();
	if (count <= 0) return;
	const auto u32 = [](const uint8_t* b) {
		return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
	};
	std::vector<int32_t> done;
	for (int32_t i = 0; i < count; ++i) {
		uint8_t info[56] {};
		if (vh_offered_file_info(i, info, sizeof(info)) != int32_t(sizeof(info))) continue;
		const uint32_t id = u32(info);
		const uint32_t seat = u32(info + 4);
		const uint32_t kind = u32(info + 8);
		const uint32_t size = u32(info + 12);
		done.push_back(int32_t(id));
		if (uploadKind < 0 || kind != uint32_t(uploadKind) || seat >= Valhalla::MaxSeats || size == 0 || size > Valhalla::MaxUploadMessage) {
			HostLog(fmt::format("seat {}'s file of kind {} ({} bytes) is not an upload: dropped", seat, kind, size));
			continue;
		}
		std::vector<uint8_t> bytes(size);
		size_t at = 0;
		while (at < bytes.size()) {
			const int32_t n = vh_offered_file_read(int32_t(id), int64_t(at), bytes.data() + at, bytes.size() - at);
			if (n <= 0) break;
			at += size_t(n);
		}
		if (at != bytes.size()) continue;
		const Valhalla::SubmitResult result = server.SubmitUpload(uint8_t(seat), bytes.data(), bytes.size());
		HostLog(fmt::format("seat {}'s upload: {} bytes, {} parts{}", seat, size, result.accepted, result.rejected ? ", refused" : ""));
	}
	for (int32_t id : done) {
		vh_offered_file_drop(id);
	}
}

// the command buffer for one seat's input (Valhalla's command_max is at most 1024 bytes)
// ValhallaIOStats: what the archives cost, at host ticks 1, 2, 4, 8..., with the game's state
// hash (the module's memory differs with how the game's files are stored; the game must not)
void LogIOStats(const Valhalla::Server& server)
{
	static uint64_t ticks = 0;
	++ticks;
	if (ticks & (ticks - 1)) return;
	const FileSourceStats io = GetFileSourceStats();
	const DecompressedCacheStats cache = GetDecompressedCacheStats();
	HostLog(fmt::format("io at host tick {}: game state 0x{:016X}; {} archives opened ({} open), {} reads, {} bytes, {} distinct 64 KiB chunks "
			    "of {} ({:.1f} of {:.1f} MiB); decompressed cache {} KiB, {} misses",
			    ticks, server.StateHash(), io.opened, io.openNow, io.reads, io.bytesRead, io.chunksTouched, (io.bytesOfFiles + 65535) / 65536,
			    double(io.chunksTouched) / 16.0, double(io.bytesOfFiles) / (1024.0 * 1024.0), cache.bytes / 1024, cache.misses));
}

// Valhalla's player_active and player_generation, as last seen: seats join and leave
// mid-session (SPEC §20.4, §24.18)
struct SeatSeen {
	bool on = true;
	int32_t generation = -1; // -1: not read yet
};

std::vector<SeatSeen>& SeatsSeen()
{
	static std::vector<SeatSeen> seen;
	return seen;
}

// before a tick's commands: who left gives the host its party members back, who joined gets the
// details sent before it came with the next tick's events (details go out only when they
// change; the host sends it a key view itself). A seat whose join count moved while it looked
// active both times was left and taken again in one tick: a leave, then a join. Returns the
// seats that joined (the first call: every active seat).
std::vector<uint8_t> FollowSeats(Valhalla::Server& server, bool first)
{
	std::vector<SeatSeen>& seen = SeatsSeen();
	const uint8_t seats = server.Config().seats;
	seen.resize(seats);
	std::vector<uint8_t> joined;
	for (uint8_t p = 0; p < seats; ++p) {
		const bool on = vh_player_active(p) != 0;
		const int32_t generation = vh_player_generation(p);
		const bool rejoined = !first && on && seen[p].on && seen[p].generation >= 0 && generation != seen[p].generation;
		const bool changed = first || on != seen[p].on || rejoined;
		seen[p].generation = generation;
		if (!changed) continue;
		if (rejoined) server.SetSeatActive(p, false, true);
		seen[p].on = on;
		server.SetSeatActive(p, on, !first);
		if (on) joined.push_back(p);
	}
	return joined;
}

std::vector<uint8_t>& CommandBuffer()
{
	static std::vector<uint8_t> buffer;
	return buffer;
}

void Publish(Valhalla::Server& server)
{
	const uint8_t seats = server.Config().seats;
	for (uint8_t p = 0; p < seats; ++p) {
		if (!vh_player_active(p)) continue;
		const std::vector<uint8_t>& view = server.View(p);
		vh_view_publish(p, view.data(), view.size());
	}
	size_t sent = 0;
	for (const Valhalla::OutEvent& event : server.Events()) {
		// the server keeps a tick's events below this; Valhalla traps beyond 1024 per call
		if (++sent > ValhallaMaxEventsPerCall) break;
		if (vh_event_send(event.seat, event.bytes.data(), event.bytes.size()) != 0) {
			HostLog("the tick is full: an event was not sent");
			break;
		}
	}
}

}

namespace GemRB {
namespace Valhalla {

	Server* ExportedServer()
	{
		return TheServer().Started() ? &TheServer() : nullptr;
	}

	bool ParseServerConfig(const std::string& text, ServerConfig& config, bool& seedGiven, std::string* error)
	{
		size_t start = 0;
		unsigned int line = 0;
		bool demoPartyGiven = false;
		while (start <= text.size()) {
			size_t end = text.find('\n', start);
			if (end == std::string::npos) end = text.size();
			const std::string raw = Trim(text.substr(start, end - start));
			start = end + 1;
			++line;
			if (raw.empty() || raw[0] == '#') continue;
			const size_t eq = raw.find('=');
			if (eq == std::string::npos) {
				if (error) *error = fmt::format("server config line {}: no '='", line);
				return false;
			}
			const std::string key = Trim(raw.substr(0, eq));
			const std::string value = Trim(raw.substr(eq + 1));
			unsigned long long n = 0;
			bool ok = true;
			if (key == "ValhallaTicksPerSimTick") {
				ok = ParseUnsigned(value, 60, n) && n > 0;
				config.hostTicksPerSimTick = unsigned(n);
			} else if (key == "ValhallaViewMax") {
				ok = ParseUnsigned(value, MaxViewSize, n);
				config.viewMax = size_t(n);
			} else if (key == "ValhallaCommandMax") {
				ok = ParseUnsigned(value, 1024, n) && n > 0;
				config.commandMax = size_t(n);
			} else if (key == "ValhallaHostSeat") {
				ok = ParseUnsigned(value, 255, n);
				config.hostSeat = uint8_t(n);
			} else if (key == "ValhallaDemoParty") {
				ok = ParseUnsigned(value, 1, n);
				config.demoParty = n != 0;
				demoPartyGiven = true;
			} else if (key == "ValhallaAutoUnpause") {
				ok = ParseUnsigned(value, 1, n);
				config.autoUnpause = n != 0;
			} else if (key == "ValhallaViewVersion") {
				ok = ParseUnsigned(value, 2, n) && n >= 1;
				config.viewVersion = uint8_t(n);
			} else if (key == "ValhallaDetails") {
				ok = ParseUnsigned(value, 1, n);
				config.details = n != 0;
			} else if (key == "ValhallaIOStats") {
				ok = ParseUnsigned(value, 1, n);
				config.ioStats = n != 0;
			} else if (key == "ValhallaLogLevel") {
				ok = ParseUnsigned(value, 5, n) && n > 0;
				config.logLevel = uint8_t(n);
			} else if (key == "ValhallaSeats") {
				ok = ParseUnsigned(value, MaxSeats, n);
				config.seatLimit = uint8_t(n);
			} else if (key == "ValhallaTestSave") {
				ok = ParseUnsigned(value, 0xFFFFFFFFULL, n);
				config.testSaveAt = uint32_t(n);
			} else if (key == "ValhallaTestLoad") {
				ok = ParseUnsigned(value, 0xFFFFFFFFULL, n);
				config.testLoadAt = uint32_t(n);
			} else if (key == "ValhallaLogHashEvery") {
				ok = ParseUnsigned(value, 0xFFFFFFFFULL, n);
				config.logHashEvery = uint32_t(n);
			} else if (key == "ValhallaSeed") {
				ok = ParseUnsigned(value, ~0ULL, n);
				config.seed = n;
				seedGiven = true;
			} else if (key.empty()) {
				ok = false;
			} else {
				// engine settings, and ValhallaLoadSave/ValhallaMasterScript (Server::StartEngine)
				// (auto: decided when the engine looks for a save, below)
				if (key == "ValhallaLoadSave" && value != "auto" && !demoPartyGiven) config.demoParty = false;
				config.settings.Set(key, value);
			}
			if (!ok) {
				if (error) *error = fmt::format("server config line {}: bad value for {}", line, key);
				return false;
			}
		}
		return true;
	}

}
}

extern "C"
{
	VALHALLA_EXPORT(valhalla_server_init)
	void valhalla_server_init(void)
	{
		StartHostCall();
		struct EndCall {
			~EndCall() { EndHostCall(); }
		} endCall;
		// synchronous logging: no threads in a session server
		ToggleLogging(true, false, true);
		SetMainLogLevel(FATAL); // every message reaches the writer, which filters
		auto hostLog = std::make_shared<HostLogWriter>(ERROR);
		AddLogWriter(hostLog);

		Valhalla::ServerConfig config;
		// the interim file layout (fork/VALHALLA.md, "Game files"): ROM files under /rom, the cache in /cache
		config.settings.Set("GameType", "demo");
		config.settings.Set("GamePath", "/rom/game");
		config.settings.Set("GemRBPath", "/rom/gemrb");
		config.settings.Set("CachePath", "/cache");
		config.settings.Set("SavePath", "/cache");

		bool seedGiven = false;
		// 0: not in the config, then the manifest's tick_hz says (below)
		config.hostTicksPerSimTick = 0;
		// the ROM's config, then what a layer adds (server/game/valhalla.cfg: the seats of a
		// converted game, make-save-layer.sh); a later line wins
		for (const char* cfgName : { "server/gemrb.cfg", "server/game/valhalla.cfg" }) {
			const std::string cfgPath = cfgName;
			const int64_t size = vh_asset_size64(cfgPath.data(), cfgPath.size());
			if (size > ValhallaMaxConfigSize) {
				HostLog(cfgPath + " is too large");
				return;
			}
			if (size <= 0) continue;
			std::string text(size_t(size), '\0');
			const int64_t read = vh_asset_read_at(cfgPath.data(), cfgPath.size(), 0, &text[0], text.size());
			if (read != size) {
				HostLog(cfgPath + " could not be read");
				return;
			}
			std::string error;
			if (!Valhalla::ParseServerConfig(text, config, seedGiven, &error)) {
				HostLog(cfgPath + ": " + error);
				return;
			}
		}
		if (!seedGiven) {
			config.seed = uint64_t(vh_seed());
		}
		if (config.hostTicksPerSimTick == 0) {
			// the simulation's 15 Hz from the manifest's requirements.tick_hz (15: every host
			// tick, 60: every fourth); a rate that is no multiple of 15 rounds to the nearest
			const int32_t hz = vh_tick_hz();
			config.hostTicksPerSimTick = unsigned(std::max(1, std::min(60, (std::max(1, hz) + 7) / 15)));
		}

		hostLog->level = LogLevel(config.logLevel);
		const int32_t players = vh_player_count();
		config.seats = uint8_t(players < 1 ? 1 : (players > Valhalla::MaxSeats ? Valhalla::MaxSeats : players));
		if (config.seatLimit && config.seatLimit < config.seats) config.seats = config.seatLimit;

		EnableFileSourceStats(config.ioStats);
		std::string error;
		// one recognisable line: the server then idles, its ticks do nothing
		bool loadedSave = false;
		if (!Valhalla::Server::StartEngine(config.settings, config.seed, &error, &loadedSave)) {
			HostLog("server start failed: " + error);
			return;
		}
		// the game the save holds, not the demo's new party
		if (loadedSave || Valhalla::Server::StartedLobby()) config.demoParty = false;
		if (!TheServer().Start(config, &error)) {
			HostLog("server start failed: " + error);
			return;
		}
		// the save it started from goes to every seat as it joins (the save channel)
		TheServer().SetSessionSave(Valhalla::Server::StartedSave(), Valhalla::Server::StartedMaster());
		CommandBuffer().assign(TheServer().Config().commandMax, 0);
		FollowSeats(TheServer(), true);
		Publish(TheServer());
	}

	VALHALLA_EXPORT(valhalla_server_tick)
	void valhalla_server_tick(void)
	{
		StartHostCall();
		struct EndCall {
			~EndCall() { EndHostCall(); }
		} endCall;
		Valhalla::Server& server = TheServer();
		if (!server.Started()) return; // init failed (and said why): an idle server
		std::vector<uint8_t>& buffer = CommandBuffer();
		// a seat that joined gets the session's savegame, so its client loads the same game (the
		// seats active at init get it on the first tick)
		static bool firstTick = true;
		std::vector<uint8_t> joined = FollowSeats(server, false);
		if (firstTick) {
			firstTick = false;
			joined.clear();
			for (uint8_t p = 0; p < server.Config().seats; ++p) {
				if (vh_player_active(p)) joined.push_back(p);
			}
		}
		for (uint8_t p : joined) {
			server.SendSessionSave(p);
		}
		// a client's upload that arrived whole this tick, before the commands that use it
		TakeInbox(server);
		const uint8_t seats = server.Config().seats;
		for (uint8_t p = 0; p < seats; ++p) {
			const int32_t n = vh_command(p, buffer.data(), buffer.size());
			if (n <= 0) continue; // empty or absent
			// longer than the buffer: the host copied only a part; Submit() refuses it by length
			server.Submit(p, buffer.data(), size_t(n));
		}
		if (server.HostTick()) {
			Publish(server);
			for (const std::string& note : server.TakeNotes()) {
				HostLog(note);
			}
			const uint32_t every = server.Config().logHashEvery;
			if (every && server.SimTicks() % every == 0) {
				HostLog(fmt::format("tick {}: game state 0x{:016X}", server.SimTicks(), server.StateHash()));
			}
		}
		if (!server.Started()) return;
		if (server.Config().ioStats) LogIOStats(server);
	}
}
