// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The output of the "mixer" audio driver (plugins/MixerAudio, fork/CLIENT.md M5): a software
// mixer without threads or devices. Whoever plays its output (the Valhalla client module, with
// audio_stream_track) pulls the mixed samples once per tick.

#ifndef H_AUDIO_MIXER_OUTPUT
#define H_AUDIO_MIXER_OUTPUT

#include "exports.h"

#include <cstddef>
#include <cstdint>

namespace GemRB {

class GEM_EXPORT MixerOutput {
public:
	static constexpr uint32_t Rate = 48000; // frames per second
	static constexpr uint32_t MaxFrames = Rate; // per Mix() call

	virtual ~MixerOutput() = default;
	/** The next `frames` (at most MaxFrames) stereo frames, interleaved signed 16-bit: music
	 * (streams) and effects (sounds, ambients, speech) apart, for the host's two mixer tracks. */
	virtual void Mix(int16_t* music, int16_t* effects, uint32_t frames) = 0;

	static void Set(MixerOutput* output) noexcept;
	static MixerOutput* Get() noexcept;
};

}

#endif
