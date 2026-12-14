// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The Valhalla client's screen and pointer geometry (fork/CLIENT.md §2, Valhalla SPEC §6.2, §7.3),
// engine-free so that tests can check it at every display size:
//
// - the ROM's [display] (manifest.toml): logical_size is the safe area pointers are measured in,
//   min_size and max_size bound the render size the host picks;
// - the engine's screen for a render size: that size (the host already applied the ROM's bounds,
//   its aspect range and render_scale), divided by a whole pixel scale if the ROM asks for one,
//   grown uniformly to the game's own minimum (bg2ee's GUI needs 1024x768) and kept within
//   max_size;
// - pointers: the host measures them on the frame the client presented (its size, not the
//   display's), in safe-area units centred in that frame, so they map back through the same safe
//   area of the engine's screen.

#ifndef CLIENT_VALHALLADISPLAY_H
#define CLIENT_VALHALLADISPLAY_H

#include "Region.h"

#include <cstdint>
#include <string>

namespace GemRB {
namespace Valhalla {

	struct DisplaySpec {
		Size logical { 640, 480 };
		Size min { 640, 480 };
		Size max { 1920, 1080 };
	};

	/** The [display] section of a manifest.toml: logical_size, min_size, max_size (the rest is
	 * ignored). Missing or malformed values keep spec's; the result is always usable (positive,
	 * min <= max, at most 8192 per side). */
	DisplaySpec ParseManifestDisplay(const std::string& toml, DisplaySpec spec = DisplaySpec());

	/** The engine's screen for a render size of display (display_size), at least gameMin (the
	 * game's own smallest screen, grown uniformly so the aspect stays) and within spec.max.
	 * pixelScale > 1 draws at display / pixelScale (the host scales it up). */
	Size ScreenForDisplay(const Size& display, const DisplaySpec& spec, const Size& gameMin, int pixelScale = 1);

	/** A pointer in safe-area units (x, y and 1/256 fractions) on a presented frame of
	 * frame.w x frame.h with the safe area logical, in frame pixels, clamped to -1..frame. */
	Point PointerToFrame(int16_t x, int16_t y, uint8_t xFrac, uint8_t yFrac, const Size& frame, const Size& logical);

	/** The inverse, for tests and scripted input: a frame pixel's centre in safe-area units. */
	void FrameToPointer(const Point& p, const Size& frame, const Size& logical, int16_t& x, int16_t& y, uint8_t& xFrac, uint8_t& yFrac);

}
}

#endif
