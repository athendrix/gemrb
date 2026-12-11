// SPDX-FileCopyrightText: 2025 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "AudioBackend.h"

#include "MixerOutput.h"

namespace GemRB {

const TypeID AudioBackend::ID = { "Audio" };

static MixerOutput* mixerOutput = nullptr;

void MixerOutput::Set(MixerOutput* output) noexcept
{
	mixerOutput = output;
}

MixerOutput* MixerOutput::Get() noexcept
{
	return mixerOutput;
}
}
