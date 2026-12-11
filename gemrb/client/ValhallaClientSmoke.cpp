// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// gemrb-valhalla-client-smoke (fork/CLIENT.md, M5): plays a recorded session (gemrb-server
// --dump-views) into the Valhalla client's engine side as the host would, one view per sim
// tick and four renders per view (60 Hz), checks the mirror against every view (--check) and
// measures the time of view updates and renders. Built natively and for wasm32-wasip1, so the
// two can be compared.

#include "Interface.h"
#include "InterfaceConfig.h"
#include "ValhallaClient.h"
#include "ValhallaServer.h"

#include "Logging/Logging.h"

#include <algorithm>
#include <chrono>
#include <clocale>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace GemRB;

namespace {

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

struct Record {
	uint32_t tick = 0;
	std::vector<uint8_t> view;
	std::vector<std::vector<uint8_t>> events;
};

// the dump is read like any untrusted input: every length checked against what is left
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

struct Stats {
	std::vector<double> ms;
	void Add(double v) { ms.push_back(v); }
	std::string Describe()
	{
		if (ms.empty()) return "none";
		std::sort(ms.begin(), ms.end());
		double sum = 0;
		for (double v : ms) {
			sum += v;
		}
		return fmt::format("mean {:.3f} ms, median {:.3f} ms, p95 {:.3f} ms ({} samples)", sum / double(ms.size()), ms[ms.size() / 2],
				   ms[ms.size() * 95 / 100], ms.size());
	}
};

double Since(std::chrono::steady_clock::time_point start)
{
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

}

int main(int argc, char* argv[])
{
	setlocale(LC_ALL, "C");
	std::string configFile;
	std::string viewsFile;
	std::vector<std::pair<std::string, std::string>> overrides;
	bool check = false;
	unsigned long framesPerView = 4;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		const bool hasValue = i + 1 < argc;
		if ((arg == "-c" || arg == "--config") && hasValue) {
			configFile = argv[++i];
		} else if ((arg == "-s" || arg == "--set") && hasValue) {
			const std::string kv = argv[++i];
			const auto eq = kv.find('=');
			if (eq == std::string::npos) return 2;
			overrides.emplace_back(kv.substr(0, eq), kv.substr(eq + 1));
		} else if (arg == "--views" && hasValue) {
			viewsFile = argv[++i];
		} else if (arg == "--frames-per-view" && hasValue) {
			framesPerView = std::strtoul(argv[++i], nullptr, 10);
		} else if (arg == "--check") {
			check = true;
		} else {
			fprintf(stderr, "usage: gemrb-valhalla-client-smoke [-c CFG] [-s KEY=VALUE]... --views FILE [--check] [--frames-per-view N]\n");
			return 2;
		}
	}
	if (viewsFile.empty() || framesPerView < 1 || framesPerView > 60) return 2;

	ToggleLogging(true, false, true);
	SetMainLogLevel(FATAL);
	AddLogWriter(std::make_shared<StderrLogWriter>(ERROR));

	std::vector<Record> records;
	if (!ReadDump(viewsFile, records) || records.empty()) {
		fprintf(stderr, "gemrb-valhalla-client-smoke: cannot read %s\n", viewsFile.c_str());
		return 1;
	}

	InterfaceConfig settings;
	if (!configFile.empty()) settings = LoadFromCFG(configFile);
	for (const auto& entry : overrides) {
		settings.Set(entry.first, entry.second);
	}
	if (!settings.Contains("CacheInMemory")) settings.Set("CacheInMemory", "1");

	int status = 0;
	{
		ValhallaClient client;
		std::string error;
		const auto startTime = std::chrono::steady_clock::now();
		if (!client.Start(std::move(settings), &error)) {
			fprintf(stderr, "gemrb-valhalla-client-smoke: %s\n", error.c_str());
			return 1;
		}
		const double startMs = Since(startTime);
		Stats updates;
		Stats renders;
		Stats frames; // what a 60 Hz frame costs: a render, plus a view update every framesPerView frames
		size_t viewBytes = 0;
		uint64_t hostTick = 0;
		size_t mostAreas = 0; // in one view (party members in other areas)
		for (const Record& record : records) {
			const auto u = std::chrono::steady_clock::now();
			const uint64_t nowMs = hostTick * 1000 / 60;
			for (const auto& event : record.events) {
				client.ApplyEvent(event.data(), event.size());
			}
			if (!client.ApplyView(record.view.data(), record.view.size(), nowMs)) {
				fprintf(stderr, "gemrb-valhalla-client-smoke: the view of tick %u does not apply\n", record.tick);
				status = 1;
				break;
			}
			const double updateMs = Since(u);
			updates.Add(updateMs);
			mostAreas = std::max(mostAreas, client.World().Latest().areas.size());
			viewBytes += record.view.size();
			if (check) {
				const std::string why = client.Check();
				if (!why.empty()) {
					fprintf(stderr, "gemrb-valhalla-client-smoke: tick %u: %s\n", record.tick, why.c_str());
					status = 1;
					break;
				}
			}
			for (unsigned long f = 0; f < framesPerView; ++f) {
				const auto r = std::chrono::steady_clock::now();
				client.Render(hostTick * 1000 / 60);
				const double renderMs = Since(r);
				renders.Add(renderMs);
				frames.Add(renderMs + (f == 0 ? updateMs : 0));
				++hostTick;
			}
		}
		fmt::print("client: {} views ({:.0f} bytes on average), {} party sheets imported, engine start {:.1f} ms\n", records.size(),
			   double(viewBytes) / double(records.size()), client.Presenter().Imported(), startMs);
		fmt::print("  view update: {}\n", updates.Describe());
		fmt::print("  render:      {}\n", renders.Describe());
		fmt::print("  frame:       {}\n", frames.Describe());
		if (check && status == 0) fmt::print("  the mirror matched all {} views, up to {} areas in one\n", records.size(), mostAreas);
	}
	Valhalla::Server::StopEngine();
	return status;
}
