// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// HostInputMapper (fork/CLIENT.md, M5): device states in, the GUI's events out, as the SDL
// drivers make them; and the framebuffer driver's pixel helpers (plugins/FBVideo/Blitter.h).

#include "Palette.h"

#include "../../plugins/FBVideo/Blitter.h"
#include "GUI/EventMgr.h"
#include "Input/HostInput.h"

#include <gtest/gtest.h>
#include <vector>

namespace GemRB {

namespace {

	std::vector<Event> Feed(HostInputMapper& mapper, const HostInputState& state, tick_t now, bool textInput = false)
	{
		std::vector<Event> events;
		mapper.SetState(state);
		mapper.Dispatch(now, Size(640, 480), textInput, [&events](Event&& e) {
			events.push_back(std::move(e));
		});
		return events;
	}

	void Press(HostInputState& state, int usage, bool down)
	{
		if (down) {
			state.keys[size_t(usage) >> 3] |= uint8_t(1 << (usage & 7));
		} else {
			state.keys[size_t(usage) >> 3] &= uint8_t(~(1 << (usage & 7)));
		}
	}

}

TEST(HostInput, KeyTable)
{
	EXPECT_EQ(HostInputMapper::KeyForUsage(4, false), 'a');
	EXPECT_EQ(HostInputMapper::KeyForUsage(29, true), 'z');
	EXPECT_EQ(HostInputMapper::CharacterForUsage(4, true), 'A');
	EXPECT_EQ(HostInputMapper::CharacterForUsage(30, true), '!');
	EXPECT_EQ(HostInputMapper::CharacterForUsage(39, false), '0');
	EXPECT_EQ(HostInputMapper::KeyForUsage(40, false), GEM_RETURN);
	EXPECT_EQ(HostInputMapper::KeyForUsage(41, false), GEM_ESCAPE);
	EXPECT_EQ(HostInputMapper::KeyForUsage(42, false), GEM_BACKSP);
	EXPECT_EQ(HostInputMapper::KeyForUsage(58, false), GEM_FUNCTIONX(1));
	EXPECT_EQ(HostInputMapper::KeyForUsage(69, false), GEM_FUNCTIONX(12));
	EXPECT_EQ(HostInputMapper::KeyForUsage(79, false), GEM_RIGHT);
	EXPECT_EQ(HostInputMapper::KeyForUsage(82, false), GEM_UP);
	EXPECT_EQ(HostInputMapper::KeyForUsage(226, false), GEM_ALT);
	// nothing for unknown usages, and none out of range
	EXPECT_EQ(HostInputMapper::KeyForUsage(0, false), 0);
	EXPECT_EQ(HostInputMapper::KeyForUsage(255, false), 0);
	EXPECT_EQ(HostInputMapper::KeyForUsage(-1, false), 0);
	EXPECT_EQ(HostInputMapper::KeyForUsage(100000, false), 0);
}

TEST(HostInput, PointerMotionAndButtons)
{
	HostInputMapper mapper;
	HostInputState state;
	state.pointer = true;
	state.position = Point(100, 50);
	std::vector<Event> events = Feed(mapper, state, 1000);
	ASSERT_EQ(events.size(), 1u);
	EXPECT_EQ(events[0].type, Event::MouseMove);
	EXPECT_EQ(events[0].mouse.Pos(), Point(100, 50));

	// the same state again: nothing
	EXPECT_TRUE(Feed(mapper, state, 1010).empty());

	// left down (action), then right down (menu), then both up
	state.mouseButtons = 1;
	events = Feed(mapper, state, 1020);
	ASSERT_EQ(events.size(), 1u);
	EXPECT_EQ(events[0].type, Event::MouseDown);
	EXPECT_EQ(events[0].mouse.button, GEM_MB_ACTION);
	state.mouseButtons = 3;
	events = Feed(mapper, state, 1030);
	ASSERT_EQ(events.size(), 1u);
	EXPECT_EQ(events[0].mouse.button, GEM_MB_MENU);
	state.mouseButtons = 0;
	events = Feed(mapper, state, 1040);
	ASSERT_EQ(events.size(), 2u);
	EXPECT_EQ(events[0].type, Event::MouseUp);
	EXPECT_EQ(events[1].type, Event::MouseUp);

	// positions off screen are clamped to it
	state.position = Point(5000, -20);
	events = Feed(mapper, state, 1050);
	ASSERT_EQ(events.size(), 1u);
	EXPECT_EQ(events[0].mouse.Pos(), Point(639, 0));

	// the wheel: one scroll event per state
	state.wheel = 2;
	events = Feed(mapper, state, 1060);
	ASSERT_EQ(events.size(), 1u);
	EXPECT_EQ(events[0].type, Event::MouseScroll);
	EXPECT_EQ(events[0].mouse.deltaY, 2);
}

TEST(HostInput, KeysTextAndRepeat)
{
	HostInputMapper mapper;
	HostInputState state;
	state.keyboard = true;
	Press(state, 4, true); // a
	std::vector<Event> events = Feed(mapper, state, 1000);
	ASSERT_EQ(events.size(), 1u);
	EXPECT_EQ(events[0].type, Event::KeyDown);
	EXPECT_EQ(events[0].keyboard.keycode, 'a');

	// held: repeats after 500 ms, then every 50 ms
	EXPECT_TRUE(Feed(mapper, state, 1400).empty());
	EXPECT_EQ(Feed(mapper, state, 1500).size(), 1u);
	EXPECT_TRUE(Feed(mapper, state, 1520).empty());
	EXPECT_EQ(Feed(mapper, state, 1550).size(), 1u);

	Press(state, 4, false);
	events = Feed(mapper, state, 1560);
	ASSERT_EQ(events.size(), 1u);
	EXPECT_EQ(events[0].type, Event::KeyUp);

	// in a text field a printable key is text only; with shift held, text and the key
	Press(state, 5, true); // b
	events = Feed(mapper, state, 2000, true);
	ASSERT_EQ(events.size(), 1u);
	EXPECT_EQ(events[0].type, Event::TextInput);
	EXPECT_EQ(events[0].text.text, u"b");
	Press(state, 5, false);
	Feed(mapper, state, 2010, true);
	Press(state, 225, true); // shift
	events = Feed(mapper, state, 2020, true);
	ASSERT_EQ(events.size(), 0u); // shift has no GemRB key of its own
	Press(state, 5, true);
	events = Feed(mapper, state, 2030, true);
	ASSERT_EQ(events.size(), 2u);
	EXPECT_EQ(events[0].type, Event::TextInput);
	EXPECT_EQ(events[0].text.text, u"B");
	EXPECT_EQ(events[1].type, Event::KeyDown);
	EXPECT_EQ(events[1].mod, GEM_MOD_SHIFT);

	// a keyboard going away releases its keys
	HostInputState gone;
	events = Feed(mapper, gone, 2040, true);
	ASSERT_EQ(events.size(), 1u);
	EXPECT_EQ(events[0].type, Event::KeyUp);
}

TEST(FBBlitter, BlendOver)
{
	const uint32_t red = Pack(Color(255, 0, 0, 255));
	const uint32_t blue = Pack(Color(0, 0, 255, 255));
	EXPECT_EQ(BlendOver(red, blue, 255), red);
	EXPECT_EQ(BlendOver(red, blue, 0), blue);
	const Color half = Unpack(BlendOver(red, blue, 128));
	EXPECT_EQ(half.r, 128);
	EXPECT_EQ(half.g, 0);
	EXPECT_EQ(half.b, 127);
	EXPECT_EQ(half.a, 255);
	// over a transparent destination the alpha is the source's
	EXPECT_EQ(Unpack(BlendOver(red, 0, 128)).a, 128);
	for (uint32_t x = 0; x <= 255 * 255; x += 97) {
		EXPECT_EQ(Div255(x), (x + 127) / 255) << x;
	}
}

TEST(FBBlitter, PalettedBlitClipsAndKeys)
{
	// a 4x2 sprite: index 0 is the colour key, 1 red, 2 half-transparent green
	const uint8_t sprite[8] = { 0, 1, 1, 2, 1, 0, 2, 1 };
	uint32_t lut[256] = {};
	lut[1] = Pack(Color(255, 0, 0, 255));
	lut[2] = Pack(Color(0, 255, 0, 128));
	std::vector<uint32_t> frame(8 * 4, Pack(Color(0, 0, 255, 255)));
	const Surface dst { frame.data(), 8, 4, 8 };
	SpriteSource src;
	src.pixels8 = sprite;
	src.lut = lut;
	src.pitch = 4;
	src.w = 4;
	src.h = 2;
	src.rect = Region(0, 0, 4, 2);
	BlitState st;
	st.flags = BlitFlags::BLENDED;
	// drawn at (6, 3): only the top-left 2x1 part is on the surface
	const Region dstRect(6, 3, 4, 2);
	Region target = dstRect.Intersect(Region(0, 0, 8, 4));
	Blit(dst, target, dstRect, src, st, Color());
	EXPECT_EQ(frame[3 * 8 + 6], Pack(Color(0, 0, 255, 255))); // key: untouched
	EXPECT_EQ(frame[3 * 8 + 7], lut[1]);
	// mirrored: the row reads backwards
	st.flags |= BlitFlags::MIRRORX;
	const Region at(0, 0, 4, 2);
	Blit(dst, at, at, src, st, Color());
	const Color blended = Unpack(frame[0]);
	EXPECT_EQ(blended.g, 128);
	EXPECT_EQ(blended.b, 127);
	EXPECT_EQ(frame[1], lut[1]);
	EXPECT_EQ(frame[3], Pack(Color(0, 0, 255, 255)));
	// nothing outside the surface, whatever the request
	Blit(dst, Region(-1, 0, 4, 2), Region(-1, 0, 4, 2), src, st, Color());
	Blit(dst, Region(7, 3, 4, 2), Region(7, 3, 4, 2), src, st, Color());
}

TEST(FBBlitter, VectorRowsMatchScalar)
{
	// random pixels with many fully transparent and fully opaque ones, at every row length and
	// offset: the four-pixel paths give the scalar loops' result bit for bit
	uint32_t seed = 12345;
	auto next = [&seed]() {
		seed = seed * 1103515245 + 12345;
		return seed;
	};
	auto pixel = [&next]() {
		uint32_t p = next() ^ (next() << 16);
		const uint32_t pick = next() % 4;
		if (pick == 0) p &= 0x00FFFFFF;
		if (pick == 1) p |= 0xFF000000;
		return p;
	};
	for (int n = 0; n < 40; ++n) {
		std::vector<uint32_t> in(size_t(n) + 3);
		std::vector<uint32_t> base(size_t(n) + 3);
		for (auto& p : in) p = pixel();
		for (auto& p : base) p = pixel();

		// BlitRGBA's blended row
		std::vector<uint32_t> got = base;
		std::vector<uint32_t> want = base;
		BlendRow(got.data() + 1, in.data() + 2, n);
		for (int i = 0; i < n; ++i) {
			const uint32_t s = in[size_t(i) + 2];
			const uint32_t a = s >> 24;
			if (a == 255) {
				want[size_t(i) + 1] = s;
			} else if (a) {
				want[size_t(i) + 1] = BlendOver(s, want[size_t(i) + 1], a);
			}
		}
		EXPECT_EQ(got, want) << n;

		// composition of a buffer with alpha, and of an opaque one
		const Surface from { in.data(), n + 3, 1, n + 3 };
		got = base;
		want = base;
		const Surface out { got.data(), n + 3, 1, n + 3 };
		ComposeBlended(out, from, Point(), Region(0, 0, n + 3, 1));
		for (size_t i = 0; i < in.size(); ++i) {
			const uint32_t a = in[i] >> 24;
			if (a == 255) {
				want[i] = in[i];
			} else if (a) {
				want[i] = BlendOver(in[i], want[i], a) | 0xFF000000;
			}
		}
		EXPECT_EQ(got, want) << n;
		ComposeOpaque(out, from, Point());
		for (size_t i = 0; i < in.size(); ++i) {
			EXPECT_EQ(got[i], in[i] | 0xFF000000);
		}

		// a blended fill
		const Color c = Unpack(pixel());
		got = base;
		want = base;
		FillShaded(Surface { got.data(), n + 3, 1, n + 3 }, Region(1, 0, n, 1), c, Shade::Blend);
		for (int i = 1; i <= n; ++i) {
			want[size_t(i)] = BlendOver(Pack(c), want[size_t(i)], c.a);
		}
		EXPECT_EQ(got, want) << n;
	}
}

TEST(FBBlitter, OpaqueColourTableCopies)
{
	// a colour table without transparent entries takes the straight loop: same pixels
	uint32_t lut[256];
	for (uint32_t i = 0; i < 256; ++i) {
		lut[i] = 0xFF000000 | (i * 0x010203);
	}
	uint8_t sprite[64];
	for (uint8_t i = 0; i < 64; ++i) {
		sprite[i] = uint8_t(i * 37);
	}
	SpriteSource src;
	src.pixels8 = sprite;
	src.lut = lut;
	src.pitch = 8;
	src.w = 8;
	src.h = 8;
	src.rect = Region(0, 0, 8, 8);
	BlitState st;
	st.flags = BlitFlags::BLENDED;
	for (int mirror = 0; mirror < 2; ++mirror) {
		std::vector<uint32_t> fast(100, 7);
		std::vector<uint32_t> slow(100, 7);
		st.flags = mirror ? (BlitFlags::BLENDED | BlitFlags::MIRRORY) : BlitFlags::BLENDED;
		const Region dstRect(-2, 3, 8, 8);
		const Region target = dstRect.Intersect(Region(0, 0, 10, 10));
		src.lutOpaque = true;
		Blit(Surface { fast.data(), 10, 10, 10 }, target, dstRect, src, st, Color());
		src.lutOpaque = false;
		Blit(Surface { slow.data(), 10, 10, 10 }, target, dstRect, src, st, Color());
		EXPECT_EQ(fast, slow);
	}
}

TEST(FBBlitter, HalfTransparentPalettedMatchesGeneric)
{
	// the fog's half-transparent blits take their own loop: the generic loop's pixels
	uint32_t lut[256];
	uint32_t seed = 99;
	for (uint32_t& c : lut) {
		seed = seed * 1103515245 + 12345;
		c = seed ^ (seed << 13);
	}
	lut[0] = 0; // the colour key
	lut[1] |= 0xFF000000;
	uint8_t sprite[7 * 5];
	for (uint8_t i = 0; i < sizeof(sprite); ++i) {
		sprite[i] = uint8_t(i * 53);
	}
	SpriteSource src;
	src.pixels8 = sprite;
	src.lut = lut;
	src.pitch = 7;
	src.w = 7;
	src.h = 5;
	src.rect = Region(0, 0, 7, 5);
	for (int mirror = 0; mirror < 4; ++mirror) {
		BlitState st;
		st.flags = BlitFlags::BLENDED | BlitFlags::HALFTRANS;
		if (mirror & 1) st.flags |= BlitFlags::MIRRORX;
		if (mirror & 2) st.flags |= BlitFlags::MIRRORY;
		std::vector<uint32_t> fast(64, 0x80402010);
		std::vector<uint32_t> slow = fast;
		const Region dstRect(3, -1, 7, 5);
		const Region target = dstRect.Intersect(Region(0, 0, 8, 8));
		Blit(Surface { fast.data(), 8, 8, 8 }, target, dstRect, src, st, Color());
		BlitGenericFor<true>(Mode::Blend, Surface { slow.data(), 8, 8, 8 }, target, dstRect, src, st, Color(), 127, false);
		EXPECT_EQ(fast, slow) << mirror;
	}
}

// the SDL drivers' ShadePalette (plugins/SDLVideo/SDLSurfaceSprite2D.cpp), transcribed: the
// reference the framebuffer driver's colour tables are checked against
static void ReferenceShade(const Palette& pal, BlitFlags flags, const Color& tint, Color* out)
{
	for (size_t i = 0; i < 256; ++i) {
		Color c = pal.GetColorAt(i);
		if (flags & BlitFlags::COLOR_MOD) ShaderTint(tint, c);
		if (flags & BlitFlags::ALPHA_MOD) c.a = tint.a;
		if (flags & BlitFlags::GREY) {
			ShaderGreyscale(c);
		} else if (flags & BlitFlags::SEPIA) {
			ShaderSepia(c);
		}
		out[i] = c;
	}
}

TEST(FBBlitter, ShadedPaletteMatchesTheSDLDriver)
{
	// an actor's palette: key 0, the shadow at half alpha, gradients, a few EE alpha entries
	Palette::Colors colors;
	uint32_t seed = 7;
	for (size_t i = 0; i < colors.size(); ++i) {
		seed = seed * 1103515245 + 12345;
		colors[i] = Color(uint8_t(seed >> 8), uint8_t(seed >> 16), uint8_t(seed >> 24), i % 37 == 5 ? uint8_t(seed) | 1 : 255);
	}
	colors[0] = Color(0, 255, 0, 255);
	colors[1] = Color(0, 0, 0, 128);
	const Palette pal(colors.cbegin(), colors.cend());
	const Color tints[] = { Color(255, 255, 255, 255), Color(128, 96, 200, 255), Color(255, 255, 255, 96), Color(30, 60, 90, 160) };
	const BlitFlags shades[] = { BlitFlags::NONE, BlitFlags::COLOR_MOD, BlitFlags::COLOR_MOD | BlitFlags::ALPHA_MOD, BlitFlags::GREY,
				     BlitFlags::SEPIA | BlitFlags::COLOR_MOD, BlitFlags::GREY | BlitFlags::SEPIA | BlitFlags::ALPHA_MOD };
	// a 16x16 sprite of every index over a striped background, blended as the game blits actors
	uint8_t sprite[256];
	for (int i = 0; i < 256; ++i) {
		sprite[i] = uint8_t(i);
	}
	for (const Color& tint : tints) {
		for (BlitFlags shade : shades) {
			uint32_t lut[256];
			BuildColors(pal, shade, tint, 0, lut);
			Color ref[256];
			ReferenceShade(pal, shade, tint, ref);
			EXPECT_EQ(lut[0], 0u);
			for (int i = 1; i < 256; ++i) {
				EXPECT_EQ(lut[i], Pack(ref[i])) << i << " flags " << uint32_t(shade);
			}

			SpriteSource src;
			src.pixels8 = sprite;
			src.lut = lut;
			src.pitch = 16;
			src.w = 16;
			src.h = 16;
			src.rect = Region(0, 0, 16, 16);
			BlitState st;
			st.flags = BlitFlags::BLENDED | shade;
			std::vector<uint32_t> frame(256);
			for (size_t i = 0; i < frame.size(); ++i) {
				frame[i] = i & 16 ? 0xFF102030 : 0xFFC0B0A0;
			}
			const std::vector<uint32_t> background = frame;
			const Region all(0, 0, 16, 16);
			Blit(Surface { frame.data(), 16, 16, 16 }, all, all, src, st, tint);
			for (int i = 0; i < 256; ++i) {
				// SDL: the key untouched, everything else blended with its alpha
				const uint32_t want = i == 0 ? background[i] : BlendOver(Pack(ref[i]), background[i], ref[i].a);
				EXPECT_EQ(frame[size_t(i)], want) << i << " flags " << uint32_t(shade);
			}
		}
	}
}
}
