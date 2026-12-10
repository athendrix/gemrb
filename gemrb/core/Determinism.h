// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef DETERMINISM_H
#define DETERMINISM_H

#include "exports.h"

#include <cstdint>

namespace GemRB {

/**
 * The process-wide deterministic-mode switch (fork/ARCHITECTURE.md, stage S1).
 *
 * In deterministic mode the simulation must give bit-identical results for the same starting
 * state and command stream:
 * - every new Game seeds its simulation RNG with GetSeed() instead of the clock;
 * - pathfinding runs synchronously on the main thread (0 workers, "immediate"), see
 *   Interface::SetDeterministicMode(), which is the way to turn this on at runtime;
 * - the A* search has no wall-clock timeout;
 * - Scriptable global IDs restart for every new Game, so script staggering (Ticks % 16 against
 *   the global ID) does not depend on how many objects were created before the game.
 *
 * The config options are DeterministicMode=1 and DeterministicSeed=<number>.
 */
class GEM_EXPORT Determinism {
public:
	// "GemRBSim" in ASCII
	static constexpr uint64_t DefaultSeed = 0x47656D5242536D6DULL;

	static bool IsEnabled() noexcept;
	static uint64_t GetSeed() noexcept;
	/** Only flips the flag; Interface::SetDeterministicMode() also reconfigures the subsystems. */
	static void SetEnabled(bool enabled, uint64_t seed = DefaultSeed) noexcept;
};

}

#endif
