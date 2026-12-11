// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The simulation driver shared by the headless runner (gemrb-sim, fork/ARCHITECTURE.md S5) and the
// determinism tests (tests/core/DeterminismHarness.h): load the demo game afresh, queue
// tick-stamped commands, advance the simulation one tick at a time. No test framework, no GUI.

#ifndef SIM_SIMHARNESS_H
#define SIM_SIMHARNESS_H

#include "Command.h"
#include "Game.h"
#include "GameData.h"
#include "GlobalTimer.h"
#include "Interface.h"
#include "Map.h"
#include "PluginMgr.h"
#include "SaveGameMgr.h"
#include "VEFObject.h"

#include "GameScript/GameScript.h"
#include "Scriptable/Actor.h"
#include "System/VFS.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace GemRB {
namespace SimHarness {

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
	 * Queues the scripted commands due at `tick` as player input. Returns false (after telling
	 * `error` why) when one names a party member or target that does not exist; the others are
	 * still queued.
	 */
	inline bool QueueScripted(Game* game, const std::vector<Command>& commands, unsigned int tick, const std::function<void(const std::string&)>& error)
	{
		bool ok = true;
		for (const Command& cmd : commands) {
			if (cmd.tick != tick) continue;
			Actor* pc = game->GetPC(cmd.pc, false);
			if (!pc) {
				error("no party member " + std::to_string(cmd.pc) + " for " + cmd.action);
				ok = false;
				continue;
			}
			const Actor* target = nullptr;
			if (!cmd.target.empty()) {
				target = pc->GetCurrentArea()->GetActor(ieVariable(cmd.target), 0);
				if (!target) {
					error("no target " + cmd.target + " for " + cmd.action);
					ok = false;
					continue;
				}
			}
			InsertNow(game, GemRB::Command::Action(pc->GetGlobalID(), cmd.action, 0, target ? target->GetGlobalID() : 0));
		}
		return ok;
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

}
}

#endif
