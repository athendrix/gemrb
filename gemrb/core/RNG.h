// SPDX-FileCopyrightText: 2020 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef RNG_H
#define RNG_H

#include "exports.h"

#include "Region.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace GemRB {

// silence bogus warning
#ifdef _MSC_VER
	#pragma warning(disable : 4146)
#endif

/**
 * A small, portable pseudo random number generator (xoshiro256**, seeded through splitmix64).
 *
 * Unlike the std::*_distribution classes, whose output is implementation defined (libstdc++ and
 * MSVC differ), every mapping here is spelled out, so the same seed gives the same numbers with
 * any compiler and standard library. The whole state is four 64-bit words, so it can be hashed,
 * saved and restored.
 *
 * There are two kinds of instances:
 * - the *simulation* RNG (RAND, RandomFlip, RandomPoint, and through them Interface::Roll and
 *   Actor::LuckyRoll): one instance owned by the current Game, seeded with a fixed seed in
 *   deterministic mode. Only rules code may draw from it, and only on the main thread.
 * - the *cosmetic* RNG (CosmeticRAND, CosmeticRandomFlip, CosmeticRandomPoint, CosmeticRoll):
 *   one per thread, time seeded, for presentation (particles, animation frames, ambient and voice
 *   sounds, screen shake, debug keys). Drawing from it must never change the game.
 */
class GEM_EXPORT RNG {
public:
	using State = std::array<uint64_t, 4>;

	explicit RNG(uint64_t seed) noexcept;

	void Seed(uint64_t seed) noexcept;
	const State& GetState() const noexcept { return state; }
	void SetState(const State& newState) noexcept;

	/** The raw 64-bit output of the engine. */
	uint64_t Next() noexcept;

	/** Uniform in [0, range); range 0 means the full 64-bit range. Unbiased (rejection sampling). */
	uint64_t Below(uint64_t range) noexcept;

	/**
	 * It is possible to generate random numbers from [-min, +/-max].
	 * It is only necessary that the upper bound is larger or equal to the lower bound - with the exception
	 * that someone wants something like rand() % -foo.
	 */
	template<typename NUM_T = int32_t>
	NUM_T rand(NUM_T min = 0, NUM_T max = std::numeric_limits<NUM_T>::max() - 1) noexcept
	{
		static_assert(std::is_integral<NUM_T>::value, "RNG::rand only produces integers");
		NUM_T signum = 1;
		if (min == max) {
			// For complete fairness and equal timing, this should be a roll, but let's skip it anyway
			return max;
		} else if (std::is_signed<NUM_T>::value && min == 0 && max < 0) {
			// Someone wants rand() % -foo, so we compute -rand(0, +foo)
			// This is the only time where min > max is (sort of) legal.
			// Not handling this will cause the application to crash.
			signum = -1;
			max = -max;
		} else if (min > max) {
			// makes no sense, but also gives unexpected results
			assert(false);
		}

		// two's complement wrap-around makes this correct for signed types too
		const uint64_t lo = static_cast<uint64_t>(static_cast<int64_t>(min));
		const uint64_t hi = static_cast<uint64_t>(static_cast<int64_t>(max));
		const NUM_T randomNum = static_cast<NUM_T>(lo + Below(hi - lo + 1));
		return signum * randomNum;
	}

	/** True with probability pct (0..1). */
	bool randPct(float_t pct) noexcept;

	/** The simulation RNG: the current Game's, or a fixed-seed fallback while there is no game. */
	static RNG& Simulation() noexcept;
	/** The cosmetic RNG of the calling thread. */
	static RNG& Cosmetic() noexcept;
	/** Makes rng the simulation RNG (Game does this for its own); nullptr goes back to the fallback. */
	static void SetSimulation(RNG* rng) noexcept;
	/** The registered simulation RNG, or nullptr while the fallback is in use. */
	static const RNG* GetRegisteredSimulation() noexcept;
	/** A seed for anything that does not need to be reproducible: from the system's random numbers in a WASI sandbox
	 * (Valhalla derives those from the game's seed()), from the clock elsewhere. */
	static uint64_t FreshSeed() noexcept;

private:
	State state {};
};

/** Simulation random number in [min, max]. Rules code only. */
template<typename NUM_T = int32_t>
std::enable_if_t<sizeof(NUM_T) >= sizeof(short), NUM_T>
	RAND(NUM_T min = 0, NUM_T max = std::numeric_limits<NUM_T>::max() - 1) noexcept
{
	return RNG::Simulation().rand(min, max);
}

template<typename NUM_T>
std::enable_if_t<sizeof(NUM_T) < sizeof(short), NUM_T>
	RAND(NUM_T min = 0, NUM_T max = std::numeric_limits<NUM_T>::max() - 1) noexcept
{
	return NUM_T(RNG::Simulation().rand<short>(min, max));
}

inline Point RandomPoint(int xmin = 0, int xmax = std::numeric_limits<int>::max() - 1,
			 int ymin = 0, int ymax = std::numeric_limits<int>::max() - 1)
{
	auto x = RAND(xmin, xmax);
	auto y = RAND(ymin, ymax);
	return Point(x, y);
}

inline bool RandomFlip() noexcept
{
	return RNG::Simulation().rand(0, 1);
}

/** Presentation-only random number in [min, max]: never use it for anything that changes the game. */
template<typename NUM_T = int32_t>
std::enable_if_t<sizeof(NUM_T) >= sizeof(short), NUM_T>
	CosmeticRAND(NUM_T min = 0, NUM_T max = std::numeric_limits<NUM_T>::max() - 1) noexcept
{
	return RNG::Cosmetic().rand(min, max);
}

template<typename NUM_T>
std::enable_if_t<sizeof(NUM_T) < sizeof(short), NUM_T>
	CosmeticRAND(NUM_T min = 0, NUM_T max = std::numeric_limits<NUM_T>::max() - 1) noexcept
{
	return NUM_T(RNG::Cosmetic().rand<short>(min, max));
}

inline Point CosmeticRandomPoint(int xmin, int xmax, int ymin, int ymax)
{
	auto x = CosmeticRAND(xmin, xmax);
	auto y = CosmeticRAND(ymin, ymax);
	return Point(x, y);
}

inline bool CosmeticRandomFlip() noexcept
{
	return RNG::Cosmetic().rand(0, 1);
}

/** Presentation-only dice roll, the cosmetic counterpart of Interface::Roll. */
inline int CosmeticRoll(int dice, int size, int add) noexcept
{
	if (dice < 1 || size < 1) return add;
	for (int i = 0; i < dice; i++) {
		add += CosmeticRAND(1, size);
	}
	return add;
}
}

#ifdef _MSC_VER
	#pragma warning(default : 4146)
#endif

#endif
