// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The Valhalla client's screen and pointer geometry (client/ValhallaDisplay.h, fork/CLIENT.md §2):
// the screen chosen for a display, and pointers mapped back exactly as Valhalla's hosts map them
// (crates/frontend/src/touch.rs map_point: frame pixels of the presented frame, then the safe
// area in f32).

#include "../../client/ValhallaDisplay.h"

#include <cmath>
#include <gtest/gtest.h>

namespace GemRB {

namespace {

	// the host's side, transcribed: an output pixel over the presented frame (here 1:1 with frame
	// pixels, the host's fit scaling cancels out) to safe-area units with a 1/256 fraction
	void HostMapPoint(float fx, float fy, const Size& frame, const Size& logical, int16_t& x, int16_t& y, uint8_t& xf, uint8_t& yf)
	{
		const float lw = float(logical.w);
		const float lh = float(logical.h);
		const float k = std::min(float(frame.w) / lw, float(frame.h) / lh);
		const float ox = (float(frame.w) - lw * k) / 2.0F;
		const float oy = (float(frame.h) - lh * k) / 2.0F;
		const auto split = [](float v, int16_t& whole, uint8_t& frac) {
			v = std::min(std::max(v, -32768.0F), 32767.996F);
			const float w = std::floor(v);
			whole = int16_t(w);
			frac = uint8_t(std::min(std::max(std::floor((v - w) * 256.0F), 0.0F), 255.0F));
		};
		split((fx - ox) / k, x, xf);
		split((fy - oy) / k, y, yf);
	}

	const Valhalla::DisplaySpec& Demo()
	{
		static const Valhalla::DisplaySpec spec = Valhalla::ParseManifestDisplay(
			"[display]\nlogical_size = [640, 480]\nscaling = \"adaptive\"\nmin_size = [640, 480]\nmax_size = [1920, 1080]\n");
		return spec;
	}

	const Valhalla::DisplaySpec& EE()
	{
		static const Valhalla::DisplaySpec spec = Valhalla::ParseManifestDisplay(
			"[rom]\nid = \"x\"\n[display]\n# the EE's GUI\nlogical_size = [1024, 768]\nscaling = \"adaptive\"\n"
			"aspect_ratios = \"any\"\nmin_size = [1024, 768] # at least\nmax_size = [1920, 1080]\n[features]\nmax_size = [1, 1]\n");
		return spec;
	}

}

TEST(ValhallaDisplay, ManifestDisplaySection)
{
	EXPECT_EQ(EE().logical, Size(1024, 768));
	EXPECT_EQ(EE().min, Size(1024, 768));
	EXPECT_EQ(EE().max, Size(1920, 1080)); // [features] max_size is not the display's
	// malformed values keep the defaults; the result stays usable
	const Valhalla::DisplaySpec bad = Valhalla::ParseManifestDisplay("[display]\nlogical_size = [0, 480]\nmin_size = [9000, 10]\n"
									 "max_size = [800, 600]\nlogical_size = 640x480\n");
	EXPECT_EQ(bad.logical, Size(640, 480));
	EXPECT_EQ(bad.max, Size(800, 600));
	EXPECT_LE(bad.min.w, bad.max.w);
	EXPECT_LE(bad.min.h, bad.max.h);
	const Valhalla::DisplaySpec none = Valhalla::ParseManifestDisplay("");
	EXPECT_EQ(none.logical, Size(640, 480));
}

TEST(ValhallaDisplay, ScreenFollowsTheDisplay)
{
	// the render size the host picked is the screen, at least the game's minimum
	for (const Size& d : { Size(1280, 800), Size(1600, 900), Size(1920, 1080), Size(1024, 768) }) {
		EXPECT_EQ(Valhalla::ScreenForDisplay(d, EE(), Size(1024, 768)), d) << d.w << "x" << d.h;
	}
	EXPECT_EQ(Valhalla::ScreenForDisplay(Size(1280, 720), Demo(), Size(800, 600)), Size(1280, 720));
	EXPECT_EQ(Valhalla::ScreenForDisplay(Size(1920, 1080), Demo(), Size(800, 600)), Size(1920, 1080));
	// smaller than the game: grown with the aspect kept (the host scales the frame down)
	EXPECT_EQ(Valhalla::ScreenForDisplay(Size(640, 480), Demo(), Size(800, 600)), Size(800, 600));
	EXPECT_EQ(Valhalla::ScreenForDisplay(Size(960, 540), EE(), Size(1024, 768)), Size(1366, 768));
	EXPECT_EQ(Valhalla::ScreenForDisplay(Size(1280, 720), EE(), Size(1024, 768)), Size(1366, 768));
	// grown to 1024x1152, then held to max_size's height: the minimum width wins over the aspect
	EXPECT_EQ(Valhalla::ScreenForDisplay(Size(960, 1080), EE(), Size(1024, 768)), Size(1024, 1080));
	// never more than max_size, and never less than the minimum on either side
	const Size wide = Valhalla::ScreenForDisplay(Size(1920, 400), EE(), Size(1024, 768));
	EXPECT_LE(wide.w, 1920);
	EXPECT_GE(wide.h, 768);
	// a pixel scale draws at a share of the display
	EXPECT_EQ(Valhalla::ScreenForDisplay(Size(1920, 1080), Demo(), Size(800, 600), 2), Size(1067, 600));
	EXPECT_EQ(Valhalla::ScreenForDisplay(Size(2560, 1440), Demo(), Size(800, 600), 2), Size(1280, 720));
	// nonsense from the host: the safe area's size
	EXPECT_EQ(Valhalla::ScreenForDisplay(Size(0, 0), EE(), Size(1024, 768)), Size(1024, 768));
	EXPECT_EQ(Valhalla::ScreenForDisplay(Size(99999, 5), Demo(), Size(800, 600)), Size(800, 600));
}

TEST(ValhallaDisplay, PointersMapOneToOneOnEveryFrame)
{
	// every frame pixel's centre, as the host reports it, comes back as that pixel, for frames
	// that equal the display and for frames the host had to fit (any presented size)
	const Valhalla::DisplaySpec* specs[] = { &Demo(), &EE() };
	const Size frames[] = { Size(640, 480), Size(800, 600), Size(1024, 768), Size(1280, 720), Size(1280, 800), Size(1366, 768),
				Size(1920, 1080), Size(1024, 1152) };
	for (const Valhalla::DisplaySpec* spec : specs) {
		for (const Size& frame : frames) {
			for (int y = 0; y < frame.h; y += 7) {
				for (int x = 0; x < frame.w; x += 5) {
					int16_t px = 0;
					int16_t py = 0;
					uint8_t fx = 0;
					uint8_t fy = 0;
					HostMapPoint(float(x) + 0.5F, float(y) + 0.5F, frame, spec->logical, px, py, fx, fy);
					const Point p = Valhalla::PointerToFrame(px, py, fx, fy, frame, spec->logical);
					ASSERT_EQ(p, Point(x, y)) << frame.w << "x" << frame.h << " logical " << spec->logical.w;
				}
			}
		}
	}
	// the corners and the centre of a 1280x720 frame with the EE's 1024x768 safe area
	// (k = 0.9375, pillarboxed by 160 pixels): the margins are negative or beyond 1024
	int16_t x = 0;
	int16_t y = 0;
	uint8_t fx = 0;
	uint8_t fy = 0;
	Valhalla::FrameToPointer(Point(0, 0), Size(1280, 720), EE().logical, x, y, fx, fy);
	EXPECT_LT(x, 0);
	EXPECT_EQ(y, 0);
	EXPECT_EQ(Valhalla::PointerToFrame(512, 384, 0, 0, Size(1280, 720), EE().logical), Point(640, 360));
	// the old mistake: the demo's 640x480 units read on an 800x600 screen inside a 1280x720 display
	EXPECT_EQ(Valhalla::PointerToFrame(320, 240, 0, 0, Size(800, 600), Demo().logical), Point(400, 300));
	// outside the frame: clamped to just beyond it
	EXPECT_EQ(Valhalla::PointerToFrame(-30000, 30000, 0, 0, Size(800, 600), Demo().logical), Point(-1, 600));
}

}
