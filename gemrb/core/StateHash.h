// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef STATEHASH_H
#define STATEHASH_H

#include "exports.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace GemRB {

class Game;

/**
 * 64-bit FNV-1a over a canonical byte stream: integers are fed little-endian at a fixed width
 * and strings length-prefixed, so the value is the same on every platform and compiler.
 */
class GEM_EXPORT StateHasher {
public:
	static constexpr uint64_t OffsetBasis = 0xCBF29CE484222325ULL;
	static constexpr uint64_t Prime = 0x100000001B3ULL;

	void AddBytes(const void* data, size_t length) noexcept;
	void Add8(uint8_t value) noexcept { AddBytes(&value, 1); }
	void Add16(uint16_t value) noexcept;
	void Add32(uint32_t value) noexcept;
	void Add64(uint64_t value) noexcept;
	void AddSigned(int64_t value) noexcept { Add64(static_cast<uint64_t>(value)); }
	/** Length-prefixed; lowercase folds ASCII letters, for the engine's case-insensitive names. */
	void AddString(const char* str, size_t length, bool lowercase = false) noexcept;

	uint64_t Value() const noexcept { return hash; }

private:
	uint64_t hash = OffsetBasis;
};

/** A named part of the state hash, to find which part of the state diverged. */
struct StateHashSection {
	std::string name;
	uint64_t hash;
};

/**
 * Hashes the simulation state of game (fork/ARCHITECTURE.md, stages S1 and S2).
 *
 * The hash is built from named parts; every part is hashed on its own and its value fed to its
 * parent, so a divergence can be traced to a part. Covered, in this order:
 * - game/core: GameTime, RealTime, party gold, reputation, combat counter, state-override and
 *   banter-block flags and timers, formation, weather bits, current area name, the party (scripting names in
 *   party order);
 * - game/rng: the simulation RNG state;
 * - game/vars: global variables, then kaputz variables (each sorted by name);
 * - game/options: the rule options (Game::ruleOptions: difficulty, Nightmare and Story Mode,
 *   rest until healed, extra difficulty damage, sneak attack, crit-hit shake, gore, detail
 *   level, bored timeout, weather);
 * - game/runtime: the game's own scriptable runtime (see below), then pause, cutscene and
 *   resting-until-healed state and the GlobalTimer's fade and shake counters (which hold
 *   the scripts; kept by the Interface, not the Game);
 * - game/journal: the journal entries in order (text, time, chapter, section, group);
 * - game/worldmap: for every world map its area entries (name and status: visible, reachable,
 *   visited, ...) and link count; read from the Interface (core), not the Game;
 * - game/stores: every store in memory, sorted by name: markups, flags, rooms, the stock
 *   (item, amount in stock, infinite supply, charges, flags) and purchased categories. Stores
 *   are written to the cache and dropped from memory on every save (and when the next game
 *   loads), and the cached copies are not hashed;
 * - game/turnbased: only while a 5e turn-based fight is on (Game::turnBased5e, core/TurnBased5e.h):
 *   suspension, round, round base, current index, turn serial, start, ticks, idle ticks, movement
 *   used and budget, flags, world ticks of the round, the action clock, then the order (global ID,
 *   initiative, DEX);
 * - game/seats: only while a party member is assigned to another seat than the host's
 *   (Game::SeatOf): the assignments by global ID;
 * - game/permissions: only while a seat's permissions differ from the defaults (Game::SeatPermissions,
 *   CommandVerb::SetPermissions): the seats and their SeatPermission bits;
 * - every loaded map, in load order, "map NAME" with the parts
 *   - core: name, area flags; doors (name, flags, open state, trap state, key), containers
 *     (name, flags, trap state, inventory), info points: trigger regions, traps and travel
 *     regions (name, type, flags, trap state, destination, entrance);
 *   - vars: area variables (sorted by name);
 *   - runtime: the scriptable runtime of the map and of its doors, containers and info points;
 *   - fog: the explored bitmap (fog of war);
 *   - projectiles: projectiles in flight, in the map's order: name, type, caster and target
 *     global IDs, position, destination and the travel clock (ticks, step start);
 *   - vfx: the area's visual effects (VEF/VVC cells) in drawing order: name, position, the
 *     schedule of composite effects and per cell its simulation state (see below);
 *   - then every actor in the map's own actor order ("map NAME/actor I SCRIPTNAME"), with the
 *     parts core (scripting name, area, position, orientation, party flag, dialog, all 256
 *     base and modified stats, the 5e per-class levels when the actor has any, the effect queue in order with every rules-relevant effect
 *     field, the inventory per slot plus equipped slot and header), spellbook (per book type
 *     and page: slot counts with and without bonus, known spells, memorised spells with
 *     their depletion flags), pcstats (PCStatsStruct: kills, favourites, quick spells,
 *     weapons, items and slots, iwd2 settings, interactions, happiness; not the portrait
 *     state icons or the sound set), vars (local variables) and runtime (destination,
 *     stance and stance clock, movement state, sub-pixel step fraction, walk path progress, the pre-rolled saving
 *     throws, the visual effects in drawing order and the scriptable runtime).
 * - visual effect (ScriptedAnimation): name, sequence flags, orientation, phase, start
 *   delay (frames and ticks waited), ticks the phase has played, explicit duration, active
 *   and effect-owned flags, fade alpha and step, then its twin, if any;
 * - scriptable runtime, the state no IE save format stores: global ID, Ticks, AdjustedTicks,
 *   ScriptTicks, IdleTicks, aura cooldown, trigger countdown, unselectable timer, wait
 *   counter, internal flags, current action (id, parameters, state, target, ticks,
 *   interruptibility), action queue length and ids, spell being cast, script timers (ID and
 *   expiry, in ID order), pending triggers (in order) and the stored object references
 *   (LastAttacker, LastTarget & co., as global IDs).
 *
 * Not covered yet: global NPCs outside the loaded maps, spawn points, map notes, the
 * visible (not explored) fog bitmap, which is recomputed from the actors, the viewport and
 * weather particles (presentation), projectile internals beyond the travel clock (path,
 * children, phase), the planar and saved party locations, the Game's familiar and bestiary records, the pathfinder caches and
 * anything in presentation (animations, sounds, GUI).
 *
 * If sections is given, it receives every part's name and hash, children before their parent,
 * in hashing order.
 */
GEM_EXPORT uint64_t ComputeStateHash(const Game& game, std::vector<StateHashSection>* sections = nullptr);

}

#endif
