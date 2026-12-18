// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// gemrb-sim: the headless simulation runner (fork/ARCHITECTURE.md, S5). It starts the engine
// without video, audio, GUI or Python (UseAsLibrary, the null video and sound drivers), loads the
// demo game, runs the golden scenarios in deterministic mode and prints the state hash at every
// checkpoint. The exit status says whether they all match the recorded hashes, so the same check
// runs natively, under wasmtime (platforms/wasm) and later inside a Valhalla session server.

#include "Determinism.h"
#include "GoldenScenarios.h"
#include "Interface.h"
#include "InterfaceConfig.h"
#include "PluginMgr.h"
#include "SimHarness.h"
#include "SimRealGame.h"
#include "StateHash.h"

#include "Archive/BIFArchive.h"
#include "Logging/Logging.h"
#include "Streams/ByteSource.h"

#include <chrono>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <fmt/format.h>
#include <string>
#include <utility>
#include <vector>

using namespace GemRB;

namespace {

void Usage()
{
	fmt::print(stderr,
		   "usage: gemrb-sim [-c FILE] [-s KEY=VALUE]... [--scenario party|combat|all] [--sections] [--trace] [--verbose]\n"
		   "       gemrb-sim [-c FILE] [-s KEY=VALUE]... (--load SAVEDIR | --new-game --party A,B,...)\n"
		   "                 [--ticks N] [--hash-every N] [--master-script SCRIPT,WMP[,WMP2]] [--campaign NAME] [--save NAME]\n"
		   "  -c, --config FILE    GemRB configuration to start from (e.g. the build's tester.cfg)\n"
		   "  -s, --set KEY=VALUE  replace one setting (GamePath, GameType, GemRBPath, SavePath, CachePath,\n"
		   "                       CacheInMemory, PlayMode, ...)\n"
		   "  --scenario NAME      which golden scenario to run on the demo (default: all)\n"
		   "  --sections           print the final state's per-section hashes\n"
		   "  --trace              print the hash and per-section hashes after every tick (to find\n"
		   "                       the first tick and section where two platforms diverge)\n"
		   "  --verbose            log engine messages, not only errors\n"
		   "  --io-stats           print what was read from the game's files by position (BIFs):\n"
		   "                       files, reads, bytes, distinct 64 KiB chunks, decompressed cache\n"
		   "A real game instead of the golden scenarios:\n"
		   "  --load SAVEDIR       load the savegame in this folder (e.g. \"save/000000002-Mysave\")\n"
		   "  --new-game           start from the game's starting state (its default .gam), with\n"
		   "  --party A,B,...      pre-made characters: .CRE/.CHR files, or creature/character names\n"
		   "  --ticks N            run N ticks (default 0: only load and enter)\n"
		   "  --hash-every N       print the state hash every N ticks (default 25; 0: only at the end)\n"
		   "  --master-script S,W  the global script and world map(s) the start screen would pick\n"
		   "                       (BG2 Throne of Bhaal: BALDUR25,WORLDM25)\n"
		   "  --campaign NAME      a new game in this campaign of campaign.2da (EET: BG1, SOA, TOB)\n"
		   "  --save NAME          save the game at the end, into SavePath\n"
		   "Video, audio, the GUI scripts and deterministic mode are always set for a headless run; the\n"
		   "cache is kept in memory unless -s CacheInMemory=0.\n");
}

// engine messages up to a level, to stderr (the checkpoints go to stdout)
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

void PrintIOStats()
{
	const FileSourceStats io = GetFileSourceStats();
	const DecompressedCacheStats dc = GetDecompressedCacheStats();
	fmt::print("io: {} files opened by position ({} still open, at most {} at once), {} reads, {} bytes\n", io.opened, io.openNow,
		   io.maxOpen, io.reads, io.bytesRead);
	fmt::print("io: {} distinct 64 KiB chunks read of {} in those files ({:.1f} of {:.1f} MiB)\n", io.chunksTouched,
		   (io.bytesOfFiles + 65535) / 65536, double(io.chunksTouched) * 65536 / (1 << 20), double(io.bytesOfFiles) / (1 << 20));
	fmt::print("io: decompressed cache {} of {} KiB held, {} hits, {} misses, {} evictions, {} KiB inflated\n", dc.bytes / 1024,
		   dc.limit / 1024, dc.hits, dc.misses, dc.evictions, dc.inflatedBytes / 1024);
}

struct RunResult {
	std::vector<uint64_t> hashes;
	std::vector<StateHashSection> finalSections;
	unsigned int ticks = 0;
	double tickSeconds = 0; // time spent in ticks only (not loading, not hashing)
	bool ok = true;
};

// the options of the real-game mode (SimRealGame.h); false if arg is none of them
bool ParseRealGameOption(const std::string& arg, int argc, char* argv[], int& i, SimRealGame::Options& options)
{
	const bool hasValue = i + 1 < argc;
	if (arg == "--new-game") {
		options.newGame = true;
	} else if (!hasValue) {
		return false;
	} else if (arg == "--load") {
		options.load = argv[++i];
	} else if (arg == "--party") {
		options.party = SimRealGame::SplitList(argv[++i]);
	} else if (arg == "--master-script") {
		options.masterScript = SimRealGame::SplitList(argv[++i]);
	} else if (arg == "--campaign") {
		options.campaign = argv[++i];
	} else if (arg == "--ticks") {
		options.ticks = unsigned(std::strtoul(argv[++i], nullptr, 10));
	} else if (arg == "--hash-every") {
		options.hashEvery = unsigned(std::strtoul(argv[++i], nullptr, 10));
	} else if (arg == "--save") {
		options.saveName = argv[++i];
	} else {
		return false;
	}
	return true;
}

RunResult RunScenario(const char* name, const std::vector<SimHarness::Command>& commands, void (*setup)(Game*), bool trace)
{
	RunResult result;
	Game* game = SimHarness::LoadDemoGame();
	if (!game) {
		fmt::print(stderr, "could not load the demo game\n");
		result.ok = false;
		return result;
	}
	if (setup) setup(game);

	const auto error = [&result](const std::string& what) {
		fmt::print(stderr, "{}\n", what);
		result.ok = false;
	};

	result.hashes.push_back(ComputeStateHash(*game));
	using Clock = std::chrono::steady_clock;
	Clock::duration ticking {};
	for (unsigned int tick = 1; tick <= GoldenScenarios::Ticks; ++tick) {
		SimHarness::QueueScripted(game, commands, tick, error);
		const auto start = Clock::now();
		SimHarness::Tick(game);
		ticking += Clock::now() - start;
		if (trace) {
			std::vector<StateHashSection> sections;
			const uint64_t hash = ComputeStateHash(*game, &sections);
			fmt::print("trace {} tick {:3} 0x{:016X}\n", name, tick, hash);
			for (const auto& section : sections) {
				fmt::print("trace {} tick {:3}   {} 0x{:016X}\n", name, tick, section.name, section.hash);
			}
		}
		if (tick % GoldenScenarios::CheckpointEvery == 0 || tick == GoldenScenarios::Ticks) {
			const bool last = tick == GoldenScenarios::Ticks;
			result.hashes.push_back(ComputeStateHash(*game, last ? &result.finalSections : nullptr));
		}
	}
	result.ticks = GoldenScenarios::Ticks;
	result.tickSeconds = std::chrono::duration<double>(ticking).count();
	return result;
}

bool Report(const char* name, const RunResult& run, const std::vector<uint64_t>& golden, bool sections)
{
	size_t matching = 0;
	for (size_t i = 0; i < run.hashes.size(); ++i) {
		const unsigned int tick = std::min<unsigned int>(unsigned(i) * GoldenScenarios::CheckpointEvery, GoldenScenarios::Ticks);
		const bool same = i < golden.size() && run.hashes[i] == golden[i];
		matching += same;
		fmt::print("{} tick {:3} 0x{:016X}{}\n", name, tick, run.hashes[i], same ? "" : "  MISMATCH");
	}
	const bool ok = run.ok && matching == golden.size() && run.hashes.size() == golden.size();
	fmt::print("{}: {}/{} checkpoints match the golden hashes; {:.1f} us per tick\n", name, matching, golden.size(),
		   run.ticks ? run.tickSeconds * 1e6 / run.ticks : 0.0);
	if (sections || !ok) {
		for (const auto& section : run.finalSections) {
			fmt::print("  {} 0x{:016X}\n", section.name, section.hash);
		}
	}
	return ok;
}

}

int main(int argc, char* argv[])
{
	setlocale(LC_ALL, "C");

	std::string configFile;
	std::vector<std::pair<std::string, std::string>> overrides;
	std::string scenario = "all";
	bool sections = false;
	bool verbose = false;
	bool ioStats = false;
	SimRealGame::Options realGame;
	bool trace = false;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		const bool hasValue = i + 1 < argc;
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
		} else if (arg == "--scenario" && hasValue) {
			scenario = argv[++i];
		} else if (arg == "--sections") {
			sections = true;
		} else if (arg == "--trace") {
			trace = true;
		} else if (arg == "--verbose") {
			verbose = true;
		} else if (arg == "--io-stats") {
			ioStats = true;
		} else if (!ParseRealGameOption(arg, argc, argv, i, realGame)) {
			Usage();
			return 2;
		}
	}
	if ((scenario != "all" && scenario != "party" && scenario != "combat") || (realGame.newGame == !realGame.load.empty() && realGame.Wanted()) ||
	    (realGame.newGame && realGame.party.empty())) {
		Usage();
		return 2;
	}
	realGame.sections = sections;
	if (ioStats) EnableFileSourceStats(true);

	// synchronous: no logging thread
	ToggleLogging(true, false, true);
	SetMainLogLevel(FATAL); // every message reaches the writer, which filters
	AddLogWriter(std::make_shared<StderrLogWriter>(verbose ? MESSAGE : ERROR));

	InterfaceConfig settings;
	if (!configFile.empty()) {
		settings = LoadFromCFG(configFile);
	}
	for (const auto& entry : overrides) {
		settings.Set(entry.first, entry.second);
	}
	// what makes a run headless and deterministic
	settings.Set("UseAsLibrary", "1");
	settings.Set("AudioDriver", "none");
	settings.Set("VideoDriver", "none");
	settings.Set("DeterministicMode", "1");
	settings.Set("DeterministicSeed", fmt::format("{:#x}", Determinism::DefaultSeed));
	// all mutable state in this process (CacheDir.h), unless asked otherwise
	if (!settings.Contains("CacheInMemory")) settings.Set("CacheInMemory", "1");
#ifndef STATIC_LINK
	// plugins loaded at run time: leave out the ones for presentation (and their libraries)
	settings.Set("SkipPlugin", "GUIScript.so,SDLVideo.so,SDLAudio.so,OpenALAudio.so,TTFImporter.so,PNGImporter.so,"
				   "OGGReader.so,VLCPlayer.so,BIKPlayer.so,MVEPlayer.so,ACMReader.so,WAVReader.so");
#endif

	std::unique_ptr<Interface> engine;
	bool ok = true;
	try {
		engine = std::make_unique<Interface>(LoadFromDictionary(std::move(settings)));
		if (realGame.Wanted()) {
			const int status = SimRealGame::Run(realGame);
			if (ioStats) PrintIOStats();
			core->SetGame(nullptr);
			VideoDriver.reset();
			engine.reset();
			core = nullptr;
			PluginMgr::Get()->RunCleanup();
			ToggleLogging(false);
			return status;
		}

		// what the tests' LiveGameTest fixture does before the determinism harness takes over: a
		// game loaded and a GameControl started, then unpaused
		auto gamStream = gamedata->GetResourceStream("gem-demo", IE_GAM_CLASS_ID);
		auto gamMgr = GetImporter<SaveGameMgr>(IE_GAM_CLASS_ID, gamStream);
		if (!gamMgr) {
			fmt::print(stderr, "cannot load the demo's gem-demo.gam\n");
			return 1;
		}
		core->SetGame(gamMgr->LoadGame(std::make_unique<Game>(), GAMVersion::GemRB));
		core->StartGameControl();
		core->SetPause(PauseState::Off, PF_QUIET | PF_FORCED);
		core->SetDeterministicMode(true, Determinism::DefaultSeed);

		if (scenario == "all" || scenario == "party") {
			const auto run = RunScenario("party", GoldenScenarios::PartyCommands(), nullptr, trace);
			ok &= Report("party", run, GoldenScenarios::PartyGolden(), sections);
		}
		if (scenario == "all" || scenario == "combat") {
			const auto run = RunScenario("combat", GoldenScenarios::CombatCommands(), GoldenScenarios::CombatSetup, trace);
			ok &= Report("combat", run, GoldenScenarios::CombatGolden(), sections);
		}
	} catch (const CoreInitializationException& cie) {
		fmt::print(stderr, "engine start failed: {}\n", cie.what());
		return 1;
	}

	if (ioStats) PrintIOStats();

#ifdef __wasm__
	// linear memory only grows, so its final size is the peak
	fmt::print("wasm linear memory: {:.1f} MiB\n", double(__builtin_wasm_memory_size(0)) * 65536 / (1024 * 1024));
#endif

	core->SetGame(nullptr);
	VideoDriver.reset();
	engine.reset();
	core = nullptr;
	PluginMgr::Get()->RunCleanup();
	ToggleLogging(false);

	fmt::print("{}\n", ok ? "all checkpoints match" : "MISMATCH");
	return ok ? 0 : 1;
}
