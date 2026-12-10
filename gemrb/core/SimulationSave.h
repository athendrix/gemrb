// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef SIMULATIONSAVE_H
#define SIMULATIONSAVE_H

#include "exports.h"

#include "System/VFS.h"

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
 * Later versions may only append; a reader takes the version 1 prefix of any newer file.
 *
 * Saving always writes the file. Loading applies it only in deterministic mode, so normal play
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
	constexpr uint32_t FormatVersion = 1;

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
	 * Applies the sidecar in folder to the freshly loaded game (deterministic mode only) and
	 * remembers the RNG state for Commit(). An empty folder means a new game (nothing to apply).
	 */
	GEM_EXPORT LoadResult Apply(const path_t& folder, Game& game);

	/**
	 * Called once the loaded game has been entered (its area loaded): restores the saved RNG
	 * state again, dropping the draws made while recreating the area. Does nothing unless
	 * Apply() succeeded for this very game; returns whether it restored anything.
	 */
	GEM_EXPORT bool Commit(Game& game);

}

}

#endif
