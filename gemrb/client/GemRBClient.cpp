// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// gemrb-client (fork/CLIENT.md §6): GemRB showing a gemrb-server's game. The engine starts as
// usual (video, audio, the GUI scripts); once the GUI enters a game, that game becomes the
// mirror of the server's views and the GUI's commands go to the server.
//
//   gemrb-client --connect HOST:PORT [--seat N] [--check] [--script combat|dialogue|walk] [--ticks N] [gemrb options]
//
// --check compares the mirror with every view (exit status 1 at the first difference), and
// --script plays the cross-process check's commands through the GUI's own functions.

#include "ClientPlay.h"
#include "Interface.h"
#include "PluginMgr.h"

#include "Logging/Loggers/Stdio.h"
#include "Logging/Logging.h"
#include "Net/NetPlay.h"
#include "Net/SocketTransport.h"

#include <algorithm>
#include <clocale>
#include <cstdio>
#include <string>
#include <vector>

using namespace GemRB;

static void Usage()
{
	fprintf(stderr, "usage: gemrb-client --connect HOST:PORT [--seat N] [--check] [--script combat|dialogue|walk] [--ticks N] [gemrb options]\n");
}

int main(int argc, char* argv[])
{
	setlocale(LC_ALL, "");
	std::string address;
	unsigned long seat = ClientNet::AnySeat;
	ClientOptions options;
	std::vector<char*> rest { argv[0] };
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		const bool hasValue = i + 1 < argc;
		try {
			if (arg == "--connect" && hasValue) {
				address = argv[++i];
			} else if (arg == "--seat" && hasValue) {
				seat = std::stoul(argv[++i]);
			} else if (arg == "--ticks" && hasValue) {
				options.ticks = uint32_t(std::stoul(argv[++i]));
			} else if (arg == "--script" && hasValue) {
				options.script = argv[++i];
			} else if (arg == "--check") {
				options.check = true;
			} else {
				rest.push_back(argv[i]);
			}
		} catch (const std::exception&) {
			Usage();
			return 2;
		}
	}
	std::string host;
	uint16_t port = 0;
	if (address.empty() || !NetPlay::ParseAddress(address, host, port) || (seat > 15 && seat != ClientNet::AnySeat) ||
	    (!options.script.empty() && options.script != "combat" && options.script != "dialogue" && options.script != "walk")) {
		Usage();
		return 2;
	}
	rest.push_back(nullptr);

	ClientPlay* play = nullptr;
	int status = 0;
	try {
		auto cfg = LoadFromArgs(int(rest.size() - 1), rest.data());
		if (cfg.Logging) ToggleLogging(cfg.Logging);
		AddLogWriter(createStdioLogWriter());

		std::string error;
		auto transport = SocketTransport::Connect(host, port, error);
		if (!transport) {
			Log(FATAL, "Client", "Cannot connect to {}: {}", address, error);
			return 1;
		}
		Interface gemrb(std::move(cfg));
		auto client = std::make_unique<ClientPlay>(std::move(transport), uint8_t(seat), options);
		play = client.get();
		gemrb.SetPresentationClient(std::move(client));
		gemrb.Main();
		const bool failed = play->Failed();
		if (options.check) {
			fprintf(stderr, "gemrb-client: %llu views checked, %zu party sheets imported, %zu dialogue choices, %zu dialogues closed%s%s\n",
				(unsigned long long) play->ViewsChecked(), play->Presenter().Imported(), play->DialogueChoices(), play->DialoguesClosed(),
				failed ? ", failed: " : "", failed ? play->Error().c_str() : "");
		}
		if (failed) status = 1;
		std::vector<uint32_t> times = play->FrameTimes();
		if (!times.empty()) {
			std::sort(times.begin(), times.end());
			double sum = 0;
			for (uint32_t t : times) {
				sum += t;
			}
			fprintf(stderr, "gemrb-client: %zu frames, frame time mean %.3f ms, median %.3f ms, p95 %.3f ms\n", times.size(),
				sum / double(times.size()) / 1000.0, times[times.size() / 2] / 1000.0, times[times.size() * 95 / 100] / 1000.0);
		}
	} catch (CoreInitializationException& cie) {
		Log(FATAL, "Main", "Aborting due to fatal error... {}", cie);
		return GEM_ERROR;
	}

	VideoDriver.reset();
	PluginMgr::Get()->RunCleanup();
	return status;
}
