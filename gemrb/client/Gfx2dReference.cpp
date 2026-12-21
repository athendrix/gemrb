// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Gfx2dReference.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace GemRB {

namespace {

	constexpr int32_t EBounds = -2;
	constexpr int32_t EArg = -3;
	constexpr int32_t EHandle = -4;
	constexpr int32_t ELimit = -5;
	constexpr int32_t EFormat = -6;

	uint32_t Read32(const uint8_t* p)
	{
		uint32_t v;
		memcpy(&v, p, 4);
		return v;
	}

	float ReadF(const uint8_t* p)
	{
		float v;
		memcpy(&v, p, 4);
		return v;
	}

	uint8_t ToU8(float v)
	{
		return uint8_t(std::min(1.0F, std::max(0.0F, v)) * 255.0F + 0.5F);
	}

	uint8_t Mul255(uint32_t a, uint32_t b)
	{
		return uint8_t((a * b + 127) / 255);
	}

	// Valhalla's blend equations (cpu.rs blend_px; alpha and none in integers, as its fast path)
	void BlendPx(uint32_t& d, uint32_t s, uint32_t mode)
	{
		const uint32_t sa = s >> 24;
		if (mode == 0) {
			d = s;
			return;
		}
		if (mode == 1) {
			if (sa == 255) {
				d = s;
			} else if (sa) {
				const uint32_t ia = 255 - sa;
				uint32_t out = 0;
				for (int i = 0; i < 3; ++i) {
					const uint32_t sc = (s >> (8 * i)) & 0xFF;
					const uint32_t dc = (d >> (8 * i)) & 0xFF;
					out |= ((sc * sa + dc * ia + 127) / 255) << (8 * i);
				}
				out |= ((255 * sa + (d >> 24) * ia + 127) / 255) << 24;
				d = out;
			}
			return;
		}
		float sf[4];
		float df[4];
		for (int i = 0; i < 4; ++i) {
			sf[i] = float((s >> (8 * i)) & 0xFF) / 255.0F;
			df[i] = float((d >> (8 * i)) & 0xFF) / 255.0F;
		}
		const float a = sf[3];
		const float inv = 1.0F - a;
		float rgb[3];
		float outA = df[3];
		for (int i = 0; i < 3; ++i) {
			switch (mode) {
				case 2: // premultiplied
					rgb[i] = sf[i] + df[i] * inv;
					outA = a + df[3] * inv;
					break;
				case 3: // add
					rgb[i] = sf[i] * a + df[i];
					break;
				case 4: // multiply
					rgb[i] = sf[i] * df[i] + df[i] * inv;
					break;
				default: // mod
					rgb[i] = sf[i] * df[i];
					break;
			}
		}
		d = uint32_t(ToU8(rgb[0])) | uint32_t(ToU8(rgb[1])) << 8 | uint32_t(ToU8(rgb[2])) << 16 | uint32_t(ToU8(outA)) << 24;
	}

}

void Gfx2dReference::SetScreen(uint32_t w, uint32_t h)
{
	w = std::max(1u, std::min(w, MaxSide));
	h = std::max(1u, std::min(h, MaxSide));
	if (screen.w == w && screen.h == h) return;
	screen.w = w;
	screen.h = h;
	screen.format = 0;
	screen.target = true;
	screen.live = true;
	screen.data32.assign(size_t(w) * h, 0xFF000000);
}

bool Gfx2dReference::TakeDrawn()
{
	const bool was = drawn;
	drawn = false;
	return was;
}

int32_t Gfx2dReference::Fail(int32_t code, const std::string& why)
{
	error = why;
	lastCode = code;
	return code;
}

int32_t Gfx2dReference::Caps(void* out, size_t cap) const
{
	const uint32_t words[12] = { 1, 0, MaxSide, MaxTextures, uint32_t(MaxTextureBytes >> 20), MaxBatchBytes, MaxBatchCommands, 64, MaxPalettes, screen.w, screen.h, 0 };
	memcpy(out, words, std::min<size_t>(cap, 48));
	return 48;
}

Gfx2dReference::Tex* Gfx2dReference::TexOf(uint32_t handle)
{
	const uint32_t idx = handle & 0xFFFF;
	if (idx == 0 || idx > textures.size()) return nullptr;
	Tex& t = textures[idx - 1];
	return t.live && t.gen == (handle >> 16) ? &t : nullptr;
}

Gfx2dReference::Pal* Gfx2dReference::PalOf(uint32_t handle)
{
	const uint32_t idx = handle & 0xFFFF;
	if (idx == 0 || idx > palettes.size()) return nullptr;
	Pal& p = palettes[idx - 1];
	return p.live && p.gen == (handle >> 16) ? &p : nullptr;
}

int32_t Gfx2dReference::TextureCreate(uint32_t w, uint32_t h, uint32_t format, const void* data)
{
	const bool target = format & 0x100;
	const uint32_t fmt = format & 0xFF;
	if ((format & ~0x1FFu) || fmt > 2 || (target && fmt != 0)) return Fail(EFormat, "unknown texture format");
	if (w == 0 || h == 0 || w > MaxSide || h > MaxSide) return Fail(EArg, "texture size");
	const uint64_t bytes = uint64_t(w) * h * (fmt != 0 ? 1 : 4);
	if (liveTextures >= MaxTextures || textureBytes + bytes > MaxTextureBytes) return Fail(ELimit, "texture quota");
	size_t slot = textures.size();
	for (size_t i = 0; i < textures.size(); ++i) {
		if (!textures[i].live) {
			slot = i;
			break;
		}
	}
	if (slot == textures.size()) {
		if (slot >= 0xFFFF) return Fail(ELimit, "texture slots");
		textures.emplace_back();
	}
	Tex& t = textures[slot];
	t.w = w;
	t.h = h;
	t.format = fmt;
	t.target = target;
	t.live = true;
	t.gen = uint16_t(t.gen + 1);
	if (fmt != 0) {
		t.data8.assign(size_t(w) * h, 0);
		if (data) memcpy(t.data8.data(), data, t.data8.size());
	} else {
		t.data32.assign(size_t(w) * h, 0);
		if (data) memcpy(t.data32.data(), data, t.data32.size() * 4);
	}
	textureBytes += bytes;
	++liveTextures;
	return int32_t(uint32_t(t.gen) << 16 | uint32_t(slot + 1));
}

int32_t Gfx2dReference::TextureUpdate(uint32_t tex, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data, size_t len, uint32_t stride)
{
	Tex* t = TexOf(tex);
	if (!t) return Fail(EHandle, "texture handle");
	if (w == 0 || h == 0 || uint64_t(x) + w > t->w || uint64_t(y) + h > t->h) return Fail(EBounds, "update outside the texture");
	const size_t bpp = t->format != 0 ? 1 : 4;
	if (stride < w * bpp || uint64_t(h - 1) * stride + w * bpp > len) return Fail(EBounds, "update data too short");
	const uint8_t* src = static_cast<const uint8_t*>(data);
	for (uint32_t r = 0; r < h; ++r) {
		if (bpp == 1) {
			memcpy(&t->data8[size_t(y + r) * t->w + x], src + size_t(r) * stride, w);
		} else {
			memcpy(&t->data32[size_t(y + r) * t->w + x], src + size_t(r) * stride, size_t(w) * 4);
		}
	}
	return 0;
}

int32_t Gfx2dReference::PaletteCreate(const void* entries, uint32_t count)
{
	if (count == 0 || count > 256) return Fail(EArg, "palette size");
	if (livePalettes >= MaxPalettes) return Fail(ELimit, "palette quota");
	size_t slot = palettes.size();
	for (size_t i = 0; i < palettes.size(); ++i) {
		if (!palettes[i].live) {
			slot = i;
			break;
		}
	}
	if (slot == palettes.size()) palettes.emplace_back();
	Pal& p = palettes[slot];
	p.entries.fill(0);
	memcpy(p.entries.data(), entries, size_t(count) * 4);
	p.live = true;
	p.gen = uint16_t(p.gen + 1);
	++livePalettes;
	++palettesMade;
	return int32_t(uint32_t(p.gen) << 16 | uint32_t(slot + 1));
}

int32_t Gfx2dReference::Destroy(uint32_t kind, uint32_t handle)
{
	if (kind == 1) {
		Tex* t = TexOf(handle);
		if (!t) return Fail(EHandle, "texture handle");
		textureBytes -= uint64_t(t->w) * t->h * (t->format != 0 ? 1 : 4);
		--liveTextures;
		t->live = false;
		t->data8 = {};
		t->data32 = {};
		return 0;
	}
	if (kind == 2) {
		Pal* p = PalOf(handle);
		if (!p) return Fail(EHandle, "palette handle");
		p->live = false;
		--livePalettes;
		return 0;
	}
	return Fail(EArg, "resource kind");
}

int32_t Gfx2dReference::LastError(char* out, size_t cap) const
{
	const size_t n = std::min(cap, error.size());
	memcpy(out, error.data(), n);
	return int32_t(error.size());
}

int32_t Gfx2dReference::Batch(const void* data, size_t len)
{
	const uint8_t* p = static_cast<const uint8_t*>(data);
	if (len < 16 || len > MaxBatchBytes || len % 4) return Fail(EArg, "batch size");
	if (Read32(p) != 0x44324647 || Read32(p + 4) != 1 || Read32(p + 12) != len) return Fail(EArg, "batch header");
	const uint32_t count = Read32(p + 8);
	if (count > MaxBatchCommands) return Fail(ELimit, "batch commands");
	// all or nothing: checked first, then drawn
	if (!Run(p + 16, len - 16, count, false)) return lastCode;
	const auto start = std::chrono::steady_clock::now();
	Run(p + 16, len - 16, count, true);
	batchMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	++batches;
	return int32_t(count);
}

bool Gfx2dReference::Run(const uint8_t* p, size_t len, uint32_t count, bool execute)
{
	uint32_t target = 0;
	uint32_t blend = 1;
	uint32_t palette = 0;
	int32_t clipRect[4] {};
	bool clipped = false;
	Mask mask; // every batch starts without one
	size_t at = 0;
	uint64_t quadCount = 0;
	for (uint32_t c = 0; c < count; ++c) {
		if (at + 8 > len) return Fail(EArg, "command past the end") == 0;
		const uint32_t head = Read32(p + at);
		const uint32_t size = Read32(p + at + 4);
		const uint16_t op = uint16_t(head);
		const uint16_t flags = uint16_t(head >> 16);
		if (size < 8 || size % 4 || at + size > len) return Fail(EArg, "command size") == 0;
		const uint8_t* b = p + at + 8;
		const size_t n = size - 8;
		Tex* dst = target ? TexOf(target) : &screen;
		switch (op) {
			case 1: // SET_TARGET
				if (n != 4) return Fail(EArg, "SET_TARGET") == 0;
				target = Read32(b);
				if (target && (!TexOf(target) || !TexOf(target)->target)) return Fail(EHandle, "not a render target") == 0;
				break;
			case 2: // SET_CLIP
				if (n != 16) return Fail(EArg, "SET_CLIP") == 0;
				clipped = !(flags & 1);
				for (int i = 0; i < 4; ++i) {
					clipRect[i] = int32_t(Read32(b + 4 * i));
				}
				break;
			case 3: // SET_BLEND
				if (n != 4 || Read32(b) > 5) return Fail(EArg, "SET_BLEND") == 0;
				blend = Read32(b);
				break;
			case 4: // SET_FILTER (nearest only here)
				if (n != 4) return Fail(EArg, "SET_FILTER") == 0;
				break;
			case 5: // SET_PALETTE
				if (n != 4) return Fail(EArg, "SET_PALETTE") == 0;
				palette = Read32(b);
				if (palette && !PalOf(palette)) return Fail(EHandle, "palette handle") == 0;
				break;
			case 6: // CLEAR
				if (n != 4) return Fail(EArg, "CLEAR") == 0;
				if (execute && dst) {
					std::fill(dst->data32.begin(), dst->data32.end(), Read32(b));
					if (!target) drawn = true;
				}
				break;
			case 8: // FILL_RECTS
				{
					if (n < 4) return Fail(EArg, "FILL_RECTS") == 0;
					const uint32_t k = Read32(b);
					if (n != 4 + size_t(k) * 20) return Fail(EArg, "FILL_RECTS count") == 0;
					quadCount += k;
					if (!execute || !dst) break;
					for (uint32_t i = 0; i < k; ++i) {
						const uint8_t* r = b + 4 + size_t(i) * 20;
						FillRect(*dst, clipped ? clipRect : nullptr, blend, int32_t(Read32(r)), int32_t(Read32(r + 4)), int32_t(Read32(r + 8)), int32_t(Read32(r + 12)), Read32(r + 16));
					}
					if (!target) drawn = true;
					break;
				}
			case 12: // DRAW_SPRITES
				{
					if (n < 8) return Fail(EArg, "DRAW_SPRITES") == 0;
					const uint32_t tex = Read32(b);
					const uint32_t k = Read32(b + 4);
					if (n != 8 + size_t(k) * 40) return Fail(EArg, "DRAW_SPRITES count") == 0;
					const Tex* src = TexOf(tex);
					if (!src) return Fail(EHandle, "texture handle") == 0;
					if (src == dst) return Fail(EArg, "drawing a target into itself") == 0;
					if (mask.tex && mask.tex == dst) return Fail(EArg, "the mask is the target") == 0;
					quadCount += k;
					if (!execute || !dst) break;
					if (mask.tex) maskedQuads += k;
					const Pal* pal = palette ? PalOf(palette) : nullptr;
					for (uint32_t i = 0; i < k; ++i) {
						const uint8_t* q = b + 8 + size_t(i) * 40;
						float v[8];
						for (int j = 0; j < 8; ++j) {
							v[j] = ReadF(q + 4 * j);
						}
						Quad(*dst, clipped ? clipRect : nullptr, blend, src, pal, v, Read32(q + 32), Read32(q + 36), mask);
					}
					if (!target) drawn = true;
					break;
				}
			case 16: // SET_MASK (flag 1: none, 2: dither)
				{
					if (n != 12) return Fail(EArg, "SET_MASK") == 0;
					if (flags & ~3u) return Fail(EFormat, "SET_MASK flags") == 0;
					if (flags == 3) return Fail(EArg, "SET_MASK flags") == 0;
					if (flags & 1) {
						mask = Mask();
						break;
					}
					const Tex* m = TexOf(Read32(b));
					if (!m) return Fail(EHandle, "mask handle") == 0;
					if (m->format == 1) return Fail(EArg, "an INDEX8 mask") == 0;
					const int32_t x = int32_t(Read32(b + 4));
					const int32_t y = int32_t(Read32(b + 8));
					if (x < -(1 << 24) || x > (1 << 24) || y < -(1 << 24) || y > (1 << 24)) return Fail(EArg, "mask offset") == 0;
					mask.tex = m;
					mask.x = x;
					mask.y = y;
					mask.dither = flags & 2;
					break;
				}
			default:
				return Fail(EArg, "unsupported command " + std::to_string(op)) == 0;
		}
		if (quadCount > (1u << 18)) return Fail(ELimit, "too many quads") == 0;
		at += size;
	}
	if (at != len) return Fail(EArg, "batch length") == 0;
	quads += execute ? quadCount : 0;
	return true;
}

void Gfx2dReference::FillRect(Tex& dst, const int32_t* clip, uint32_t blend, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color)
{
	int64_t x0 = std::max<int64_t>(0, x);
	int64_t y0 = std::max<int64_t>(0, y);
	int64_t x1 = std::min<int64_t>(dst.w, int64_t(x) + w);
	int64_t y1 = std::min<int64_t>(dst.h, int64_t(y) + h);
	if (clip) {
		x0 = std::max<int64_t>(x0, clip[0]);
		y0 = std::max<int64_t>(y0, clip[1]);
		x1 = std::min<int64_t>(x1, int64_t(clip[0]) + clip[2]);
		y1 = std::min<int64_t>(y1, int64_t(clip[1]) + clip[3]);
	}
	for (int64_t yy = y0; yy < y1; ++yy) {
		for (int64_t xx = x0; xx < x1; ++xx) {
			BlendPx(dst.data32[size_t(yy) * dst.w + size_t(xx)], color, blend);
		}
	}
}

void Gfx2dReference::Quad(Tex& dst, const int32_t* clip, uint32_t blend, const Tex* src, const Pal* pal, const float* q, uint32_t tint, uint32_t flags, const Mask& mask)
{
	const float sx = q[0], sy = q[1], sw = q[2], sh = q[3];
	const float dx = q[4], dy = q[5], dw = q[6], dh = q[7];
	if (!(dw > 0) || !(dh > 0) || !std::isfinite(dx) || !std::isfinite(dy)) return;
	int64_t cx0 = 0, cy0 = 0, cx1 = dst.w, cy1 = dst.h;
	if (clip) {
		cx0 = std::max<int64_t>(cx0, clip[0]);
		cy0 = std::max<int64_t>(cy0, clip[1]);
		cx1 = std::min<int64_t>(cx1, int64_t(clip[0]) + clip[2]);
		cy1 = std::min<int64_t>(cy1, int64_t(clip[1]) + clip[3]);
	}
	// pixels whose centre lies in [d, d + size)
	const int64_t x0 = std::max<int64_t>(cx0, int64_t(std::ceil(dx - 0.5F)));
	const int64_t x1 = std::min<int64_t>(cx1, int64_t(std::ceil(dx + dw - 0.5F)));
	const int64_t y0 = std::max<int64_t>(cy0, int64_t(std::ceil(dy - 0.5F)));
	const int64_t y1 = std::min<int64_t>(cy1, int64_t(std::ceil(dy + dh - 0.5F)));
	if (x0 >= x1 || y0 >= y1) return;
	const int32_t bx0 = int32_t(std::floor(sx));
	const int32_t bx1 = std::max(bx0, int32_t(std::ceil(sx + sw)) - 1);
	const int32_t by0 = int32_t(std::floor(sy));
	const int32_t by1 = std::max(by0, int32_t(std::ceil(sy + sh)) - 1);
	const bool white = tint == 0xFFFFFFFF;
	std::vector<int32_t> cols(size_t(x1 - x0));
	for (int64_t x = x0; x < x1; ++x) {
		float c = (float(x) + 0.5F - dx) / dw;
		if (flags & 1) c = 1.0F - c;
		int32_t u = int32_t(std::floor(sx + c * sw));
		u = std::min(std::max(u, std::max(bx0, 0)), std::min(bx1, int32_t(src->w) - 1));
		cols[size_t(x - x0)] = u;
	}
	for (int64_t y = y0; y < y1; ++y) {
		float c = (float(y) + 0.5F - dy) / dh;
		if (flags & 2) c = 1.0F - c;
		int32_t v = int32_t(std::floor(sy + c * sh));
		v = std::min(std::max(v, std::max(by0, 0)), std::min(by1, int32_t(src->h) - 1));
		uint32_t* row = &dst.data32[size_t(y) * dst.w];
		for (int64_t x = x0; x < x1; ++x) {
			const size_t i = size_t(v) * src->w + size_t(cols[size_t(x - x0)]);
			uint32_t s;
			if (src->format == 1) {
				const uint8_t idx = src->data8[i];
				s = pal ? pal->entries[idx] : (uint32_t(idx) * 0x010101u | 0xFF000000);
			} else if (src->format == 2) {
				s = 0x00FFFFFFu | uint32_t(src->data8[i]) << 24;
			} else {
				s = src->data32[i];
			}
			if (!white) {
				s = uint32_t(Mul255(s & 0xFF, tint & 0xFF)) | uint32_t(Mul255((s >> 8) & 0xFF, (tint >> 8) & 0xFF)) << 8 |
					uint32_t(Mul255((s >> 16) & 0xFF, (tint >> 16) & 0xFF)) << 16 | uint32_t(Mul255(s >> 24, tint >> 24)) << 24;
			}
			if (mask.tex) {
				// the mask's byte here (255 outside it): dither hides at 0, keeps at 255 and keeps
				// the even destination pixels between; fade scales the source's alpha
				const int64_t mx = x - mask.x;
				const int64_t my = y - mask.y;
				uint32_t m = 255;
				if (mx >= 0 && my >= 0 && mx < int64_t(mask.tex->w) && my < int64_t(mask.tex->h)) {
					const size_t mi = size_t(my) * mask.tex->w + size_t(mx);
					m = mask.tex->format == 0 ? mask.tex->data32[mi] >> 24 : mask.tex->data8[mi];
				}
				if (mask.dither) {
					if (m == 0 || (m < 255 && ((x + y) & 1))) continue;
				} else {
					s = (s & 0x00FFFFFF) | uint32_t(ToU8(float(s >> 24) / 255.0F * (float(m) / 255.0F))) << 24;
				}
			}
			BlendPx(row[x], s, blend);
		}
	}
}

}
