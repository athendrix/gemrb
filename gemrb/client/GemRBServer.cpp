// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// gemrb-server (fork/CLIENT.md §3): the headless simulation as a Valhalla::Server, serving
// gemrb-client processes over TCP. In real time it ticks at 15 Hz; with --lockstep it ticks
// once every client acknowledged the last view (tests: the same ticks whatever the timing).
// --record writes the command lists the clients sent, by tick; --replay submits such a file
// straight to a server without any network (the direct feed); --hashes writes the state hash
// after every tick, so the two runs can be compared.

#include "ClientLink.h"
#include "Determinism.h"
#include "Game.h"
#include "GoldenScenarios.h"
#include "Interface.h"
#include "InterfaceConfig.h"
#include "ValhallaServer.h"

#include "GameScript/GSUtils.h"
#include "Logging/Logging.h"
#include "Net/SocketTransport.h"
#include "Scriptable/Actor.h"

#include <chrono>
#include <clocale>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <thread>
#include <vector>

using namespace GemRB;

namespace {

void Usage()
{
	fprintf(stderr,
		"usage: gemrb-server [-c CFG] [-s KEY=VALUE]... [--port N] [--port-file FILE] [--seats N]\n"
		"                    [--lockstep] [--ticks N] [--combat] [--record FILE] [--replay FILE] [--hashes FILE]\n"
		"  --port N         listen on this TCP port of the loopback interface (0: any free one)\n"
		"  --any-interface  listen on every interface (the default is loopback only)\n"
		"  --port-file F    write the port listened on to F (tests)\n"
		"  --lockstep       tick once every client acknowledged the last view (else 15 Hz real time)\n"
		"  --ticks N        stop after N simulation ticks\n"
		"  --combat         the golden combat scenario's setup (a rabbit next to the party)\n"
		"  --split          the second party member starts in the demo's other area (ar0110)\n"
		"  --record F       write the command lists clients sent, by tick\n"
		"  --replay F       no network: submit a --record file directly, tick by tick\n"
		"  --hashes F       write the state hash after every tick\n"
		"  --dump-views F   write seat 0's view and events after every tick (gemrb-valhalla-client-smoke)\n");
}

std::string Hex(const std::vector<uint8_t>& bytes)
{
	static const char digits[] = "0123456789abcdef";
	std::string out;
	out.reserve(bytes.size() * 2);
	for (uint8_t b : bytes) {
		out += digits[b >> 4];
		out += digits[b & 15];
	}
	return out;
}

bool Unhex(const std::string& text, std::vector<uint8_t>& out)
{
	if (text.size() % 2 || text.size() > 2 * ClientNet::MaxCommandBytes) return false;
	out.clear();
	const auto nibble = [](char c) {
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return c - 'a' + 10;
		return -1;
	};
	for (size_t i = 0; i < text.size(); i += 2) {
		const int hi = nibble(text[i]);
		const int lo = nibble(text[i + 1]);
		if (hi < 0 || lo < 0) return false;
		out.push_back(uint8_t(hi << 4 | lo));
	}
	return true;
}

// engine messages up to a level, to stderr
class StderrLogWriter : public Logger::LogWriter {
public:
	using LogWriter::LogWriter;
	void WriteLogMessage(const Logger::LogMessage& msg) override
	{
		if (msg.level > level) return;
		fmt::print(stderr, "[{}] {}\n", msg.owner, msg.message);
	}
	void Flush() override { fflush(stderr); }
};

struct Recorded {
	uint8_t seat;
	std::vector<uint8_t> list;
};

}

int main(int argc, char* argv[])
{
	setlocale(LC_ALL, "C");
	std::string configFile;
	std::vector<std::pair<std::string, std::string>> overrides;
	unsigned long port = 0;
	std::string portFile;
	unsigned long seats = 1;
	bool lockstep = false;
	bool anyInterface = false;
	unsigned long ticks = 0;
	bool combat = false;
	bool split = false;
	std::string recordFile;
	std::string replayFile;
	std::string hashFile;
	std::string dumpFile;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		const bool hasValue = i + 1 < argc;
		try {
			if ((arg == "-c" || arg == "--config") && hasValue) {
				configFile = argv[++i];
			} else if ((arg == "-s" || arg == "--set") && hasValue) {
				const std::string kv = argv[++i];
				const auto eq = kv.find('=');
				if (eq == std::string::npos) {
					Usage();
					return 2;
				}
				overrides.emplace_back(kv.substr(0, eq), kv.substr(eq + 1));
			} else if (arg == "--port" && hasValue) {
				port = std::stoul(argv[++i]);
			} else if (arg == "--port-file" && hasValue) {
				portFile = argv[++i];
			} else if (arg == "--seats" && hasValue) {
				seats = std::stoul(argv[++i]);
			} else if (arg == "--ticks" && hasValue) {
				ticks = std::stoul(argv[++i]);
			} else if (arg == "--record" && hasValue) {
				recordFile = argv[++i];
			} else if (arg == "--replay" && hasValue) {
				replayFile = argv[++i];
			} else if (arg == "--hashes" && hasValue) {
				hashFile = argv[++i];
			} else if (arg == "--dump-views" && hasValue) {
				dumpFile = argv[++i];
			} else if (arg == "--lockstep") {
				lockstep = true;
			} else if (arg == "--any-interface") {
				anyInterface = true;
			} else if (arg == "--combat") {
				combat = true;
			} else if (arg == "--split") {
				split = true;
			} else {
				Usage();
				return 2;
			}
		} catch (const std::exception&) {
			Usage();
			return 2;
		}
	}
	if (port > 0xFFFF || seats < 1 || seats > Valhalla::MaxSeats || ticks > 10000000) {
		Usage();
		return 2;
	}

	ToggleLogging(true, false, true);
	SetMainLogLevel(FATAL);
	AddLogWriter(std::make_shared<StderrLogWriter>(WARNING));

	InterfaceConfig settings;
	if (!configFile.empty()) settings = LoadFromCFG(configFile);
	for (const auto& entry : overrides) {
		settings.Set(entry.first, entry.second);
	}
	if (!settings.Contains("CacheInMemory")) settings.Set("CacheInMemory", "1");
	std::string error;
	if (!Valhalla::Server::StartEngine(std::move(settings), Determinism::DefaultSeed, &error)) {
		fprintf(stderr, "gemrb-server: %s\n", error.c_str());
		return 1;
	}

	int status = 0;
	{
		Valhalla::Server server;
		Valhalla::ServerConfig config;
		config.seats = uint8_t(seats);
		config.hostTicksPerSimTick = 1;
		config.autoUnpause = false; // the players unpause
		if (!server.Start(config, &error)) {
			fprintf(stderr, "gemrb-server: %s\n", error.c_str());
			Valhalla::Server::StopEngine();
			return 1;
		}
		if (combat) GoldenScenarios::CombatSetup(server.GetGame());
		if (split) {
			// a party in two areas: every seat's view carries both (fork/CLIENT.md §4.2)
			Actor* pc = server.GetGame()->GetPC(1, false);
			if (!pc) {
				fprintf(stderr, "gemrb-server: --split needs two party members\n");
				Valhalla::Server::StopEngine();
				return 1;
			}
			MoveBetweenAreasCore(pc, ResRef("ar0110"), Point(400, 400), -1, true);
		}

		std::ofstream hashes;
		if (!hashFile.empty()) hashes.open(hashFile);
		std::ofstream dump;
		if (!dumpFile.empty()) {
			dump.open(dumpFile, std::ios::binary);
			dump.write("GVD1", 4);
		}
		const auto put32 = [&dump](uint32_t v) {
			const char b[4] = { char(v), char(v >> 8), char(v >> 16), char(v >> 24) };
			dump.write(b, 4);
		};
		const auto tick = [&]() {
			server.HostTick();
			if (hashes.is_open()) hashes << server.SimTicks() << ' ' << std::hex << server.StateHash() << std::dec << '\n';
			if (dump.is_open()) {
				// a record: tick, view, then seat 0's events
				const std::vector<uint8_t>& view = server.View(0);
				put32(server.SimTicks());
				put32(uint32_t(view.size()));
				dump.write(reinterpret_cast<const char*>(view.data()), std::streamsize(view.size()));
				std::vector<const Valhalla::OutEvent*> mine;
				for (const Valhalla::OutEvent& event : server.Events()) {
					if (event.seat < 0 || event.seat == 0) mine.push_back(&event);
				}
				put32(uint32_t(mine.size()));
				for (const Valhalla::OutEvent* event : mine) {
					put32(uint32_t(event->bytes.size()));
					dump.write(reinterpret_cast<const char*>(event->bytes.data()), std::streamsize(event->bytes.size()));
				}
			}
		};

		if (!replayFile.empty()) {
			// the direct feed: no network, the recorded lists submitted at their ticks
			std::multimap<unsigned long, Recorded> lists;
			std::ifstream in(replayFile);
			std::string line;
			while (std::getline(in, line)) {
				std::istringstream fields(line);
				unsigned long at = 0;
				unsigned int seat = 0;
				std::string hex;
				Recorded entry;
				if (!(fields >> at >> seat >> hex) || seat >= seats || !Unhex(hex, entry.list)) {
					fprintf(stderr, "gemrb-server: bad line in %s: %s\n", replayFile.c_str(), line.c_str());
					status = 1;
					break;
				}
				entry.seat = uint8_t(seat);
				lists.emplace(at, std::move(entry));
			}
			for (unsigned long t = 1; status == 0 && t <= ticks; ++t) {
				const auto range = lists.equal_range(t);
				for (auto it = range.first; it != range.second; ++it) {
					server.Submit(it->second.seat, it->second.list.data(), it->second.list.size());
				}
				tick();
			}
		} else {
			auto listener = SocketListener::Listen(uint16_t(port), error, !anyInterface);
			if (!listener) {
				fprintf(stderr, "gemrb-server: %s\n", error.c_str());
				Valhalla::Server::StopEngine();
				return 1;
			}
			const uint16_t listening = listener->Port();
			fprintf(stderr, "gemrb-server: listening on port %u\n", unsigned(listening));
			if (!portFile.empty()) {
				std::ofstream(portFile) << listening << '\n';
			}
			LinkServer host(server, std::move(listener));
			std::ofstream record;
			if (!recordFile.empty()) {
				record.open(recordFile);
				host.commandObserver = [&](uint8_t seat, const std::vector<uint8_t>& list) {
					record << (server.SimTicks() + 1) << ' ' << unsigned(seat) << ' ' << Hex(list) << '\n';
				};
			}

			using Clock = std::chrono::steady_clock;
			const auto tickLength = std::chrono::milliseconds(1000 / 15);
			auto next = Clock::now();
			auto lastProgress = Clock::now();
			bool hadClients = false;
			while (!ticks || server.SimTicks() < ticks) {
				host.Poll();
				const size_t welcomed = host.Welcomed();
				hadClients = hadClients || welcomed > 0;
				if (hadClients && host.Clients() == 0) {
					fprintf(stderr, "gemrb-server: every client left\n");
					break;
				}
				bool run = false;
				if (lockstep) {
					run = welcomed >= seats && host.AllAcknowledged();
				} else {
					run = welcomed > 0 && Clock::now() >= next;
				}
				if (run) {
					next += tickLength;
					if (Clock::now() > next + tickLength * 4) next = Clock::now(); // fell behind: no burst
					tick();
					host.Publish();
					lastProgress = Clock::now();
				} else if (Clock::now() - lastProgress > std::chrono::seconds(120)) {
					fprintf(stderr, "gemrb-server: no progress for two minutes\n");
					status = 1;
					break;
				} else {
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
			}
			fprintf(stderr, "gemrb-server: %u ticks, views %llu bytes (%llu raw, %llu key views), events %llu bytes\n",
				unsigned(server.SimTicks()), (unsigned long long) host.ViewBytes(), (unsigned long long) host.RawViewBytes(),
				(unsigned long long) host.KeyViews(), (unsigned long long) host.EventBytes());
		}
	}
	Valhalla::Server::StopEngine();
	return status;
}
