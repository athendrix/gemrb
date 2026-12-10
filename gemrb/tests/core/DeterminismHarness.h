// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The headless determinism harness (fork/ARCHITECTURE.md, stage S1): load the demo game afresh,
// apply a tick-stamped command stream, advance the simulation tick by tick and record the state
// hash at checkpoints. Two runs of the same scenario must give the same hashes.

#ifndef TESTS_DETERMINISMHARNESS_H
#define TESTS_DETERMINISMHARNESS_H

#include "LiveGameFixture.h"

#include "../../core/Game.h"
#include "../../core/GameData.h"
#include "../../core/GameScript/GameScript.h"
#include "../../core/Map.h"
#include "../../core/RNG.h"
#include "../../core/SaveGameMgr.h"
#include "../../core/Scriptable/Actor.h"
#include "../../core/StateHash.h"

#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace GemRB {
namespace DeterminismHarness {

	/** A command: at the start of tick `tick`, party member `pc` (party order) is given `action`. */
	struct Command {
		unsigned int tick;
		size_t pc;
		std::string action;
	};

	struct Scenario {
		std::vector<Command> commands;
		unsigned int ticks = 300;
		unsigned int checkpointEvery = 25;
		// hash after every tick too, to show hashing has no side effects
		bool hashEveryTick = false;
	};

	struct Checkpoint {
		unsigned int tick;
		uint64_t hash;
		std::vector<StateHashSection> sections;
	};

	/** Replaces the current game with a freshly loaded demo game and enters its starting area. */
	inline Game* LoadDemoGame()
	{
		// get rid of the previous run's game first, so nothing of it is reachable while loading
		core->SetGame(nullptr);

		auto gamStream = gamedata->GetResourceStream("gem-demo", IE_GAM_CLASS_ID);
		auto gamMgr = GetImporter<SaveGameMgr>(IE_GAM_CLASS_ID, gamStream);
		if (!gamMgr) return nullptr;
		core->SetGame(gamMgr->LoadGame(std::make_unique<Game>(), GAMVersion::GemRB));
		Game* game = core->GetGame();
		if (!game) return nullptr;

		// the demo starts without a party (chargen makes one), so recruit two protagonists
		// and place them like a new game does
		for (int i = 0; i < 2; ++i) {
			Actor* pc = gamedata->GetCreature(ResRef("protagon"));
			if (!pc) return nullptr;
			game->JoinParty(pc, JP_JOIN);
			game->InitActorPos(pc);
		}

		// the parts of QF_ENTERGAME that do not need the GUI scripts
		game->ConsolidateParty();
		const Actor* protagonist = game->GetPC(0, false);
		Map* area = protagonist ? game->GetMap(protagonist->AreaName, true) : nullptr;
		if (!area) return nullptr;
		// Map::InitActors() skips this with UseAsLibrary (as the tests run), so do it here
		for (int i = 0; i < area->GetActorCount(true); ++i) {
			area->AddActor(area->GetActor(i, true), true);
		}

		// Game::AdvanceTime() calls the GUI script "Clock" on every hour boundary, and there is
		// no GUI script engine in the tests: start just past a boundary so a run never reaches
		// the next one (an hour is 4500 ticks)
		const ieDword hour = core->Time.hour_size;
		game->GameTime = (game->GameTime / hour) * hour + 1;
		return game;
	}

	/**
	 * One simulation tick, the game part of GlobalTimer::Update() + Interface::GameLoop()
	 * without the wall clock, fades, GUI or drawing: area fog, effects and projectiles of the
	 * current area, game time, party banter and comments, then every script and actor.
	 */
	inline void Tick(Game* game)
	{
		// The harness plays a player who never pauses and dismisses at once whatever the
		// scripts pause for: the demo area's OnCreation runs IncrementChapter(), whose
		// TextScreen() pauses until the GUI closes the chapter screen. Pause still lives in
		// GameControl, not in the simulation (an S3 topic).
		core->SetPause(PauseState::Off, PF_QUIET | PF_FORCED);

		Map* map = game->GetCurrentArea();
		map->UpdateFog();
		map->UpdateEffects();
		map->UpdateProjectiles();
		game->AdvanceTime(1);
		if (!game->CheckPartyBanter()) {
			game->CheckAreaComment();
		}
		game->CheckBored();
		game->RealTime++;
		game->UpdateScripts();
	}

	inline std::vector<Checkpoint> Run(const Scenario& scenario)
	{
		std::vector<Checkpoint> checkpoints;
		Game* game = LoadDemoGame();
		if (!game) {
			ADD_FAILURE() << "could not load the demo game";
			return checkpoints;
		}

		auto record = [&](unsigned int tick) {
			Checkpoint cp { tick, 0, {} };
			cp.hash = ComputeStateHash(*game, &cp.sections);
			checkpoints.push_back(std::move(cp));
		};

		record(0);
		for (unsigned int tick = 1; tick <= scenario.ticks; ++tick) {
			for (const Command& cmd : scenario.commands) {
				if (cmd.tick != tick) continue;
				Actor* pc = game->GetPC(cmd.pc, false);
				if (!pc) {
					ADD_FAILURE() << "no party member " << cmd.pc << " for " << cmd.action;
					continue;
				}
				pc->CommandActor(GenerateAction(cmd.action));
			}

			Tick(game);

			if (scenario.hashEveryTick) {
				ComputeStateHash(*game);
			}
			if (tick % scenario.checkpointEvery == 0 || tick == scenario.ticks) {
				record(tick);
			}
		}
		return checkpoints;
	}

	/** Compares two runs; reports the first diverging checkpoint and which sections differ. */
	inline ::testing::AssertionResult SameRuns(const std::vector<Checkpoint>& a, const std::vector<Checkpoint>& b)
	{
		if (a.size() != b.size()) {
			return ::testing::AssertionFailure() << "runs have " << a.size() << " and " << b.size() << " checkpoints";
		}
		for (size_t i = 0; i < a.size(); ++i) {
			if (a[i].hash == b[i].hash) continue;
			auto failure = ::testing::AssertionFailure();
			failure << "first divergence at tick " << a[i].tick << ": " << std::hex << a[i].hash << " != " << b[i].hash << std::dec;
			const auto& sa = a[i].sections;
			const auto& sb = b[i].sections;
			for (size_t s = 0; s < std::max(sa.size(), sb.size()); ++s) {
				if (s >= sa.size() || s >= sb.size()) {
					failure << "\n  section counts differ: " << sa.size() << " vs " << sb.size();
					break;
				}
				if (sa[s].name != sb[s].name || sa[s].hash != sb[s].hash) {
					failure << "\n  " << sa[s].name << " vs " << sb[s].name;
				}
			}
			return failure;
		}
		return ::testing::AssertionSuccess();
	}

}
}

#endif
