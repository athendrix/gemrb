// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// What the software framebuffer video driver ("fb", plugins/FBVideo) needs from whoever shows
// its frames (fork/CLIENT.md, M5): the Valhalla client module presents them with fb_present and
// feeds its seat's pad, pointer and keys in. Without a host the driver composes into memory of
// its own (benchmarks, tests) and has no input.

#ifndef FRAMEBUFFERHOST_H
#define FRAMEBUFFERHOST_H

#include "exports.h"
#include "globals.h"

#include "Region.h"

#include <functional>

namespace GemRB {

struct Event;

class GEM_EXPORT FramebufferHost {
public:
	using Dispatch = std::function<void(Event&&)>;

	virtual ~FramebufferHost() = default;

	/** Where to compose a frame of this size: size.w * size.h pixels, each 4 bytes R, G, B, A in
	 * memory order (RGBA8). The storage must stay valid until the next call. nullptr: the driver
	 * composes into memory of its own. */
	virtual uint32_t* FrameStorage(const Size& size) = 0;
	/** The frame in FrameStorage() is complete (once per Video::SwapBuffers()). */
	virtual void FrameReady(const Size& size) = 0;
	/** Called from the driver's event poll (every SwapBuffers()): dispatch the input that arrived
	 * since the last call, and anything that moves with time (pad cursor, key repeat). */
	virtual void PollInput(const Dispatch& dispatch) = 0;
	/** The display's refresh rate, for scroll speeds (0: unknown). */
	virtual int RefreshRate() const { return 60; }

	static void Set(FramebufferHost* host) noexcept;
	static FramebufferHost* Get() noexcept;
};

}

#endif
