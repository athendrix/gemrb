// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The Valhalla session server ABI (Valhalla docs/SPEC.md §20.1, fork/VALHALLA.md): the exports
// valhalla_server_init() and valhalla_server_tick() over the native Valhalla::Server, talking to
// the host through Valhalla's real server imports (module "valhalla": log, seed, player_count,
// player_active, command, view_publish, event_send, asset_size, asset_read).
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

// engine messages up to a level, to the host's log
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

// Valhalla's player_active, as last seen: seats join and leave mid-session (SPEC §24.18)
std::vector<bool>& SeatsSeen()
{
	static std::vector<bool> seen;
	return seen;
}

// before a tick's commands: who left gives the host its party members back, who joined gets the
// details sent before it came with the next tick's events (details go out only when they
// change; the host sends it a key view itself)
void FollowSeats(Valhalla::Server& server, bool first)
{
	std::vector<bool>& seen = SeatsSeen();
	const uint8_t seats = server.Config().seats;
	seen.resize(seats, true);
	for (uint8_t p = 0; p < seats; ++p) {
		const bool on = vh_player_active(p) != 0;
		if (!first && on == seen[p]) continue;
		seen[p] = on;
		server.SetSeatActive(p, on, !first);
	}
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
		vh_event_send(event.seat, event.bytes.data(), event.bytes.size());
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
			} else if (key == "ValhallaSeed") {
				ok = ParseUnsigned(value, ~0ULL, n);
				config.seed = n;
				seedGiven = true;
			} else if (key.empty()) {
				ok = false;
			} else {
				// engine settings, and ValhallaLoadSave/ValhallaMasterScript (Server::StartEngine)
				if (key == "ValhallaLoadSave" && !demoPartyGiven) config.demoParty = false;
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
		// synchronous logging: no threads in a session server
		ToggleLogging(true, false, true);
		SetMainLogLevel(FATAL); // every message reaches the writer, which filters
		AddLogWriter(std::make_shared<HostLogWriter>(ERROR));

		Valhalla::ServerConfig config;
		// the interim file layout (fork/VALHALLA.md, "Game files"): ROM files under /rom, the cache in /cache
		config.settings.Set("GameType", "demo");
		config.settings.Set("GamePath", "/rom/game");
		config.settings.Set("GemRBPath", "/rom/gemrb");
		config.settings.Set("CachePath", "/cache");
		config.settings.Set("SavePath", "/cache");

		bool seedGiven = false;
		static const char cfgPath[] = "server/gemrb.cfg";
		const int32_t size = vh_asset_size(cfgPath, sizeof(cfgPath) - 1);
		if (size > ValhallaMaxConfigSize) {
			HostLog("server/gemrb.cfg is too large");
			return;
		}
		if (size > 0) {
			std::string text(size_t(size), '\0');
			const int32_t read = vh_asset_read(cfgPath, sizeof(cfgPath) - 1, &text[0], text.size());
			if (read != size) {
				HostLog("server/gemrb.cfg could not be read");
				return;
			}
			std::string error;
			if (!Valhalla::ParseServerConfig(text, config, seedGiven, &error)) {
				HostLog(error);
				return;
			}
		}
		if (!seedGiven) {
			config.seed = uint64_t(vh_seed());
		}

		const int32_t players = vh_player_count();
		config.seats = uint8_t(players < 1 ? 1 : (players > Valhalla::MaxSeats ? Valhalla::MaxSeats : players));

		EnableFileSourceStats(config.ioStats);
		std::string error;
		// one recognisable line: the server then idles, its ticks do nothing
		if (!Valhalla::Server::StartEngine(config.settings, config.seed, &error)) {
			HostLog("server start failed: " + error);
			return;
		}
		if (!TheServer().Start(config, &error)) {
			HostLog("server start failed: " + error);
			return;
		}
		CommandBuffer().assign(TheServer().Config().commandMax, 0);
		FollowSeats(TheServer(), true);
		Publish(TheServer());
	}

	VALHALLA_EXPORT(valhalla_server_tick)
	void valhalla_server_tick(void)
	{
		Valhalla::Server& server = TheServer();
		if (!server.Started()) return; // init failed (and said why): an idle server
		std::vector<uint8_t>& buffer = CommandBuffer();
		FollowSeats(server, false);
		const uint8_t seats = server.Config().seats;
		for (uint8_t p = 0; p < seats; ++p) {
			const int32_t n = vh_command(p, buffer.data(), buffer.size());
			if (n <= 0) continue; // empty or absent
			// longer than the buffer: the host copied only a part; Submit() refuses it by length
			server.Submit(p, buffer.data(), size_t(n));
		}
		if (server.HostTick()) Publish(server);
		if (server.Config().ioStats) LogIOStats(server);
	}
}
