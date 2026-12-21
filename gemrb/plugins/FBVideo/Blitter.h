// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The framebuffer driver's pixel work (FBVideo.cpp): RGBA8 surfaces (bytes R, G, B, A, i.e.
// 0xAABBGGRR words on the little-endian targets GemRB builds for), sprite blits with the
// BlitFlags, primitives and the composition of the drawing buffers into the frame.
//
// The common cases have their own loops: 8-bit sprites through a colour table without per-pixel
// effects (actors, GUI images, area tiles), opaque RGBA8 rows (copies) and alpha blending. Other
// combinations (stencils, tints of RGBA8 sprites, the special blend modes) share one generic
// loop per blend mode. Blending works on two colour channels at once in a 32-bit word.

#ifndef FBVIDEO_BLITTER_H
#define FBVIDEO_BLITTER_H

#include "globals.h"

#include "Palette.h"
#include "Region.h"
#include "Sprite2D.h"

#include "Video/Pixels.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
	#error "the framebuffer driver assumes a little-endian target"
#endif

namespace GemRB {

struct Surface {
	uint32_t* pixels = nullptr;
	int w = 0;
	int h = 0;
	int pitch = 0; // in pixels
};

struct SpriteSource {
	const uint8_t* pixels8 = nullptr; // 8-bit sprites (with lut)
	const uint32_t* pixels32 = nullptr; // RGBA8 sprites and buffers
	const uint32_t* lut = nullptr; // the 8-bit sprite's colours; alpha 0: not drawn (colour key)
	bool lutOpaque = false; // every colour in lut has alpha 255
	int pitch = 0; // in pixels
	int w = 0;
	int h = 0;
	Region rect; // the part of the sprite to draw
	bool opaque = false; // RGBA8 without any alpha below 255
};

struct BlitState {
	BlitFlags flags = BlitFlags::NONE;
	Surface stencil;
	Point stencilOrigin;
	uint8_t stencilShift = 24;
	bool dither = false;
	// which buffer the stencil is and what it held (FBBuffer::id, FBBuffer::version): the gfx2d
	// renderer's masks are copies of it, made again only when it changes
	uint32_t stencilId = 0;
	uint64_t stencilVersion = 0;
};

enum class Shade : uint8_t {
	None, // replace
	Blend, // alpha blend with the colour's alpha
	Half, // alpha blend with half the colour's alpha
	Tint // multiply the destination by the colour
};

inline uint32_t Pack(const Color& c)
{
	return uint32_t(c.r) | (uint32_t(c.g) << 8) | (uint32_t(c.b) << 16) | (uint32_t(c.a) << 24);
}

inline Color Unpack(uint32_t p)
{
	return Color(uint8_t(p), uint8_t(p >> 8), uint8_t(p >> 16), uint8_t(p >> 24));
}

// x / 255, rounded, for two 16-bit lanes holding at most 255 * 255
inline uint32_t Div255Lanes(uint32_t x)
{
	x += 0x00800080;
	return ((x + ((x >> 8) & 0x00FF00FF)) >> 8) & 0x00FF00FF;
}

inline uint32_t Div255(uint32_t x)
{
	x += 128;
	return (x + (x >> 8)) >> 8;
}

/** s over d with alpha a (0..255): colour channels and alpha (a + d.a * (1 - a)). */
inline uint32_t BlendOver(uint32_t s, uint32_t d, uint32_t a)
{
	s |= 0xFF000000; // the source's alpha counts as a
	const uint32_t ia = 255 - a;
	const uint32_t rb = Div255Lanes((s & 0x00FF00FF) * a + (d & 0x00FF00FF) * ia);
	const uint32_t ga = Div255Lanes(((s >> 8) & 0x00FF00FF) * a + ((d >> 8) & 0x00FF00FF) * ia);
	return rb | (ga << 8);
}

// Four pixels at a time: the same arithmetic as BlendOver on 32-bit lanes, as GCC and Clang vector
// extensions (SSE2 natively, simd128 in wasm with -msimd128, plain code elsewhere). Every lane gives
// exactly what the scalar code gives.
typedef uint32_t U32x4 __attribute__((vector_size(16)));

inline U32x4 Load4(const uint32_t* p)
{
	U32x4 v;
	memcpy(&v, p, sizeof(v));
	return v;
}

inline void Store4(uint32_t* p, const U32x4& v)
{
	memcpy(p, &v, sizeof(v));
}

inline U32x4 Div255Lanes4(U32x4 x)
{
	x += 0x00800080;
	return ((x + ((x >> 8) & 0x00FF00FF)) >> 8) & 0x00FF00FF;
}

/** BlendOver of four pixels, each with its own alpha (0..255) in a's lanes. With a = 255 the result
 * is s, with a = 0 it is d (alpha included), as the blitters' branches give. */
inline U32x4 BlendOver4(U32x4 s, const U32x4& d, const U32x4& a)
{
	s |= 0xFF000000;
	const U32x4 ia = 255 - a;
	const U32x4 rb = Div255Lanes4((s & 0x00FF00FF) * a + (d & 0x00FF00FF) * ia);
	const U32x4 ga = Div255Lanes4(((s >> 8) & 0x00FF00FF) * a + ((d >> 8) & 0x00FF00FF) * ia);
	return rb | (ga << 8);
}

/** out = in over out (RGBA8 with alpha), n pixels: BlitRGBA's blended row. */
inline void BlendRow(uint32_t* out, const uint32_t* in, int n)
{
	int i = 0;
	for (; i + 4 <= n; i += 4) {
		const uint32_t all = in[i] & in[i + 1] & in[i + 2] & in[i + 3];
		const uint32_t any = in[i] | in[i + 1] | in[i + 2] | in[i + 3];
		if ((all >> 24) == 255) {
			memcpy(out + i, in + i, 16);
		} else if (any >> 24) {
			const U32x4 s = Load4(in + i);
			Store4(out + i, BlendOver4(s, Load4(out + i), s >> 24));
		}
	}
	for (; i < n; ++i) {
		const uint32_t s = in[i];
		const uint32_t a = s >> 24;
		if (a == 255) {
			out[i] = s;
		} else if (a) {
			out[i] = BlendOver(s, out[i], a);
		}
	}
}

inline uint8_t Sat(uint32_t v)
{
	return uint8_t(v > 255 ? 255 : v);
}

enum class Mode : uint8_t {
	None,
	Blend,
	Add,
	Mod,
	Mul,
	Src,
	Dst,
	OneMinusDst
};

inline Mode BlendModeOf(BlitFlags flags)
{
	// the SDL 2 driver's order (SetTextureBlendMode)
	if (flags & BlitFlags::ADD) return Mode::Add;
	if (flags & BlitFlags::MOD) return Mode::Mod;
	if (flags & BlitFlags::MUL) return Mode::Mul;
	if (flags & BlitFlags::SRC) return Mode::Src;
	if (flags & BlitFlags::ONE_MINUS_DST) return Mode::OneMinusDst;
	if (flags & BlitFlags::DST) return Mode::Dst;
	if (flags & (BlitFlags::BLENDED | BlitFlags::HALFTRANS)) return Mode::Blend;
	return Mode::None;
}

template<Mode M>
inline uint32_t BlendPixel(uint32_t s, uint32_t d, uint32_t a)
{
	switch (M) {
		case Mode::None:
			return s;
		case Mode::Blend:
			return BlendOver(s, d, a);
		case Mode::Add:
			{
				// dstRGB = srcRGB * srcA + dstRGB
				const Color c = Unpack(s);
				Color dc = Unpack(d);
				dc.r = Sat(dc.r + Div255(c.r * a));
				dc.g = Sat(dc.g + Div255(c.g * a));
				dc.b = Sat(dc.b + Div255(c.b * a));
				return Pack(dc);
			}
		case Mode::Mod:
			{
				// dstRGB = srcRGB * dstRGB
				const Color c = Unpack(s);
				Color dc = Unpack(d);
				dc.r = uint8_t(Div255(c.r * dc.r));
				dc.g = uint8_t(Div255(c.g * dc.g));
				dc.b = uint8_t(Div255(c.b * dc.b));
				return Pack(dc);
			}
		case Mode::Mul:
			{
				// dstRGB = srcRGB * dstRGB + dstRGB * (1 - srcA)
				const Color c = Unpack(s);
				Color dc = Unpack(d);
				dc.r = Sat(Div255(c.r * dc.r) + Div255(dc.r * (255 - a)));
				dc.g = Sat(Div255(c.g * dc.g) + Div255(dc.g * (255 - a)));
				dc.b = Sat(Div255(c.b * dc.b) + Div255(dc.b * (255 - a)));
				return Pack(dc);
			}
		case Mode::Src:
			{
				Color c = Unpack(s);
				c.a = uint8_t(a);
				Color dc = Unpack(d);
				ShaderSrc(c, dc);
				return Pack(dc);
			}
		case Mode::Dst:
			{
				Color c = Unpack(s);
				c.a = uint8_t(a);
				Color dc = Unpack(d);
				ShaderDst(c, dc);
				return Pack(dc);
			}
		case Mode::OneMinusDst:
			{
				Color c = Unpack(s);
				c.a = uint8_t(a);
				Color dc = Unpack(d);
				ShaderOneMinusDst(c, dc);
				return Pack(dc);
			}
	}
	return s;
}

/** The colour table of an 8-bit sprite under the effects in shade (as the SDL drivers shade
 * palettes); bit 30 of shade: entry 0 black (the special blend modes ignore the colour key). */
inline void BuildColors(const Palette& pal, BlitFlags shade, const Color& tint, int key, uint32_t* lut)
{
	const bool blackZero = uint32_t(shade) & 0x40000000;
	for (int i = 0; i < 256; ++i) {
		Color c = pal.GetColorAt(size_t(i));
		if (i == 0 && blackZero) c = Color(0, 0, 0, 0xff);
		if (i == key) {
			lut[i] = 0;
			continue;
		}
		if (shade & BlitFlags::COLOR_MOD) ShaderTint(tint, c);
		if (shade & BlitFlags::ALPHA_MOD) c.a = tint.a;
		if (shade & BlitFlags::GREY) {
			ShaderGreyscale(c);
		} else if (shade & BlitFlags::SEPIA) {
			ShaderSepia(c);
		}
		lut[i] = Pack(c);
	}
}

// the generic loop: any blend mode, stencil, per-pixel tint and alpha of RGBA8 sprites
template<Mode M, bool PAL>
void BlitGeneric(const Surface& dst, const Region& target, const Region& dstRect, const SpriteSource& src, const BlitState& st,
		 const Color& tint, uint32_t globalAlpha, bool shade32)
{
	const bool mirrorX = st.flags & BlitFlags::MIRRORX;
	const bool mirrorY = st.flags & BlitFlags::MIRRORY;
	const bool stencil = (st.flags & BlitFlags::STENCIL_MASK) && st.stencil.pixels;
	const bool colorMod = st.flags & BlitFlags::COLOR_MOD;
	const bool grey = st.flags & BlitFlags::GREY;
	const bool sepia = !grey && (st.flags & BlitFlags::SEPIA);
	for (int y = target.y; y < target.y + target.h; ++y) {
		const int dy = y - dstRect.y;
		const int v = src.rect.y + (mirrorY ? src.rect.h - 1 - dy : dy);
		uint32_t* out = dst.pixels + size_t(y) * size_t(dst.pitch);
		const int sy = y - st.stencilOrigin.y;
		const uint32_t* stencilRow = stencil && sy >= 0 && sy < st.stencil.h ? st.stencil.pixels + size_t(sy) * size_t(st.stencil.pitch) : nullptr;
		for (int x = target.x; x < target.x + target.w; ++x) {
			const int dx = x - dstRect.x;
			const int u = src.rect.x + (mirrorX ? src.rect.w - 1 - dx : dx);
			uint32_t s;
			if (PAL) {
				s = src.lut[src.pixels8[size_t(v) * size_t(src.pitch) + size_t(u)]];
				if ((s >> 24) == 0) continue; // the colour key
			} else {
				s = src.pixels32[size_t(v) * size_t(src.pitch) + size_t(u)];
				if (shade32) {
					Color c = Unpack(s);
					if (colorMod) {
						c.r = uint8_t(Div255(c.r * tint.r));
						c.g = uint8_t(Div255(c.g * tint.g));
						c.b = uint8_t(Div255(c.b * tint.b));
					}
					if (grey) {
						ShaderGreyscale(c);
					} else if (sepia) {
						ShaderSepia(c);
					}
					s = Pack(c);
				}
			}
			uint32_t a = s >> 24;
			if (globalAlpha != 255) a = Div255(a * globalAlpha);
			if (stencil) {
				uint32_t sv = 0;
				const int sx = x - st.stencilOrigin.x;
				if (stencilRow && sx >= 0 && sx < st.stencil.w) sv = (stencilRow[sx] >> st.stencilShift) & 0xFF;
				if (sv) {
					if (st.dither) {
						if (((x + y) & 1) == 0) a = 0;
					} else {
						a = Div255(a * (255 - sv));
					}
				}
			}
			if (M != Mode::None && a == 0) continue;
			out[x] = BlendPixel<M>(s, out[x], a);
		}
	}
}

template<bool PAL>
void BlitGenericFor(Mode m, const Surface& dst, const Region& target, const Region& dstRect, const SpriteSource& src, const BlitState& st,
		    const Color& tint, uint32_t globalAlpha, bool shade32)
{
	switch (m) {
		case Mode::None:
			return BlitGeneric<Mode::None, PAL>(dst, target, dstRect, src, st, tint, globalAlpha, shade32);
		case Mode::Blend:
			return BlitGeneric<Mode::Blend, PAL>(dst, target, dstRect, src, st, tint, globalAlpha, shade32);
		case Mode::Add:
			return BlitGeneric<Mode::Add, PAL>(dst, target, dstRect, src, st, tint, globalAlpha, shade32);
		case Mode::Mod:
			return BlitGeneric<Mode::Mod, PAL>(dst, target, dstRect, src, st, tint, globalAlpha, shade32);
		case Mode::Mul:
			return BlitGeneric<Mode::Mul, PAL>(dst, target, dstRect, src, st, tint, globalAlpha, shade32);
		case Mode::Src:
			return BlitGeneric<Mode::Src, PAL>(dst, target, dstRect, src, st, tint, globalAlpha, shade32);
		case Mode::Dst:
			return BlitGeneric<Mode::Dst, PAL>(dst, target, dstRect, src, st, tint, globalAlpha, shade32);
		case Mode::OneMinusDst:
			return BlitGeneric<Mode::OneMinusDst, PAL>(dst, target, dstRect, src, st, tint, globalAlpha, shade32);
	}
}

// 8-bit sprite, colour table, no stencil, full alpha: the most common blit
template<bool BLEND, bool MIRROR>
void BlitPaletted(const Surface& dst, const Region& target, const Region& dstRect, const SpriteSource& src, bool mirrorY)
{
	for (int y = target.y; y < target.y + target.h; ++y) {
		const int dy = y - dstRect.y;
		const int v = src.rect.y + (mirrorY ? src.rect.h - 1 - dy : dy);
		const int dx0 = target.x - dstRect.x;
		const uint8_t* in = src.pixels8 + size_t(v) * size_t(src.pitch) + size_t(src.rect.x);
		uint32_t* out = dst.pixels + size_t(y) * size_t(dst.pitch) + size_t(target.x);
		const uint32_t* lut = src.lut;
		if (src.lutOpaque && !MIRROR) {
			// every colour at alpha 255 (area tiles): what the loop below stores, without the tests
			in += dx0;
			int i = 0;
			for (; i + 4 <= target.w; i += 4) {
				const uint32_t p0 = lut[in[i]];
				const uint32_t p1 = lut[in[i + 1]];
				const uint32_t p2 = lut[in[i + 2]];
				const uint32_t p3 = lut[in[i + 3]];
				out[i] = p0;
				out[i + 1] = p1;
				out[i + 2] = p2;
				out[i + 3] = p3;
			}
			for (; i < target.w; ++i) {
				out[i] = lut[in[i]];
			}
			continue;
		}
		if (MIRROR) {
			in += src.rect.w - 1 - dx0;
			for (int i = 0; i < target.w; ++i) {
				const uint32_t s = lut[in[-i]];
				const uint32_t a = s >> 24;
				if (a == 255 || (!BLEND && a)) {
					out[i] = s;
				} else if (a) {
					out[i] = BlendOver(s, out[i], a);
				}
			}
		} else {
			in += dx0;
			for (int i = 0; i < target.w; ++i) {
				const uint32_t s = lut[in[i]];
				const uint32_t a = s >> 24;
				if (a == 255 || (!BLEND && a)) {
					out[i] = s;
				} else if (a) {
					out[i] = BlendOver(s, out[i], a);
				}
			}
		}
	}
}

// 8-bit sprite blended at a global alpha (HALFTRANS: the fog of war's shroud), no stencil: what the
// generic loop does for this case
template<bool MIRROR>
void BlitPalettedAlpha(const Surface& dst, const Region& target, const Region& dstRect, const SpriteSource& src, bool mirrorY, uint32_t globalAlpha)
{
	for (int y = target.y; y < target.y + target.h; ++y) {
		const int dy = y - dstRect.y;
		const int v = src.rect.y + (mirrorY ? src.rect.h - 1 - dy : dy);
		const int dx0 = target.x - dstRect.x;
		const uint8_t* in = src.pixels8 + size_t(v) * size_t(src.pitch) + size_t(src.rect.x);
		uint32_t* out = dst.pixels + size_t(y) * size_t(dst.pitch) + size_t(target.x);
		in += MIRROR ? src.rect.w - 1 - dx0 : dx0;
		for (int i = 0; i < target.w; ++i) {
			const uint32_t s = src.lut[MIRROR ? in[-i] : in[i]];
			uint32_t a = s >> 24;
			if (a == 0) continue; // the colour key
			a = Div255(a * globalAlpha);
			if (a == 0) continue;
			out[i] = BlendOver(s, out[i], a);
		}
	}
}

// RGBA8, no effects: copies for opaque sources, alpha blending otherwise
template<bool BLEND>
void BlitRGBA(const Surface& dst, const Region& target, const Region& dstRect, const SpriteSource& src, bool mirrorX, bool mirrorY)
{
	for (int y = target.y; y < target.y + target.h; ++y) {
		const int dy = y - dstRect.y;
		const int v = src.rect.y + (mirrorY ? src.rect.h - 1 - dy : dy);
		const int dx0 = target.x - dstRect.x;
		const uint32_t* in = src.pixels32 + size_t(v) * size_t(src.pitch) + size_t(src.rect.x);
		uint32_t* out = dst.pixels + size_t(y) * size_t(dst.pitch) + size_t(target.x);
		if (!BLEND && !mirrorX) {
			memcpy(out, in + dx0, size_t(target.w) * 4);
			continue;
		}
		if (mirrorX) {
			in += src.rect.w - 1 - dx0;
			for (int i = 0; i < target.w; ++i) {
				const uint32_t s = in[-i];
				const uint32_t a = s >> 24;
				if (!BLEND || a == 255) {
					out[i] = s;
				} else if (a) {
					out[i] = BlendOver(s, out[i], a);
				}
			}
		} else {
			BlendRow(out, in + dx0, target.w);
		}
	}
}

/** Draws src.rect of a sprite into dstRect (same size), only the part in target (dstRect clipped). */
inline void Blit(const Surface& dst, const Region& target, const Region& dstRect, const SpriteSource& src, const BlitState& st, const Color& tint)
{
	if (target.size.IsInvalid() || dstRect.size != src.rect.size || !dst.pixels) return;
	// target must lie within dst and dstRect
	if (target.x < 0 || target.y < 0 || target.x + target.w > dst.w || target.y + target.h > dst.h) return;
	if (!dstRect.RectInside(target)) return;
	if (src.rect.x < 0 || src.rect.y < 0 || src.rect.x + src.rect.w > src.w || src.rect.y + src.rect.h > src.h) return;

	const BlitFlags flags = st.flags;
	const Mode mode = BlendModeOf(flags);
	const bool mirrorX = flags & BlitFlags::MIRRORX;
	const bool mirrorY = flags & BlitFlags::MIRRORY;
	const bool stencil = (flags & BlitFlags::STENCIL_MASK) && st.stencil.pixels;
	uint32_t globalAlpha = 255;
	if (src.pixels8) {
		// the colour table has the tint, alpha and grey/sepia already
		if (flags & BlitFlags::HALFTRANS) globalAlpha /= 2;
		if (!stencil && globalAlpha == 255 && (mode == Mode::None || mode == Mode::Blend)) {
			if (mode == Mode::Blend) {
				if (mirrorX) {
					BlitPaletted<true, true>(dst, target, dstRect, src, mirrorY);
				} else {
					BlitPaletted<true, false>(dst, target, dstRect, src, mirrorY);
				}
			} else if (mirrorX) {
				BlitPaletted<false, true>(dst, target, dstRect, src, mirrorY);
			} else {
				BlitPaletted<false, false>(dst, target, dstRect, src, mirrorY);
			}
			return;
		}
		if (!stencil && mode == Mode::Blend) {
			if (mirrorX) {
				BlitPalettedAlpha<true>(dst, target, dstRect, src, mirrorY, globalAlpha);
			} else {
				BlitPalettedAlpha<false>(dst, target, dstRect, src, mirrorY, globalAlpha);
			}
			return;
		}
		BlitGenericFor<true>(mode, dst, target, dstRect, src, st, tint, globalAlpha, false);
		return;
	}
	if (!src.pixels32) return;
	if (flags & BlitFlags::ALPHA_MOD) globalAlpha = tint.a;
	if (flags & BlitFlags::HALFTRANS) globalAlpha /= 2;
	const bool shade32 = flags & (BlitFlags::COLOR_MOD | BlitFlags::GREY | BlitFlags::SEPIA);
	if (!stencil && !shade32 && (mode == Mode::None || (mode == Mode::Blend && globalAlpha == 255))) {
		if (mode == Mode::None || src.opaque) {
			BlitRGBA<false>(dst, target, dstRect, src, mirrorX, mirrorY);
		} else {
			BlitRGBA<true>(dst, target, dstRect, src, mirrorX, mirrorY);
		}
		return;
	}
	BlitGenericFor<false>(mode, dst, target, dstRect, src, st, tint, globalAlpha, shade32);
}

inline void Fill(const Surface& s, const Region& r, uint32_t value)
{
	const Region c = r.Intersect(Region(0, 0, s.w, s.h));
	if (c.size.IsInvalid()) return;
	// four pixels a store: GCC at -O2 leaves std::fill_n a pixel at a time (the opaque fog of war
	// fills much of the screen each frame)
	const U32x4 v4 = U32x4 { value, value, value, value };
	for (int y = c.y; y < c.y + c.h; ++y) {
		uint32_t* row = s.pixels + size_t(y) * size_t(s.pitch) + size_t(c.x);
		int x = 0;
		for (; x + 4 <= c.w; x += 4) {
			Store4(row + x, v4);
		}
		for (; x < c.w; ++x) {
			row[x] = value;
		}
	}
}

inline void PlotShaded(const Surface& s, int x, int y, const Color& color, Shade mode)
{
	if (x < 0 || y < 0 || x >= s.w || y >= s.h) return;
	uint32_t& d = s.pixels[size_t(y) * size_t(s.pitch) + size_t(x)];
	switch (mode) {
		case Shade::None:
			d = Pack(color);
			break;
		case Shade::Blend:
			d = BlendOver(Pack(color), d, color.a);
			break;
		case Shade::Half:
			d = BlendOver(Pack(color), d, color.a / 2u);
			break;
		case Shade::Tint:
			{
				Color dc = Unpack(d);
				ShaderTint(color, dc);
				d = Pack(dc);
				break;
			}
	}
}

inline void FillShaded(const Surface& s, const Region& r, const Color& color, Shade mode)
{
	const Region c = r.Intersect(Region(0, 0, s.w, s.h));
	if (c.size.IsInvalid()) return;
	if (mode == Shade::None) {
		Fill(s, c, Pack(color));
		return;
	}
	const uint32_t p = Pack(color);
	const uint32_t a = mode == Shade::Half ? color.a / 2u : color.a;
	for (int y = c.y; y < c.y + c.h; ++y) {
		uint32_t* row = s.pixels + size_t(y) * size_t(s.pitch);
		if (mode == Shade::Tint) {
			for (int x = c.x; x < c.x + c.w; ++x) {
				Color dc = Unpack(row[x]);
				ShaderTint(color, dc);
				row[x] = Pack(dc);
			}
		} else {
			int x = c.x;
			const U32x4 pv = U32x4 { p, p, p, p };
			const U32x4 av = U32x4 { a, a, a, a };
			for (; x + 4 <= c.x + c.w; x += 4) {
				Store4(row + x, BlendOver4(pv, Load4(row + x), av));
			}
			for (; x < c.x + c.w; ++x) {
				row[x] = BlendOver(p, row[x], a);
			}
		}
	}
}

inline void HLine(const Surface& s, int x1, int x2, int y, const Region& clip, const Color& color, Shade mode)
{
	if (x2 < x1) std::swap(x1, x2);
	FillShaded(s, Region(x1, y, x2 - x1 + 1, 1).Intersect(clip), color, mode);
}

inline void VLine(const Surface& s, int x, int y1, int y2, const Region& clip, const Color& color, Shade mode)
{
	if (y2 < y1) std::swap(y1, y2);
	FillShaded(s, Region(x, y1, 1, y2 - y1 + 1).Intersect(clip), color, mode);
}

inline void Line(const Surface& s, Point a, Point b, const Region& clip, const Color& color, Shade mode)
{
	if (a.y == b.y) return HLine(s, a.x, b.x, a.y, clip, color, mode);
	if (a.x == b.x) return VLine(s, a.x, a.y, b.y, clip, color, mode);
	// fixed point stepping along the longer axis, as the SDL drivers draw lines
	const int dx = b.x - a.x;
	const int dy = b.y - a.y;
	const bool yLonger = std::abs(dy) > std::abs(dx);
	const int longLen = yLonger ? dy : dx;
	const int shortLen = yLonger ? dx : dy;
	const int steps = std::abs(longLen);
	if (steps > 1 << 15) return; // nothing on screen is that long
	const int dir = longLen > 0 ? 1 : -1;
	const int inc = (shortLen * 65536) / steps * dir;
	int j = 0x8000 + ((yLonger ? a.x : a.y) << 16);
	for (int i = 0; i <= steps; ++i) {
		const int l = (yLonger ? a.y : a.x) + i * dir;
		const Point p = yLonger ? Point(j >> 16, l) : Point(l, j >> 16);
		if (clip.PointInside(p)) PlotShaded(s, p.x, p.y, color, mode);
		j += inc;
	}
}

/** An opaque buffer at origin into the frame (alpha forced to 255). */
inline void ComposeOpaque(const Surface& out, const Surface& in, const Point& origin)
{
	const Region r = Region(origin, Size(in.w, in.h)).Intersect(Region(0, 0, out.w, out.h));
	if (r.size.IsInvalid()) return;
	for (int y = r.y; y < r.y + r.h; ++y) {
		const uint32_t* src = in.pixels + size_t(y - origin.y) * size_t(in.pitch) + size_t(r.x - origin.x);
		uint32_t* dst = out.pixels + size_t(y) * size_t(out.pitch) + size_t(r.x);
		int x = 0;
		for (; x + 4 <= r.w; x += 4) {
			Store4(dst + x, Load4(src + x) | 0xFF000000);
		}
		for (; x < r.w; ++x) {
			dst[x] = src[x] | 0xFF000000;
		}
	}
}

/** The part dirty (buffer coordinates) of a buffer with alpha at origin, blended into the frame. */
inline void ComposeBlended(const Surface& out, const Surface& in, const Point& origin, const Region& dirty)
{
	Region r = Region(dirty.origin + origin, dirty.size).Intersect(Region(origin, Size(in.w, in.h)));
	r = r.Intersect(Region(0, 0, out.w, out.h));
	if (r.size.IsInvalid()) return;
	for (int y = r.y; y < r.y + r.h; ++y) {
		const uint32_t* src = in.pixels + size_t(y - origin.y) * size_t(in.pitch) + size_t(r.x - origin.x);
		uint32_t* dst = out.pixels + size_t(y) * size_t(out.pitch) + size_t(r.x);
		int x = 0;
		for (; x + 4 <= r.w; x += 4) {
			const uint32_t all = src[x] & src[x + 1] & src[x + 2] & src[x + 3];
			const uint32_t any = src[x] | src[x + 1] | src[x + 2] | src[x + 3];
			if ((all >> 24) == 255) {
				memcpy(dst + x, src + x, 16);
			} else if (any >> 24) {
				// transparent pixels keep the frame's (as the scalar loop leaves them)
				const U32x4 s = Load4(src + x);
				const U32x4 d = Load4(dst + x);
				const U32x4 a = s >> 24;
				const U32x4 keep = (U32x4) (a == 0);
				Store4(dst + x, (d & keep) | ((BlendOver4(s, d, a) | 0xFF000000) & ~keep));
			}
		}
		for (; x < r.w; ++x) {
			const uint32_t s = src[x];
			const uint32_t a = s >> 24;
			if (a == 255) {
				dst[x] = s;
			} else if (a) {
				dst[x] = BlendOver(s, dst[x], a) | 0xFF000000;
			}
		}
	}
}

/** Nearest-neighbour scaling of the whole of in to the whole of out (the zoomed game window). */
inline void Stretch(const Surface& in, const Surface& out)
{
	if (in.w <= 0 || in.h <= 0 || out.w <= 0 || out.h <= 0) return;
	for (int y = 0; y < out.h; ++y) {
		const int sy = int(int64_t(y) * in.h / out.h);
		const uint32_t* src = in.pixels + size_t(sy) * size_t(in.pitch);
		uint32_t* dst = out.pixels + size_t(y) * size_t(out.pitch);
		for (int x = 0; x < out.w; ++x) {
			dst[x] = src[int64_t(x) * in.w / out.w];
		}
	}
}

/** YV12 (4:2:0) into RGBA8 at r (BT.601, studio range). */
inline void ConvertYV12(const Surface& out, const Region& r, const uint8_t* py, int sy, const uint8_t* pu, int su, const uint8_t* pv, int sv)
{
	if (!py || !pu || !pv) return;
	for (int y = 0; y < r.h; ++y) {
		uint32_t* dst = out.pixels + size_t(r.y + y) * size_t(out.pitch) + size_t(r.x);
		const uint8_t* rowY = py + size_t(y) * size_t(sy);
		const uint8_t* rowU = pu + size_t(y / 2) * size_t(su);
		const uint8_t* rowV = pv + size_t(y / 2) * size_t(sv);
		for (int x = 0; x < r.w; ++x) {
			const int c = (int(rowY[x]) - 16) * 298;
			const int d = int(rowU[x / 2]) - 128;
			const int e = int(rowV[x / 2]) - 128;
			const int R = (c + 409 * e + 128) >> 8;
			const int G = (c - 100 * d - 208 * e + 128) >> 8;
			const int B = (c + 516 * d + 128) >> 8;
			dst[x] = uint32_t(Clamp(R, 0, 255)) | (uint32_t(Clamp(G, 0, 255)) << 8) | (uint32_t(Clamp(B, 0, 255)) << 16) | 0xFF000000;
		}
	}
}

}

#endif
