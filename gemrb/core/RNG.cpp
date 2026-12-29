// SPDX-FileCopyrightText: 2020 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "RNG.h"

#include "Determinism.h"

#include <chrono>
#include <ctime>
#ifdef __wasi__
	#include <unistd.h>
#endif

namespace GemRB {

static uint64_t SplitMix64(uint64_t& x) noexcept
{
	uint64_t z = (x += 0x9E3779B97F4A7C15ULL);
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
	return z ^ (z >> 31);
}

static inline uint64_t RotL(uint64_t x, int k) noexcept
{
	return (x << k) | (x >> (64 - k));
}

RNG::RNG(uint64_t seed) noexcept
{
	Seed(seed);
}

void RNG::Seed(uint64_t seed) noexcept
{
	uint64_t x = seed;
	for (auto& word : state) {
		word = SplitMix64(x);
	}
}

void RNG::SetState(const State& newState) noexcept
{
	state = newState;
	// the all-zero state is the one fixed point of xoshiro
	if (!(state[0] | state[1] | state[2] | state[3])) {
		Seed(0);
	}
}

// xoshiro256** 1.0, public domain, by David Blackman and Sebastiano Vigna
uint64_t RNG::Next() noexcept
{
	const uint64_t result = RotL(state[1] * 5, 7) * 9;
	const uint64_t t = state[1] << 17;

	state[2] ^= state[0];
	state[3] ^= state[1];
	state[1] ^= state[2];
	state[0] ^= state[3];
	state[2] ^= t;
	state[3] = RotL(state[3], 45);

	return result;
}

uint64_t RNG::Below(uint64_t range) noexcept
{
	if (range == 0) return Next();
	// 2^64 mod range: values below it would make the low residues more likely
	const uint64_t threshold = (0 - range) % range;
	while (true) {
		const uint64_t x = Next();
		if (x >= threshold) return x % range;
	}
}

bool RNG::randPct(float_t pct) noexcept
{
	// the top 53 bits as a double in [0, 1); both steps are exact
	const double unit = double(Next() >> 11) * (1.0 / 9007199254740992.0);
	return unit < double(pct);
}

uint64_t RNG::FreshSeed() noexcept
{
#ifdef __wasi__
	// the clock there starts alike in every game
	uint64_t seed = 0;
	if (getentropy(&seed, sizeof(seed)) == 0) return seed;
#endif
	const auto now = std::chrono::high_resolution_clock::now().time_since_epoch().count();
	return static_cast<uint64_t>(now) ^ (static_cast<uint64_t>(time(nullptr)) << 32);
}

static RNG* registeredSimulation = nullptr;

static RNG& FallbackSimulation() noexcept
{
	static RNG fallback(Determinism::DefaultSeed);
	return fallback;
}

RNG& RNG::Simulation() noexcept
{
	return registeredSimulation ? *registeredSimulation : FallbackSimulation();
}

void RNG::SetSimulation(RNG* rng) noexcept
{
	registeredSimulation = rng;
}

const RNG* RNG::GetRegisteredSimulation() noexcept
{
	return registeredSimulation;
}

RNG& RNG::Cosmetic() noexcept
{
	static thread_local RNG instance(FreshSeed());
	return instance;
}

}
