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
 * Hashes the simulation state of game (fork/ARCHITECTURE.md, stage S1).
 *
 * Covered, in this order:
 * - game: GameTime, Ticks, the simulation RNG state, party gold, reputation, combat counter,
 *   formation, current area name, the party (scripting names in party order), the game's own
 *   scriptable state (see below), global variables and kaputz variables (sorted by name);
 * - every loaded map, in load order: its name, scriptable state, area variables (sorted by
 *   name), doors (name, flags, open state, trap state), containers (name, flags, trap state,
 *   inventory), and every actor in the map's own actor order.
 * - every actor: global ID, scripting name, area, position, destination, orientation, stance,
 *   all 256 base and modified stats, the effect queue in order (rules-relevant fields of every
 *   effect), the inventory (per slot: item, charges, flags, expiry; equipped slot and header),
 *   plus the scriptable state.
 * - scriptable state: Ticks, AdjustedTicks, ScriptTicks, IdleTicks, wait counter, internal
 *   flags, current action (id, parameters, action state), action queue length and ids, the
 *   remaining walk path (current step and node count) and local variables.
 *
 * Not covered yet: spellbooks, PC stats (PCStatsStruct), journal, worldmap, store contents,
 * projectiles and area effects in flight, script timers and trigger lists, the stored-object
 * references (LastAttacker & co.), fog of war, spawn points, map notes, ground piles' visual
 * state, the pathfinder caches and anything in presentation (animations, sounds, GUI).
 *
 * If sections is given, it receives one hash per game, map and actor part, in hashing order.
 */
GEM_EXPORT uint64_t ComputeStateHash(const Game& game, std::vector<StateHashSection>* sections = nullptr);

}

#endif
