// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// gemrb-sim's real-game mode (fork/ARCHITECTURE.md, S5): start a real game headless, from a
// savegame folder or from the game's starting state with a party of pre-made characters, then run
// it tick by tick and print the state hash at intervals. The game is started by the same C++ the
// GUI runs (Interface::TryLoadGame(), Interface::EnterGame()), without Python.

#ifndef SIM_SIMREALGAME_H
#define SIM_SIMREALGAME_H

#include "CacheDir.h"
#include "Interface.h"
#include "SaveGameIterator.h"
#include "SimHarness.h"
#include "StateHash.h"

#include <chrono>
#include <cstdio>
#include <fmt/format.h>
#include <string>
#include <vector>

namespace GemRB {
namespace SimRealGame {

	struct Options {
		path_t load; // --load: a savegame folder
		bool newGame = false; // --new-game
		std::vector<std::string> party; // --party: .CRE/.CHR files or creature resrefs
		std::vector<std::string> masterScript; // --master-script: global script, world map(s)
		std::string campaign; // --campaign: a campaign of campaign.2da (EET's BG1)
		unsigned int ticks = 0; // --ticks
		unsigned int hashEvery = 25; // --hash-every
		std::string saveName; // --save: save at the end into SavePath
		bool sections = false;

		bool Wanted() const { return !load.empty() || newGame; }
	};

	/** Splits a comma-separated list. */
	inline std::vector<std::string> SplitList(const std::string& list)
	{
		std::vector<std::string> items;
		size_t start = 0;
		while (start <= list.size()) {
			size_t comma = list.find(',', start);
			if (comma == std::string::npos) comma = list.size();
			if (comma > start) items.push_back(list.substr(start, comma - start));
			start = comma + 1;
		}
		return items;
	}

	inline void PrintHash(const Game& game, unsigned int tick, bool sections)
	{
		std::vector<StateHashSection> list;
		const uint64_t hash = ComputeStateHash(game, sections ? &list : nullptr);
		fmt::print("tick {:6} 0x{:016X}\n", tick, hash);
		for (const auto& section : list) {
			fmt::print("  {} 0x{:016X}\n", section.name, section.hash);
		}
	}

	/** Runs the real game the options describe; returns the exit status. */
	inline int Run(const Options& options)
	{
		bool ok = true;
		const auto error = [&ok](const std::string& what) {
			fmt::print(stderr, "{}\n", what);
			ok = false;
		};

		if (!options.masterScript.empty()) {
			// what the GUI's start screen picks (bg2's Start.py: ToB is BALDUR25, WORLDM25)
			if (options.masterScript.size() > 3) {
				error("--master-script takes a script and one or two world maps");
				return 2;
			}
			core->GlobalScript = ResRef(options.masterScript[0]);
			core->WorldMapName[0] = options.masterScript.size() > 1 ? ResRef(options.masterScript[1]) : core->WorldMapName[0];
			core->WorldMapName[1] = options.masterScript.size() > 2 ? ResRef(options.masterScript[2]) : ResRef();
		}

		if (!options.campaign.empty()) {
			// a campaign of campaign.2da: its tables, world script and world map (fork/BG1-EET.md)
			if (!options.newGame || options.campaign.size() > 8 || !core->SelectCampaign(ResRef(options.campaign), true)) {
				error(fmt::format("--campaign {}: a new game's campaign the game has (campaign.2da)", options.campaign));
				return 2;
			}
		}
		Game* game = options.newGame ? SimHarness::NewGame(options.party, error) : SimHarness::LoadSaveFolder(options.load, error);
		if (!game) return 1;

		// the simulation still reaches the dialogue through a GameControl (a view, which draws
		// nothing with the null video driver): one is started once the game is entered
		core->StartGameControl();

		const Map* area = game->GetCurrentArea();
		fmt::print("entered {} with {} party members; game time {}; cache {}\n", area ? area->GetScriptRef().c_str() : "-",
			   game->GetPartySize(false), game->GameTime, core->GetCache().InMemory() ? "in memory" : "on disk");

		using Clock = std::chrono::steady_clock;
		Clock::duration ticking {};
		PrintHash(*game, 0, false);
		for (unsigned int tick = 1; tick <= options.ticks; ++tick) {
			const auto start = Clock::now();
			SimHarness::Tick(game);
			ticking += Clock::now() - start;
			if ((options.hashEvery && tick % options.hashEvery == 0) || tick == options.ticks) {
				PrintHash(*game, tick, options.sections && tick == options.ticks);
			}
		}
		if (options.ticks) {
			fmt::print("{} ticks; {:.1f} us per tick; current area {}\n", options.ticks,
				   std::chrono::duration<double>(ticking).count() * 1e6 / options.ticks, game->CurrentArea.c_str());
		}
		if (core->GetCache().InMemory()) {
			fmt::print("memory cache: {:.1f} MiB\n", double(core->GetCache().MemoryUsed()) / (1024 * 1024));
		}

		if (!options.saveName.empty()) {
			const auto& sgi = core->GetSaveGameIterator();
			// forced: a headless run has no load screen to wait for and no GUI rules to obey
			if (!sgi || sgi->CreateSaveGame(Holder<SaveGame>(), StringView(options.saveName), nullptr, true) != GEM_OK) {
				error("saving failed");
			} else {
				fmt::print("saved as {} under {}\n", options.saveName, core->config.SavePath);
			}
		}
		return ok ? 0 : 1;
	}

}
}

#endif
