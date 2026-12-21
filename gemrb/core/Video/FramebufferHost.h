// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// What the framebuffer video driver ("fb", plugins/FBVideo) needs from whoever shows its frames
// (fork/CLIENT.md, M5): the Valhalla client module presents them with fb_present, or has them
// drawn by Valhalla's 2D drawing service (gfx2d, SPEC §6.3) when the host has it, and feeds its
// seat's pad, pointer and keys in. Without a host the driver composes into memory of its own
// (benchmarks, tests) and has no input.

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

/** Valhalla's gfx2d imports (SPEC §6.3), as a host offers them: every call answers what the import
 * does (handles and counts >= 0, negative error codes). Valid only while CallsAllowed() (the
 * module's init and render: any other phase traps in Valhalla). */
class GEM_EXPORT Gfx2dHost {
public:
	virtual ~Gfx2dHost() = default;
	/** Whether the gfx2d imports may be called now (init and render only). */
	virtual bool CallsAllowed() const = 0;
	/** The screen (target 0) a batch draws to now: the host's render size. */
	virtual Size Screen() const = 0;
	/** gfx_caps: up to cap bytes of capability words; 48, or negative without the service. */
	virtual int32_t Caps(uint32_t* out, size_t cap) = 0;
	/** Whether batches may hold SET_MASK (feature 26, gfx2d_mask: a per-pixel mask for sprites,
	 * which the driver uses for the wall stencil). */
	virtual bool Masks() { return false; }
	virtual int32_t TextureCreate(uint32_t w, uint32_t h, uint32_t format, const void* data) = 0;
	virtual int32_t TextureUpdate(uint32_t tex, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data, size_t len, uint32_t stride) = 0;
	virtual int32_t PaletteCreate(const uint32_t* entries, uint32_t count) = 0;
	virtual int32_t Destroy(uint32_t kind, uint32_t handle) = 0;
	virtual int32_t Batch(const void* data, size_t len) = 0;
	virtual int32_t LastError(char* out, size_t cap) = 0;
	/** The memory batches are written in (render-private scratch in a Valhalla module): at
	 * least 64 KiB, at most gfx2d's batch limit. */
	virtual uint8_t* BatchMemory(size_t& cap) = 0;
	/** A frame went to the screen: the engine's screen of engine pixels drawn at fit (screen
	 * pixels: origin, and the size it covers), so that pointers map back onto it. */
	virtual void Presented(const Size& /*screen*/, const Size& /*engine*/, const Region& /*fit*/) {}
	/** The driver draws through the service from now on (ok), or composes frames itself after all
	 * (it did not start: no usable service). Called once, when the display is made. */
	virtual void Started(bool /*ok*/) {}
};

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
	/** The 2D drawing service, when the host has it and the driver should draw through it
	 * instead of composing frames itself (nullptr: the framebuffer and FrameReady). Asked once,
	 * when the display is made. */
	virtual Gfx2dHost* Gfx2d() { return nullptr; }

	static void Set(FramebufferHost* host) noexcept;
	static FramebufferHost* Get() noexcept;
};

}

#endif
