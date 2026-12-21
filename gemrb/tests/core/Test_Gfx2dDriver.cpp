// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The framebuffer driver's two ways to make a frame (plugins/FBVideo/FBVideo.h) give the same
// picture: the same draws through the software blitters and through gfx2d (Gfx2dRenderer, drawn
// by the client host's reference renderer, client/Gfx2dReference), for every blend mode, the
// effects, mirroring, the wall stencil (with the host's masks and without), primitives and the
// composition of a window with alpha.
// The float blend modes of gfx2d round where the blitters truncate: a step or two per channel.

#include "Palette.h"

#include "../../client/Gfx2dReference.h"
#include "../../plugins/FBVideo/FBVideo.h"
#include "../../plugins/FBVideo/Gfx2dRenderer.h"
#include "Video/FramebufferHost.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <gtest/gtest.h>
#include <memory>
#include <vector>

namespace GemRB {

namespace {

	const Size ScreenSize(64, 48);

	class TestHost : public FramebufferHost,
			 public Gfx2dHost {
	public:
		explicit TestHost(bool gfx)
			: useGfx(gfx)
		{
			mem.resize(1 << 16);
			ref.SetScreen(uint32_t(ScreenSize.w), uint32_t(ScreenSize.h));
		}

		uint32_t* FrameStorage(const Size& size) override
		{
			frame.assign(size_t(size.w) * size_t(size.h), 0);
			return frame.data();
		}
		void FrameReady(const Size&) override {}
		void PollInput(const Dispatch&) override {}
		Gfx2dHost* Gfx2d() override { return useGfx ? this : nullptr; }

		bool CallsAllowed() const override { return true; }
		Size Screen() const override { return ScreenSize; }
		int32_t Caps(uint32_t* out, size_t cap) override
		{
			const int32_t n = ref.Caps(out, cap);
			if (maxTextures && cap >= 16) out[3] = maxTextures;
			return n;
		}
		bool Masks() override { return masks; }
		int32_t TextureCreate(uint32_t w, uint32_t h, uint32_t format, const void* data) override { return ref.TextureCreate(w, h, format, data); }
		int32_t TextureUpdate(uint32_t tex, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data, size_t len, uint32_t stride) override
		{
			return ref.TextureUpdate(tex, x, y, w, h, data, len, stride);
		}
		int32_t PaletteCreate(const uint32_t* entries, uint32_t count) override { return ref.PaletteCreate(entries, count); }
		int32_t Destroy(uint32_t kind, uint32_t handle) override { return ref.Destroy(kind, handle); }
		int32_t Batch(const void* data, size_t len) override
		{
			const int32_t r = ref.Batch(data, len);
			if (r < 0) ++failures;
			return r;
		}
		int32_t LastError(char* out, size_t cap) override { return ref.LastError(out, cap); }
		uint8_t* BatchMemory(size_t& cap) override
		{
			cap = mem.size();
			return mem.data();
		}

		bool useGfx;
		Gfx2dReference ref;
		std::vector<uint8_t> mem;
		std::vector<uint32_t> frame;
		int failures = 0;
		uint32_t maxTextures = 0; // a smaller quota than the reference's
		bool masks = true; // SET_MASK (feature 26)
	};

	// a small 8-bit sprite: a ring of colours around a colour-keyed hole, one entry half
	// transparent; and a true-colour one with an alpha ramp
	Holder<Sprite2D> PalettedSprite(Video& video)
	{
		std::vector<Color> colors(256);
		for (int i = 0; i < 256; ++i) {
			colors[size_t(i)] = Color(uint8_t(i * 7), uint8_t(255 - i * 3), uint8_t(i * 13), 255);
		}
		colors[5].a = 128;
		auto pal = MakeHolder<Palette>(colors.begin(), colors.end());
		const int w = 13, h = 9;
		uint8_t* px = static_cast<uint8_t*>(malloc(size_t(w * h)));
		for (int y = 0; y < h; ++y) {
			for (int x = 0; x < w; ++x) {
				uint8_t v = uint8_t(1 + (x * 3 + y * 5) % 40);
				if (x > 4 && x < 8 && y > 2 && y < 6) v = 0; // the key
				if (x == 2) v = 5;
				px[y * w + x] = v;
			}
		}
		Holder<Sprite2D> spr = video.CreateSprite(Region(2, 3, w, h), px, PixelFormat::Paletted8Bit(pal, true, 0));
		return spr;
	}

	Holder<Sprite2D> RGBASprite(Video& video, bool opaque)
	{
		const int w = 11, h = 10;
		uint32_t* px = static_cast<uint32_t*>(malloc(size_t(w * h) * 4));
		for (int y = 0; y < h; ++y) {
			for (int x = 0; x < w; ++x) {
				const uint8_t a = opaque ? 255 : uint8_t(x * 25);
				px[y * w + x] = uint32_t(x * 20) | uint32_t(y * 25) << 8 | uint32_t(200 - x * 10) << 16 | uint32_t(a) << 24;
			}
		}
		return video.CreateSprite(Region(0, 0, w, h), px, FBDisplayFormat());
	}

	using Scene = void (*)(Video& video, const VideoBufferPtr& stencil);

	// the frame both ways; the largest channel difference and how many pixels differ. masks: the
	// host has SET_MASK; stats: the gfx2d renderer's at the end
	void Compare(Scene scene, int tolerance, const char* what, bool masks = true, Gfx2dRenderer::Stats* stats = nullptr)
	{
		TestHost fbHost(false);
		TestHost gfxHost(true);
		gfxHost.masks = masks;
		std::vector<uint32_t> frames[2];
		for (int way = 0; way < 2; ++way) {
			TestHost& host = way ? gfxHost : fbHost;
			FramebufferHost::Set(&host);
			auto video = std::make_unique<FBVideoDriver>();
			ASSERT_EQ(video->CreateDisplay(ScreenSize, 32, false, "", false), GEM_OK);
			ASSERT_EQ(video->Renderer() != nullptr, bool(way)) << what;
			VideoBufferPtr stencil = video->CreateStencilBuffer(Region(Point(), ScreenSize));
			// two frames: the second draws with what the first left in the caches
			for (int i = 0; i < 2; ++i) {
				scene(*video, stencil);
			}
			frames[way] = way ? host.ref.Screen() : host.frame;
			EXPECT_EQ(host.failures, 0) << what;
			if (way && stats) *stats = video->Renderer()->GetStats();
			video->SetStencilBuffer(nullptr);
			stencil = nullptr;
			video.reset();
			FramebufferHost::Set(nullptr);
		}
		ASSERT_EQ(frames[0].size(), frames[1].size()) << what;
		// something was drawn both ways (not two black screens)
		for (const auto& frame : frames) {
			std::vector<uint32_t> colours(frame);
			std::sort(colours.begin(), colours.end());
			EXPECT_GT(std::unique(colours.begin(), colours.end()) - colours.begin(), 8) << what;
		}
		// the screen is opaque both ways (hosts may not ignore its alpha: the browser's canvas)
		for (const auto& frame : frames) {
			EXPECT_EQ(std::count_if(frame.begin(), frame.end(), [](uint32_t px) { return (px >> 24) != 255; }), 0) << what;
		}
		int worst = 0;
		int differ = 0;
		for (size_t i = 0; i < frames[0].size(); ++i) {
			int d = 0;
			for (int c = 0; c < 3; ++c) {
				d = std::max(d, std::abs(int((frames[0][i] >> (8 * c)) & 0xFF) - int((frames[1][i] >> (8 * c)) & 0xFF)));
			}
			worst = std::max(worst, d);
			if (d) ++differ;
		}
		EXPECT_LE(worst, tolerance) << what << ": " << differ << " pixels differ";
	}

	void Background(Video& video, VideoBufferPtr& game)
	{
		game = video.CreateBuffer(Region(Point(), ScreenSize), Video::BufferFormat::DISPLAY);
		video.PushDrawingBuffer(game);
		for (int i = 0; i < 8; ++i) {
			video.DrawRect(Region(i * 8, 0, 8, ScreenSize.h), Color(uint8_t(i * 30), uint8_t(200 - i * 20), uint8_t(60 + i * 10), 255), true);
		}
	}

}

#define SPRITE_SCENE(name, flagsExpr, tintExpr, paletted) \
	void name(Video& video, const VideoBufferPtr&) \
	{ \
		VideoBufferPtr game; \
		Background(video, game); \
		const Holder<Sprite2D> spr = paletted ? PalettedSprite(video) : RGBASprite(video, false); \
		video.BlitGameSprite(spr, Point(10, 10), flagsExpr, tintExpr); \
		video.BlitGameSprite(spr, Point(30, 20), (flagsExpr) | BlitFlags::MIRRORX, tintExpr); \
		video.BlitGameSprite(spr, Point(-3, 40), (flagsExpr) | BlitFlags::MIRRORY, tintExpr); \
		video.BlitGameSprite(spr, Point(60, 30), (flagsExpr) | BlitFlags::MIRRORX | BlitFlags::MIRRORY, tintExpr); \
		video.SwapBuffers(0); \
	}

namespace {
	const Color Tint(200, 120, 60, 160);
	SPRITE_SCENE(PalNone, BlitFlags::NONE, Color(), true)
	SPRITE_SCENE(PalBlend, BlitFlags::BLENDED, Color(), true)
	SPRITE_SCENE(PalHalf, BlitFlags::BLENDED | BlitFlags::HALFTRANS, Color(), true)
	SPRITE_SCENE(PalAdd, BlitFlags::ADD, Color(), true)
	SPRITE_SCENE(PalMod, BlitFlags::MOD, Color(), true)
	SPRITE_SCENE(PalMul, BlitFlags::MUL, Color(), true)
	SPRITE_SCENE(PalSrc, BlitFlags::SRC, Color(), true)
	SPRITE_SCENE(PalDst, BlitFlags::DST, Color(), true)
	SPRITE_SCENE(PalOneMinusDst, BlitFlags::ONE_MINUS_DST, Color(), true)
	SPRITE_SCENE(PalGrey, BlitFlags::BLENDED | BlitFlags::GREY, Color(), true)
	SPRITE_SCENE(PalSepia, BlitFlags::BLENDED | BlitFlags::SEPIA, Color(), true)
	SPRITE_SCENE(PalTint, BlitFlags::BLENDED | BlitFlags::COLOR_MOD | BlitFlags::ALPHA_MOD, Tint, true)
	SPRITE_SCENE(RgbaNone, BlitFlags::NONE, Color(), false)
	SPRITE_SCENE(RgbaBlend, BlitFlags::BLENDED, Color(), false)
	SPRITE_SCENE(RgbaHalf, BlitFlags::BLENDED | BlitFlags::HALFTRANS, Color(), false)
	SPRITE_SCENE(RgbaAdd, BlitFlags::ADD, Color(), false)
	SPRITE_SCENE(RgbaMod, BlitFlags::MOD, Color(), false)
	SPRITE_SCENE(RgbaMul, BlitFlags::MUL, Color(), false)
	SPRITE_SCENE(RgbaOneMinusDst, BlitFlags::ONE_MINUS_DST, Color(), false)
	SPRITE_SCENE(RgbaGrey, BlitFlags::BLENDED | BlitFlags::GREY, Color(), false)
	SPRITE_SCENE(RgbaTint, BlitFlags::BLENDED | BlitFlags::COLOR_MOD | BlitFlags::ALPHA_MOD, Tint, false)

	// the wall stencil: actors behind a polygon, faded (alpha channel) and dithered
	void Stencil(Video& video, const VideoBufferPtr& stencil)
	{
		VideoBufferPtr game;
		Background(video, game);
		video.PushDrawingBuffer(stencil);
		video.DrawRect(Region(0, 0, ScreenSize.w, ScreenSize.h), Color(), true);
		video.DrawRect(Region(14, 12, 20, 14), Color(0, 0, 0, 255), true);
		video.DrawRect(Region(36, 18, 20, 14), Color(0, 0, 0, 128), true);
		video.PopDrawingBuffer();
		video.SetStencilBuffer(stencil);
		const Holder<Sprite2D> spr = PalettedSprite(video);
		video.BlitGameSprite(spr, Point(12, 12), BlitFlags::BLENDED | BlitFlags::STENCIL_ALPHA, Color());
		video.BlitGameSprite(spr, Point(40, 20), BlitFlags::BLENDED | BlitFlags::STENCIL_ALPHA | BlitFlags::STENCIL_DITHER, Color());
		video.BlitGameSprite(RGBASprite(video, false), Point(20, 30), BlitFlags::BLENDED | BlitFlags::STENCIL_ALPHA, Color());
		video.SwapBuffers(0);
	}

	// the walls as the game draws them (Map::DrawStencil): the red channel 0x80 (dithered walls) or
	// 0xff, blue 0xff, alpha 0x80; actors dithered on red, area animations faded, the selected
	// actor dithered on alpha, and an object both behind and in front of walls with a stencil of
	// its own at an odd place (the dither's checkerboard follows the target, not the stencil)
	void Walls(Video& video, const VideoBufferPtr& stencil)
	{
		VideoBufferPtr game;
		Background(video, game);
		video.PushDrawingBuffer(stencil);
		video.DrawRect(Region(0, 0, ScreenSize.w, ScreenSize.h), Color(), true);
		video.DrawRect(Region(8, 8, 24, 16), Color(0x80, 0, 0xff, 0x80), true);
		video.DrawRect(Region(32, 8, 24, 16), Color(0xff, 0x80, 0xff, 0x80), true);
		video.DrawRect(Region(10, 30, 40, 12), Color(0xff, 0xff, 0xff, 0x80), true);
		video.PopDrawingBuffer();
		video.SetStencilBuffer(stencil);
		const Holder<Sprite2D> pal = PalettedSprite(video);
		const Holder<Sprite2D> rgba = RGBASprite(video, false);
		const Holder<Sprite2D> solid = RGBASprite(video, true);
		const BlitFlags dither = BlitFlags::STENCIL_DITHER;
		video.BlitGameSprite(pal, Point(6, 6), BlitFlags::BLENDED | BlitFlags::STENCIL_RED | dither, Color());
		video.BlitGameSprite(pal, Point(28, 10), BlitFlags::BLENDED | BlitFlags::STENCIL_RED | dither | BlitFlags::MIRRORX, Color());
		video.BlitGameSprite(pal, Point(44, 12), BlitFlags::BLENDED | BlitFlags::STENCIL_ALPHA | dither, Color());
		video.BlitGameSprite(pal, Point(12, 28), BlitFlags::BLENDED | BlitFlags::STENCIL_RED, Color()); // an area animation
		video.BlitGameSprite(pal, Point(30, 30), BlitFlags::ADD | BlitFlags::STENCIL_GREEN, Color());
		video.BlitGameSprite(pal, Point(20, 14), BlitFlags::MOD | BlitFlags::STENCIL_RED | dither, Color()); // dithered: masked
		video.BlitGameSprite(pal, Point(40, 26), BlitFlags::MUL | BlitFlags::STENCIL_BLUE, Color()); // faded MUL: shaded here
		video.BlitGameSprite(rgba, Point(26, 32), BlitFlags::BLENDED | BlitFlags::STENCIL_RED, Color());
		video.BlitGameSprite(solid, Point(2, 34), BlitFlags::BLENDED | BlitFlags::STENCIL_BLUE | dither, Color());
		video.BlitGameSprite(pal, Point(50, 30), BlitFlags::BLENDED | BlitFlags::HALFTRANS | BlitFlags::STENCIL_BLUE, Color());
		// an object's own stencil, where it stands
		const VideoBufferPtr own = video.CreateStencilBuffer(Region(17, 3, 14, 11));
		video.PushDrawingBuffer(own);
		video.DrawRect(Region(0, 0, 7, 11), Color(0xff, 0, 0xff, 0x80), true);
		video.PopDrawingBuffer();
		video.SetStencilBuffer(own);
		video.BlitGameSprite(pal, Point(17, 3), BlitFlags::BLENDED | BlitFlags::STENCIL_RED | dither, Color());
		video.SetStencilBuffer(stencil);
		video.SwapBuffers(0);
	}

	// a cursor: an 8-bit sprite with a half transparent shadow, unblended into the HUD's buffer
	void Cursor(Video& video, const VideoBufferPtr&)
	{
		VideoBufferPtr game;
		Background(video, game);
		VideoBufferPtr hud = video.CreateBuffer(Region(Point(), ScreenSize), Video::BufferFormat::DISPLAY_ALPHA);
		video.PushDrawingBuffer(hud);
		video.BlitSprite(PalettedSprite(video), Point(20, 12));
		video.SwapBuffers(0);
	}

	// a menu without the game: its (opaque) buffer cleared and never drawn in, under the cursor;
	// each frame must still cover the screen with black, not show the last one through
	void BlankGame(Video& video, const VideoBufferPtr&)
	{
		VideoBufferPtr game = video.CreateBuffer(Region(Point(), ScreenSize), Video::BufferFormat::DISPLAY);
		game->Clear();
		video.PushDrawingBuffer(game);
		VideoBufferPtr hud = video.CreateBuffer(Region(Point(), ScreenSize), Video::BufferFormat::DISPLAY_ALPHA);
		video.PushDrawingBuffer(hud);
		video.BlitSprite(PalettedSprite(video), Point(20, 12));
		video.SwapBuffers(0);
		hud->Clear();
		video.PushDrawingBuffer(game);
		video.PushDrawingBuffer(hud);
		video.BlitSprite(PalettedSprite(video), Point(20, 12));
		video.SwapBuffers(0);
	}

	// a game buffer drawn in only in parts (unexplored, black): half transparent fills and an
	// unblended sprite with alpha there; the screen stays opaque
	void PartlyDrawnGame(Video& video, const VideoBufferPtr&)
	{
		VideoBufferPtr game = video.CreateBuffer(Region(Point(), ScreenSize), Video::BufferFormat::DISPLAY);
		game->Clear();
		video.PushDrawingBuffer(game);
		video.DrawRect(Region(0, 0, 30, 20), Color(200, 100, 50, 255), true);
		video.DrawRect(Region(20, 10, 30, 20), Color(0, 0, 0, 128), true, BlitFlags::BLENDED);
		video.DrawRect(Region(40, 30, 10, 10), Color(90, 200, 30, 60), true);
		video.BlitSprite(RGBASprite(video, false), Point(4, 34));
		video.BlitGameSprite(PalettedSprite(video), Point(50, 12), BlitFlags::BLENDED | BlitFlags::HALFTRANS, Color());
		video.SwapBuffers(0);
	}

	// primitives, and a window with alpha over the game (as GUI windows are composed)
	void Windows(Video& video, const VideoBufferPtr&)
	{
		VideoBufferPtr game;
		Background(video, game);
		video.DrawRect(Region(4, 4, 20, 10), Color(0, 0, 0, 128), true, BlitFlags::BLENDED);
		video.DrawRect(Region(6, 30, 30, 10), Color(255, 255, 255, 200), true, BlitFlags::HALFTRANS);
		video.DrawRect(Region(40, 4, 20, 20), Color(255, 0, 0, 255), false);
		video.DrawLine(Point(2, 46), Point(60, 26), Color(255, 255, 0, 255));
		video.DrawEllipse(Region(30, 20, 20, 12), Color(0, 255, 255, 255));
		VideoBufferPtr win = video.CreateBuffer(Region(10, 8, 40, 30), Video::BufferFormat::DISPLAY_ALPHA);
		video.PushDrawingBuffer(win);
		video.DrawRect(Region(0, 0, 40, 30), Color(20, 40, 80, 180), true);
		video.BlitSprite(RGBASprite(video, true), Point(4, 4), nullptr, BlitFlags::BLENDED);
		video.BlitSprite(PalettedSprite(video), Point(20, 12), nullptr, BlitFlags::BLENDED);
		video.SwapBuffers(0);
	}
}

TEST(Gfx2dDriver, PalettedSpritesMatchTheBlitters)
{
	Compare(PalNone, 0, "8-bit, no blending");
	Compare(PalBlend, 1, "8-bit, blended");
	Compare(PalHalf, 1, "8-bit, half transparent");
	Compare(PalAdd, 2, "8-bit, add");
	Compare(PalMod, 2, "8-bit, mod");
	Compare(PalMul, 2, "8-bit, mul");
	Compare(PalSrc, 2, "8-bit, src");
	Compare(PalDst, 2, "8-bit, dst");
	Compare(PalOneMinusDst, 2, "8-bit, one minus dst");
	Compare(PalGrey, 1, "8-bit, grey");
	Compare(PalSepia, 1, "8-bit, sepia");
	Compare(PalTint, 1, "8-bit, tinted");
}

TEST(Gfx2dDriver, TrueColourSpritesMatchTheBlitters)
{
	Compare(RgbaNone, 0, "RGBA, no blending");
	Compare(RgbaBlend, 1, "RGBA, blended");
	Compare(RgbaHalf, 1, "RGBA, half transparent");
	Compare(RgbaAdd, 2, "RGBA, add");
	Compare(RgbaMod, 2, "RGBA, mod");
	Compare(RgbaMul, 2, "RGBA, mul");
	Compare(RgbaOneMinusDst, 2, "RGBA, one minus dst");
	Compare(RgbaGrey, 1, "RGBA, grey");
	Compare(RgbaTint, 2, "RGBA, tinted");
}

TEST(Gfx2dDriver, StencilAndWindowsMatchTheBlitters)
{
	Compare(Stencil, 1, "wall stencil");
	Compare(Stencil, 1, "wall stencil, shaded in the module", false);
	Compare(Cursor, 1, "an unblended sprite with alpha in a buffer with alpha");
	Compare(Windows, 2, "primitives and a window");
	Compare(BlankGame, 0, "a cursor over a game buffer never drawn in");
	Compare(PartlyDrawnGame, 1, "translucent draws where the game buffer is empty");
}

// sprites behind walls: drawn by the host with masks where it has them, and shaded here (as
// images) otherwise or where a mask can't give the blitters' picture; the same picture either way
TEST(Gfx2dDriver, WallMasksMatchTheBlitters)
{
	Gfx2dRenderer::Stats masked;
	Gfx2dRenderer::Stats shaded;
	Compare(Walls, 2, "walls, masks", true, &masked);
	Compare(Walls, 2, "walls, no masks", false, &shaded);
	// two frames of 11 sprites behind walls: all but the faded MUL one masked; seven masks a
	// frame (the scene draws its stencils again each frame): dithered red, alpha, blue and the
	// object's own red, faded red, green and blue
	EXPECT_EQ(masked.maskedSprites, 20u);
	EXPECT_EQ(shaded.maskedSprites, 0u);
	EXPECT_LT(masked.imagePixels, shaded.imagePixels / 5);
	EXPECT_EQ(masked.maskUploads, 14u);
	EXPECT_EQ(masked.liveMasks, 14u);
}

// a mask is made again only when its stencil changes (the viewport moved)
TEST(Gfx2dDriver, WallMasksFollowTheStencil)
{
	TestHost host(true);
	FramebufferHost::Set(&host);
	{
		FBVideoDriver driver;
		Video& video = driver;
		ASSERT_EQ(video.CreateDisplay(ScreenSize, 32, false, "", false), GEM_OK);
		const Holder<Sprite2D> spr = PalettedSprite(video);
		const VideoBufferPtr stencil = video.CreateStencilBuffer(Region(Point(), ScreenSize));
		for (int frame = 0; frame < 6; ++frame) {
			if (frame == 0 || frame == 4) {
				stencil->Clear();
				video.PushDrawingBuffer(stencil);
				video.DrawRect(Region(10 + frame, 8, 20, 20), Color(0xff, 0, 0, 0), true);
				video.PopDrawingBuffer();
			}
			VideoBufferPtr game;
			Background(video, game);
			video.SetStencilBuffer(stencil);
			video.BlitGameSprite(spr, Point(12 + frame, 12), BlitFlags::BLENDED | BlitFlags::STENCIL_RED | BlitFlags::STENCIL_DITHER, Color());
			video.SetStencilBuffer(nullptr);
			video.SwapBuffers(0);
		}
		const Gfx2dRenderer::Stats& stats = driver.Renderer()->GetStats();
		EXPECT_EQ(host.failures, 0);
		EXPECT_EQ(stats.maskedSprites, 6u);
		EXPECT_EQ(stats.maskUploads, 2u);
	}
	FramebufferHost::Set(nullptr);
}

// many stencils (objects behind and in front of walls each have one): the host's mask textures
// stay few, reused or made again, and the picture right
TEST(Gfx2dDriver, WallMasksAreBounded)
{
	std::vector<uint32_t> frames[2];
	Gfx2dRenderer::Stats stats;
	for (int way = 0; way < 2; ++way) {
		TestHost host(way == 1);
		FramebufferHost::Set(&host);
		{
			FBVideoDriver driver;
			Video& video = driver;
			ASSERT_EQ(video.CreateDisplay(ScreenSize, 32, false, "", false), GEM_OK);
			const Holder<Sprite2D> spr = PalettedSprite(video);
			for (int frame = 0; frame < 3; ++frame) {
				VideoBufferPtr game;
				Background(video, game);
				std::vector<VideoBufferPtr> stencils;
				for (int i = 0; i < 30; ++i) {
					const Point at((i * 7) % 50, (i * 5) % 36);
					stencils.push_back(video.CreateStencilBuffer(Region(at, Size(13, 9))));
					video.PushDrawingBuffer(stencils.back());
					video.DrawRect(Region(0, 0, 3 + (i + frame) % 10, 9), Color(0xff, 0, 0, 0), true);
					video.PopDrawingBuffer();
					video.SetStencilBuffer(stencils.back());
					video.BlitGameSprite(spr, at, BlitFlags::BLENDED | BlitFlags::STENCIL_RED | ((i % 2) ? BlitFlags::STENCIL_DITHER : BlitFlags::NONE), Color());
				}
				video.SetStencilBuffer(nullptr);
				video.SwapBuffers(0);
			}
			frames[way] = way ? host.ref.Screen() : host.frame;
			EXPECT_EQ(host.failures, 0);
			if (way) stats = driver.Renderer()->GetStats();
		}
		FramebufferHost::Set(nullptr);
	}
	int worst = 0;
	for (size_t i = 0; i < frames[0].size(); ++i) {
		for (int c = 0; c < 3; ++c) {
			worst = std::max(worst, std::abs(int((frames[0][i] >> (8 * c)) & 0xFF) - int((frames[1][i] >> (8 * c)) & 0xFF)));
		}
	}
	EXPECT_LE(worst, 1);
	EXPECT_EQ(stats.maskedSprites, 90u);
	EXPECT_LE(stats.liveMasks, 16u);
	EXPECT_GT(stats.maskUploads, 16u);
}

// frames that change only part of the screen (a window's button), or nothing: the host's screen
// keeps the rest, as the software frame has it all
TEST(Gfx2dDriver, PartialFramesMatchTheBlitters)
{
	std::vector<uint32_t> frames[2];
	uint64_t unchanged = 0;
	uint64_t composed = 0;
	for (int way = 0; way < 2; ++way) {
		TestHost host(way == 1);
		FramebufferHost::Set(&host);
		{
			FBVideoDriver driver;
			Video& video = driver;
			ASSERT_EQ(video.CreateDisplay(ScreenSize, 32, false, "", false), GEM_OK);
			VideoBufferPtr game;
			const VideoBufferPtr win = video.CreateBuffer(Region(10, 8, 40, 30), Video::BufferFormat::DISPLAY_ALPHA);
			const Holder<Sprite2D> spr = PalettedSprite(video);
			for (int frame = 0; frame < 6; ++frame) {
				if (frame == 0) {
					Background(video, game);
				} else {
					video.PushDrawingBuffer(game);
				}
				video.PushDrawingBuffer(win);
				if (frame == 0) {
					video.DrawRect(Region(0, 0, 40, 30), Color(20, 40, 80, 180), true);
					video.BlitSprite(spr, Point(4, 4), nullptr, BlitFlags::BLENDED);
				} else if (frame == 2 || frame == 4) {
					// a button: its part cleared, drawn again elsewhere
					win->Clear(Region(18, 10, 16, 14));
					video.DrawRect(Region(18, 10, 16, 14), Color(200, 40, 80, 200), true);
					video.BlitSprite(spr, Point(18 + frame, 12), nullptr, BlitFlags::BLENDED);
				}
				video.SwapBuffers(0);
			}
			frames[way] = way ? host.ref.Screen() : host.frame;
			EXPECT_EQ(host.failures, 0);
			if (way) {
				unchanged = driver.Renderer()->GetStats().unchanged;
				composed = driver.Renderer()->GetStats().composedPixels;
			}
		}
		FramebufferHost::Set(nullptr);
	}
	ASSERT_EQ(frames[0].size(), frames[1].size());
	int worst = 0;
	for (size_t i = 0; i < frames[0].size(); ++i) {
		for (int c = 0; c < 3; ++c) {
			worst = std::max(worst, std::abs(int((frames[0][i] >> (8 * c)) & 0xFF) - int((frames[1][i] >> (8 * c)) & 0xFF)));
		}
	}
	EXPECT_LE(worst, 1);
	// frames 1, 3 and 5 sent nothing; 2 and 4 only the button's part
	EXPECT_EQ(unchanged, 3u);
	EXPECT_LT(composed, uint64_t(ScreenSize.w) * ScreenSize.h * 2);
}

// a menu whose only change is the cursor: frames that draw it again in the same place send
// nothing, a move or a draw that blends onto what the last frame left is sent
TEST(Gfx2dDriver, RepeatedFramesMatchTheBlitters)
{
	std::vector<uint32_t> frames[2];
	uint64_t unchanged = 0;
	for (int way = 0; way < 2; ++way) {
		TestHost host(way == 1);
		FramebufferHost::Set(&host);
		{
			FBVideoDriver driver;
			Video& video = driver;
			ASSERT_EQ(video.CreateDisplay(ScreenSize, 32, false, "", false), GEM_OK);
			VideoBufferPtr game;
			Background(video, game);
			const VideoBufferPtr hud = video.CreateBuffer(Region(Point(), ScreenSize), Video::BufferFormat::DISPLAY_ALPHA);
			const VideoBufferPtr glow = video.CreateBuffer(Region(40, 4, 20, 20), Video::BufferFormat::DISPLAY_ALPHA);
			const Holder<Sprite2D> spr = PalettedSprite(video);
			for (int frame = 0; frame < 8; ++frame) {
				if (frame) video.PushDrawingBuffer(game);
				if (frame >= 6) {
					// added onto itself each frame (never cleared): every frame differs
					video.PushDrawingBuffer(glow);
					video.BlitSprite(spr, Point(2, 2), nullptr, BlitFlags::ADD);
				}
				hud->Clear();
				video.PushDrawingBuffer(hud);
				video.BlitSprite(spr, Point(frame < 4 ? 20 : 26, 12));
				video.SwapBuffers(0);
			}
			frames[way] = way ? host.ref.Screen() : host.frame;
			EXPECT_EQ(host.failures, 0);
			if (way) unchanged = driver.Renderer()->GetStats().unchanged;
		}
		FramebufferHost::Set(nullptr);
	}
	ASSERT_EQ(frames[0].size(), frames[1].size());
	int worst = 0;
	for (size_t i = 0; i < frames[0].size(); ++i) {
		for (int c = 0; c < 3; ++c) {
			worst = std::max(worst, std::abs(int((frames[0][i] >> (8 * c)) & 0xFF) - int((frames[1][i] >> (8 * c)) & 0xFF)));
		}
	}
	EXPECT_LE(worst, 2);
	// frames 2 and 3 repeat frame 1 (0 drew the background too); 4 moves the cursor and 5 clears
	// where 4 drew it, so both are sent; 6 and 7 add onto the glow
	EXPECT_EQ(unchanged, 2u);
}

// the texture cache stays within its budget however many sprites come and go
TEST(Gfx2dDriver, TextureCacheIsBounded)
{
	TestHost host(true);
	host.maxTextures = 400; // the cache keeps 272 of them
	FramebufferHost::Set(&host);
	{
		FBVideoDriver driver;
		Video& video = driver;
		ASSERT_EQ(video.CreateDisplay(ScreenSize, 32, false, "", false), GEM_OK);
		ASSERT_NE(driver.Renderer(), nullptr);
		std::vector<Holder<Sprite2D>> keep;
		for (int frame = 0; frame < 40; ++frame) {
			VideoBufferPtr game;
			Background(video, game);
			// 100 new sprites a frame, half of them kept alive
			for (int i = 0; i < 100; ++i) {
				Holder<Sprite2D> spr = PalettedSprite(video);
				video.BlitGameSprite(spr, Point(i % 50, i % 30), BlitFlags::BLENDED, Color());
				if (i % 2) keep.push_back(spr);
			}
			video.SwapBuffers(0);
		}
		const Gfx2dRenderer::Stats& stats = driver.Renderer()->GetStats();
		EXPECT_EQ(host.failures, 0);
		// the kept sprites' textures went least recently used first; the others with their sprites
		EXPECT_LE(stats.liveTextures, 272u);
		EXPECT_GT(stats.evictions, 0u);
	}
	FramebufferHost::Set(nullptr);
}

}
