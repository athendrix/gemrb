// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The simulation driver shared by the headless runner (gemrb-sim, fork/ARCHITECTURE.md S5) and the
// determinism tests (tests/core/DeterminismHarness.h): load the demo game afresh, queue
// tick-stamped commands, advance the simulation one tick at a time. No test framework, no GUI.

#ifndef SIM_SIMHARNESS_H
#define SIM_SIMHARNESS_H

#include "CacheDir.h"
#include "Command.h"
#include "Game.h"
#include "GameData.h"
#include "GlobalTimer.h"
#include "Interface.h"
#include "Map.h"
#include "PluginMgr.h"
#include "SaveGame.h"
#include "SaveGameIterator.h"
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
		// (its open store too, as Interface::TryLoadGame() closes it)
		core->CloseCurrentStore();
		core->SetGame(nullptr);
		// and of the areas a loaded save left behind, as Interface::LoadGame() does (even with
		// KeepCache: the harness needs the pristine demo). The cache comes before the game data,
		// so an area a save left there (extracted on loading, stored on saving) would replace
		// the demo's own, and the run would start from that save's fog and actors.
		core->GetCache().Clear(true);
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

		// entered as every game is (Interface::EnterGame(), what QF_ENTERGAME runs)
		if (!core->EnterGame()) return nullptr;

		// a new game starts paused until the loading screen closes; the player starts playing
		game->SetPaused(false);
		return game;
	}

	/**
	 * Loads the savegame in folder (an original game's or GemRB's save slot) and enters it, as
	 * the GUI's load screen does, without the GUI: Interface::TryLoadGame() and EnterGame().
	 * The game stays paused, as the GUI leaves it until the loading screen closes. Returns
	 * nullptr (after telling `error` why) if the save cannot be loaded or has no party.
	 */
	inline Game* LoadSaveFolder(const path_t& folder, const std::function<void(const std::string&)>& error)
	{
		core->SetGame(nullptr);
		Holder<SaveGame> save = SaveGameIterator::OpenFolder(folder);
		if (!save) {
			error("no savegame folder " + folder);
			return nullptr;
		}
		if (!core->TryLoadGame(save, GAMVersion::GemRB)) {
			error("cannot load the savegame in " + folder + " (is GameType right, is it this game's save?)");
			return nullptr;
		}
		if (!core->EnterGame()) {
			error("the savegame in " + folder + " has no party or its area cannot be loaded");
			return nullptr;
		}
		return core->GetGame();
	}

	/**
	 * Starts a new game from the game's starting state (the default GAM and world map) with a
	 * party of pre-made characters, as the GUI does after character generation (GemRB.LoadGame
	 * (None), GemRB.CreatePlayer, GemRB.EnterGame), without chargen: each member is a .CRE or
	 * .CHR file path, or the name of a creature resource. Members join in order (slot 1 is the
	 * protagonist) at the start positions (start.2da, startpos.2da, startare.2da; the
	 * PlayMode variable picks the row). The game stays paused like the GUI's. Returns nullptr
	 * (after telling `error` why) on failure.
	 */
	inline Game* NewGame(const std::vector<std::string>& party, const std::function<void(const std::string&)>& error)
	{
		core->SetGame(nullptr);
		if (party.empty()) {
			error("a new game needs a party");
			return nullptr;
		}
		if (!core->TryLoadGame(nullptr, GAMVersion::GemRB)) {
			error("cannot load the game's starting state (its default .gam and world map)");
			return nullptr;
		}
		const size_t maxSize = size_t(core->GetDictionary().Get("MaxPartySize", 6));
		if (party.size() > maxSize) {
			error("the party is larger than MaxPartySize");
			return nullptr;
		}
		Game* game = core->GetGame();
		for (size_t i = 0; i < party.size(); ++i) {
			const std::string& member = party[i];
			const unsigned int slot = unsigned(i + 1);
			int ret;
			if (FileExists(member)) {
				ret = gamedata->LoadCreatureFile(member, slot);
			} else {
				// a resource name, with or without the extension
				std::string name = member;
				bool character = false;
				const auto dot = name.rfind('.');
				if (dot != std::string::npos) {
					std::string ext = name.substr(dot + 1);
					StringToLower(ext);
					character = ext == "chr";
					name.resize(dot);
				}
				if (name.empty() || name.size() > 8) {
					error("not a file or a creature resource name: " + member);
					return nullptr;
				}
				ret = gamedata->LoadCreature(ResRef(name), slot, character);
			}
			if (ret < 0) {
				error("cannot load party member " + member);
				return nullptr;
			}
		}
		if (!core->EnterGame()) {
			error("cannot enter the new game (its starting area cannot be loaded)");
			return nullptr;
		}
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
		// what Interface::GameLoop() does before every tick: the current area follows the party
		core->FollowParty();
		game->SimulationTick();
	}

}
}

#endif
