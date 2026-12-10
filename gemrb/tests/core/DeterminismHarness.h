// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The headless determinism harness (fork/ARCHITECTURE.md, stage S1): load the demo game afresh,
// apply a tick-stamped command stream, advance the simulation tick by tick and record the state
// hash at checkpoints. Two runs of the same scenario must give the same hashes.

#ifndef TESTS_DETERMINISMHARNESS_H
#define TESTS_DETERMINISMHARNESS_H

#include "LiveGameFixture.h"

#include "../../core/Command.h"
#include "../../core/Game.h"
#include "../../core/GameData.h"
#include "../../core/GameScript/GameScript.h"
#include "../../core/GlobalTimer.h"
#include "../../core/Map.h"
#include "../../core/RNG.h"
#include "../../core/SaveGameMgr.h"
#include "../../core/Scriptable/Actor.h"
#include "../../core/StateHash.h"
#include "../../core/System/VFS.h"
#include "../../core/VEFObject.h"

#include <chrono>
#include <functional>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <vector>

namespace GemRB {
namespace DeterminismHarness {

	/**
	 * A scripted command: at the start of tick `tick` (counted from the run's start), party
	 * member `pc` (party order) is given `action`. With a target (a scripting name in the party
	 * member's area), the action is aimed at that actor directly, as the GUI does for clicks
	 * (e.g. "NIDSpecial3()" is the attack click). The harness turns it into a GemRB::Command
	 * (an Action verb) queued for that tick: the game applies it like player input.
	 */
	struct Command {
		unsigned int tick;
		size_t pc;
		std::string action;
		std::string target;

		Command(unsigned int tick, size_t pc, std::string action, std::string target = {})
			: tick(tick), pc(pc), action(std::move(action)), target(std::move(target)) {}
	};

	struct Scenario {
		std::vector<Command> commands;
		unsigned int ticks = 300;
		unsigned int checkpointEvery = 25;
		// hash after every tick too, to show hashing has no side effects
		bool hashEveryTick = false;
		// presentation updates ("frames") between two ticks: none at all is a headless server
		unsigned int framesPerTick = 0;
		// real time spent before each frame, so frames see wall-clock time pass
		unsigned int msPerFrame = 0;
		// runs on the freshly loaded game, before the first tick
		std::function<void(Game*)> setup;
		// player input between two ticks (after the frames of the previous one): submits
		// commands like the GUI does; tick is the one that just ran (0 before the first)
		std::function<void(Game*, unsigned int tick)> input;
		// already stamped commands inserted after loading (a replay of a recorded run)
		std::vector<GemRB::Command> replay;
		// receives every command as the game applies it (record)
		std::vector<GemRB::Command>* record = nullptr;
		// S3: the state must not change between ticks (frames and input only submit commands):
		// the hash after a tick must equal the hash right before the next one
		bool verifyBetweenTicks = false;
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
		// and of the areas a loaded save left behind, as Interface::LoadGame() does (even with
		// KeepCache: the harness needs the pristine demo). The cache comes before the game data,
		// so an area a save left there (extracted on loading, stored on saving) would replace
		// the demo's own, and the run would start from that save's fog and actors.
		DelTree(core->config.CachePath, true);
		core->saveGameAREExtractor = SaveGameAREExtractor(nullptr);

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

		// a new game starts paused until the loading screen closes; the player starts playing
		game->SetPaused(false);
		return game;
	}

	/**
	 * What the presentation does between ticks, without a renderer: the viewport pan and screen
	 * shake, and the per-frame updates Map::DrawMap() makes for the shown area (actor animations
	 * and their visual effects, the area's visual effects). None of it may change the simulation.
	 */
	inline void PresentFrame(Game* game)
	{
		core->timer.UpdatePresentation();
		Map* area = game->GetCurrentArea();
		if (!area) return;
		for (Actor* actor : area->GetAllActors()) {
			actor->UpdateDrawingState();
		}
		for (const auto& cell : area->GetVVCCells()) {
			cell->UpdateDrawingState();
		}
	}

	/** Queues cmd for the coming tick, as stamped elsewhere (a scripted or replayed command). */
	inline void InsertNow(Game* game, GemRB::Command cmd)
	{
		cmd.tick = game->RealTime;
		cmd.sequence = game->GetCommandQueue().NextSequence(cmd.seat);
		game->GetCommandQueue().Insert(std::move(cmd));
	}

	/**
	 * One simulation tick. The harness plays a player who never pauses and at once dismisses
	 * whatever pauses the game for the GUI (script pauses for text screens and the like): an
	 * unpause command for this tick.
	 */
	inline void Tick(Game* game)
	{
		if (game->IsPaused()) {
			GemRB::Command unpause(CommandVerb::Pause);
			unpause.ints[1] = PF_QUIET | PF_FORCED;
			unpause.seat = 255; // the harness' own seat: after the players' commands
			InsertNow(game, std::move(unpause));
		}
		game->SimulationTick();
	}

	/** Runs scenario on a fresh demo game; afterTick, if given, sees every tick's end. */
	inline std::vector<Checkpoint> Run(const Scenario& scenario, const std::function<void(unsigned int)>& afterTickFn = nullptr)
	{
		std::vector<Checkpoint> checkpoints;
		Game* game = LoadDemoGame();
		if (!game) {
			ADD_FAILURE() << "could not load the demo game";
			return checkpoints;
		}

		if (scenario.setup) {
			scenario.setup(game);
		}

		auto record = [&](unsigned int tick) {
			Checkpoint cp { tick, 0, {} };
			cp.hash = ComputeStateHash(*game, &cp.sections);
			checkpoints.push_back(std::move(cp));
		};

		CommandQueue& queue = game->GetCommandQueue();
		for (const GemRB::Command& cmd : scenario.replay) {
			queue.Insert(cmd);
		}
		if (scenario.record) {
			queue.recorder = [&scenario](const GemRB::Command& cmd) {
				scenario.record->push_back(cmd);
			};
		}

		record(0);
		uint64_t afterTick = 0;
		auto verify = [&](unsigned int tick) {
			if (!scenario.verifyBetweenTicks || tick == 1) return;
			uint64_t before = ComputeStateHash(*game);
			if (before != afterTick) {
				ADD_FAILURE() << "the state changed between ticks " << tick - 1 << " and " << tick;
			}
		};
		if (scenario.input) {
			scenario.input(game, 0);
		}
		for (unsigned int tick = 1; tick <= scenario.ticks; ++tick) {
			verify(tick);
			for (const Command& cmd : scenario.commands) {
				if (cmd.tick != tick) continue;
				Actor* pc = game->GetPC(cmd.pc, false);
				if (!pc) {
					ADD_FAILURE() << "no party member " << cmd.pc << " for " << cmd.action;
					continue;
				}
				const Actor* target = nullptr;
				if (!cmd.target.empty()) {
					target = pc->GetCurrentArea()->GetActor(ieVariable(cmd.target), 0);
					if (!target) {
						ADD_FAILURE() << "no target " << cmd.target << " for " << cmd.action;
						continue;
					}
				}
				InsertNow(game, GemRB::Command::Action(pc->GetGlobalID(), cmd.action, 0, target ? target->GetGlobalID() : 0));
			}

			Tick(game);
			if (scenario.verifyBetweenTicks) {
				afterTick = ComputeStateHash(*game);
			}

			for (unsigned int frame = 0; frame < scenario.framesPerTick; ++frame) {
				if (scenario.msPerFrame) {
					std::this_thread::sleep_for(std::chrono::milliseconds(scenario.msPerFrame));
				}
				PresentFrame(game);
			}

			if (afterTickFn) {
				afterTickFn(tick);
			}
			if (scenario.hashEveryTick) {
				ComputeStateHash(*game);
			}
			// the state the tick left, before the player's input: a GUI-synchronous command
			// applied at once by the input belongs to the coming tick (CommandQueue::ApplyNow)
			if (tick % scenario.checkpointEvery == 0 || tick == scenario.ticks) {
				record(tick);
			}
			if (scenario.input) {
				scenario.input(game, tick);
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
