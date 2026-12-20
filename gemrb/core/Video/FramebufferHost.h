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

#include "Holder.h"
#include "Region.h"

#include <functional>

namespace GemRB {

struct Event;
class Sprite2D;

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
	/** Video::StartTextInput (on) or StopTextInput (off) was called, every time: a host with a text
	 * entry of its own (Valhalla's system keyboard, SPEC §7.8) raises or closes it. */
	virtual void TextInput(bool /*on*/) {}
	/** The cursor the window manager would blit at the pointer this frame (nullptr: none now;
	 * grey: over a disabled window). True if the host draws it itself (Valhalla's host cursor,
	 * SPEC §7.3c), then the driver does not; false keeps the in-frame cursor. */
	virtual bool HostCursor(const Holder<Sprite2D>& /*cursor*/, bool /*grey*/) { return false; }

	static void Set(FramebufferHost* host) noexcept;
	static FramebufferHost* Get() noexcept;
};

}

#endif
