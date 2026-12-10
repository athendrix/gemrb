// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Determinism.h"

namespace GemRB {

constexpr uint64_t Determinism::DefaultSeed;

static bool deterministicMode = false;
static uint64_t deterministicSeed = Determinism::DefaultSeed;

bool Determinism::IsEnabled() noexcept
{
	return deterministicMode;
}

uint64_t Determinism::GetSeed() noexcept
{
	return deterministicSeed;
}

void Determinism::SetEnabled(bool enabled, uint64_t seed) noexcept
{
	deterministicMode = enabled;
	deterministicSeed = seed;
}

}
