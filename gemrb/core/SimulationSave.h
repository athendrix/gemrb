// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef SIMULATIONSAVE_H
#define SIMULATIONSAVE_H

#include "exports.h"

#include "System/VFS.h"

#include <cstddef>
#include <cstdint>

namespace GemRB {

class Game;

/**
 * The simulation state that the IE save formats cannot hold (fork/ARCHITECTURE.md, stage S1),
 * kept in a small sidecar file next to the GAM in every save folder. The original engines (and
 * GemRB's own save listing) ignore files they do not know, so the save stays readable by them.
 *
 * File format (all integers little-endian):
 *
 *   offset size
 *        0    4  magic "GSIM"
 *        4    4  format version (1)
 *        8    4  flags: bit 0 = written in deterministic mode
 *       12    8  deterministic seed in use when saving (Determinism::GetSeed())
 *       20   32  simulation RNG state: the four xoshiro256** words
 *       52    4  Game::GameTime in ticks (the GAM rounds it down to whole seconds)
 *       56    4  Game::RealTime (also in the GAM; a consistency check)
 *       60   16  the Game scriptable's Ticks, AdjustedTicks, ScriptTicks and IdleTicks
 *
 * Version 2 (stage S2) appends tagged chunks up to the end of the file: a 4-byte tag, a
 * 32-bit payload size and the payload. Readers skip chunks they do not know, and a chunk
 * read short leaves its state alone. Version 2 writes:
 *
 *   GAME  flags (bit 0 paused, 1 cutscene, 2 resting until healed), then the GlobalTimer's
 *         fade and shake state: last fade duration, fade-to counter and maximum, fade-out
 *         fallback, fade-from counter and maximum (8 bytes each), fade-to and fade-from
 *         factors, shake counter, shake vector x and y (4 bytes each)
 *   OPTS  Game::ruleOptions: difficulty level, heal party on rest, detail level, bored
 *         timeout, then flags (bit 0 nightmare, 1 story mode, 2 no extra difficulty
 *         damage, 3 sneak attack, 4 crit-hit shake, 5 gore, 6 weather)
 *   CLKS  per actor of every loaded area: count, then global ID, scripting name (32-bit
 *         length and bytes) and stance clock (Movable::GetStanceTicks())
 *   SCRP  the scripting clocks of the game and of every loaded area with its doors,
 *         containers, info points and actors: count, then per object global ID, scripting
 *         name, Ticks, AdjustedTicks, ScriptTicks, IdleTicks, wait counter (8 bytes) and the
 *         script timers (count, then ID and expiry); restored on Commit() by global ID where
 *         the name matches. Action queues, current actions, pending triggers and stances
 *         are not kept, so a loaded game still continues differently after a few ticks.
 *   CMDQ  (S3) the player commands queued but not yet applied: the seats' next sequence
 *         numbers (count, then seat and number), then the byte length and the command list
 *         (SerializeCommands). Saved rather than dropped: a lockstep save must hold the
 *         commands all peers already agreed on, or a reload would diverge from the peers'
 *         games. Restored by Apply(); commands for ticks before the save's are dropped.
 *   HAND  (S3) the items the seats hold between picking up and dropping (Game::GetHeldItem):
 *         count, then seat, item resref (as a name), expiry, the three usages and the flags.
 *         The GUI drops a held item into the inventory when the inventory closes, so this
 *         is normally empty; outside deterministic mode it is not applied (the item is lost).
 *
 *   CLSL  (only when some character has them) 5e per-class levels (Actor::classLevels5e) of the party
 *         and the global NPCs: count, then per actor its list (0 party, 1 NPCs), index, scripting
 *         name, IE_CLASS, IE_LEVEL, IE_XP, and the class count with (class ID, level) pairs. Game
 *         rules state the CRE cannot hold, so it is applied in every mode, also from a stale file:
 *         to the actor at that place, or else the one of its list, whose name, class, level (the
 *         sum of the class levels) and XP still match; a character another engine changed keeps
 *         its CRE class and level.
 *
 *   SEAT  (only while a party member is another seat's than the host's) the seat assignments
 *         (Game::SeatOf, CommandVerb::AssignSeat): count, then per party member its party slot,
 *         seat and scripting name. Applied in every mode with NOTE and CLSL; a slot whose
 *         member is no longer that one goes back to the host.
 *
 *   PERM  (only while a seat's permissions differ from the defaults) what the seats may do
 *         (Game::SeatPermissions, CommandVerb::SetPermissions): count, then per seat its number
 *         and SeatPermission bits. Applied in every mode with SEAT; a seat out of range, the host's
 *         or unknown bits refuse the chunk.
 *
 *   C5EG  (only in games with 5erules.2da, or with open reaction questions) the 5e host options
 *         (Game::options5e): count, then name and value per option (FifthEditionRules::HostOptions
 *         names); then the next prompt ID and the open reaction prompts (Game::reactionPrompts5e):
 *         count, then ID, actor, reaction, source and tick. Applied in every mode.
 *   TBST  (only while a 5e turn-based fight is on, core/TurnBased5e.h) format 1, suspended, round, round base,
 *         current index, turn serial, turn start, turn ticks, idle ticks, movement used and budget,
 *         flags, world ticks of the round, action clock; then the order: count (1-1024), per
 *         combatant its list (0 a party slot, 1 an area actor), index (the party slot, or its rank
 *         among the area's non-party actors of its scripting name), area, scripting name,
 *         initiative, DEX and the global ID it had. Read in every mode and resolved by Commit()
 *         by place and name (a combatant not found leaves the order); unreadable: real time.
 *   C5EA  (only when some actor has any) the 5e combat state (Actor::combat5e): count, then per
 *         actor its list (0 party, 1 NPCs, 2 an area actor), index (global ID for list 2), scripting
 *         name, the rounds of the bonus action, reaction, slotted spell, Disengage and attack, the
 *         concentration spell, the upcast spell and levels, and the reaction settings (count, then
 *         key and setting). Lists 0 and 1 are applied in every mode by place and name, list 2 on
 *         Commit() by global ID and name.
 *
 * Not kept: visual effects (no IE format stores them; effect-owned overlays are recreated by
 * their effects with fresh timing) and projectiles in flight (not saved at all), so neither
 * are their clocks. What the GAM stores (weather bits, game time in seconds, ...) is not
 * duplicated beyond the version 1 consistency fields.
 *
 * Later versions may only append (new chunks, or new fields at the end of a chunk); a reader
 * takes the version 1 prefix of any newer file and the chunks it knows.
 *
 * Saving always writes the file. Loading applies it (except CLSL, NOTE, SEAT, PERM) only in deterministic mode, so normal play
 * keeps its time-seeded RNG and a reload still rerolls. A missing, unreadable or stale file
 * (its game time or real time does not match the GAM, e.g. because another engine rewrote the
 * save) leaves the freshly seeded RNG in place.
 *
 * Loading happens in two steps. Interface::LoadGame() calls Apply() right after reading the GAM;
 * entering the game then loads the party's area, and building its actors draws from the
 * simulation RNG (every Actor rolls its saving throws when constructed). Those draws already
 * happened, before the save, when the area was first loaded, so once the game has been entered
 * Commit() puts the saved RNG state back.
 */
namespace SimulationSave {

	constexpr const char* FileName = "gemrbsim.dat";
	constexpr uint32_t FormatVersion = 2;

	enum class LoadResult {
		Applied,
		Disabled, // not in deterministic mode, nothing applied
		Missing,
		Invalid, // unreadable, wrong magic, truncated
		Stale // does not belong to this GAM
	};

	/** Writes the sidecar for game into the save folder. */
	GEM_EXPORT bool Write(const path_t& folder, const Game& game);

	/**
	 * Applies the sidecar in folder to the freshly loaded game (deterministic mode only): RNG,
	 * exact game time and ticks, pause, cutscene and rest state, fades and shakes, rule options;
	 * remembers the RNG state and the per-actor state for Commit(). An empty folder means a new game (nothing to apply).
	 */
	GEM_EXPORT LoadResult Apply(const path_t& folder, Game& game);

	/**
	 * Applies the game rules state of the sidecar in folder (5e per-class levels, chunk CLSL) to the
	 * freshly loaded game, in every mode; Apply() calls it. Returns the number of actors updated.
	 */
	GEM_EXPORT size_t ApplyRulesState(const path_t& folder, Game& game);

	/**
	 * Called once the loaded game has been entered (its area loaded): restores the saved RNG
	 * state again, dropping the draws made while recreating the area, restores the actors'
	 * saved stance and scripting clocks (by global ID, where the scripting name still
	 * matches) and applies the saved rule options to the rules' caches. Does nothing unless
	 * Apply() succeeded for this very game; returns whether it restored anything.
	 */
	GEM_EXPORT bool Commit(Game& game);
	/** Drops what Apply() left for game, which goes away (a later game could reuse its address). */
	GEM_EXPORT void Discard(const Game* game);
}

}

#endif
