// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Gfx2dRenderer.h"

#include "FBVideo.h"

#include "Logging/Logging.h"
#include "Video/FramebufferHost.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace GemRB {

namespace {

	Gfx2dRenderer* activeRenderer = nullptr;

	// gfx2d (SPEC §6.3): batch opcodes, formats, resource kinds
	constexpr uint32_t BatchMagic = 0x44324647; // "GF2D"
	constexpr uint16_t OpSetTarget = 1;
	constexpr uint16_t OpSetClip = 2;
	constexpr uint16_t OpSetBlend = 3;
	constexpr uint16_t OpSetPalette = 5;
	constexpr uint16_t OpClear = 6;
	constexpr uint16_t OpFillRects = 8;
	constexpr uint16_t OpDrawSprites = 12;
	constexpr uint16_t OpSetMask = 16;
	constexpr uint16_t MaskNone = 1;
	constexpr uint16_t MaskDither = 2;
	constexpr uint32_t FormatRGBA8 = 0;
	constexpr uint32_t FormatIndex8 = 1;
	constexpr uint32_t FormatAlpha8 = 2;
	constexpr uint32_t RenderTarget = 0x100;
	constexpr uint32_t KindTexture = 1;
	constexpr uint32_t KindPalette = 2;
	constexpr int32_t ErrLimit = -5;
	constexpr int32_t ErrDevice = -9;
	constexpr uint32_t MaxQuads = 1u << 18;
	constexpr uint32_t AnyPalette = ~0u;
	constexpr uint32_t White = 0xFFFFFFFF;

	// what may wait for a phase that allows calls (draws in an update: a loading screen)
	constexpr size_t MaxPendingCmds = 1u << 19;
	constexpr size_t MaxPendingImageBytes = 96u << 20;
	// wall stencil masks: the snapshots the frames hold, and the host's textures made of them
	constexpr size_t MaxSnaps = 64;
	constexpr size_t MaxSnapBytes = 48u << 20;
	constexpr size_t MaxMaskTextures = 16;
	constexpr size_t MaxMaskBytes = 16u << 20;

	uint32_t Grey(uint32_t s)
	{
		Color c = Unpack(s);
		ShaderGreyscale(c);
		return Pack(c);
	}

	uint32_t Sepia(uint32_t s)
	{
		Color c = Unpack(s);
		ShaderSepia(c);
		return Pack(c);
	}

	/** gfx2d's blend equations in integers, for redrawing images here (Replay). */
	uint32_t BlendGfx(GfxBlend mode, uint32_t s, uint32_t d)
	{
		const uint32_t a = s >> 24;
		switch (mode) {
			case GfxBlend::None:
				return s;
			case GfxBlend::Alpha:
				return a == 255 ? s : (a ? BlendOver(s, d, a) : d);
			case GfxBlend::Premultiplied:
				{
					// s + d * (1 - a), alpha a + d.a * (1 - a)
					const Color sc = Unpack(s);
					const Color dc = Unpack(d);
					const uint32_t ia = 255 - a;
					return Pack(Color(Sat(sc.r + Div255(dc.r * ia)), Sat(sc.g + Div255(dc.g * ia)), Sat(sc.b + Div255(dc.b * ia)), Sat(a + Div255(dc.a * ia))));
				}
			case GfxBlend::Add:
				return BlendPixel<Mode::Add>(s, d, a);
			case GfxBlend::Multiply:
				return BlendPixel<Mode::Mul>(s, d, a);
			case GfxBlend::Mod:
				return BlendPixel<Mode::Mod>(s, d, a);
		}
		return s;
	}

}

Gfx2dPasses PassesFor(Mode mode, bool paletted, bool opaqueTarget)
{
	Gfx2dPasses p;
	switch (mode) {
		case Mode::None:
			// an 8-bit sprite still leaves its colour key out, and replaces the rest with its own
			// alpha (a cursor's shadow): exactly so in a cleared buffer with alpha (premultiplied:
			// s + 0), and in an opaque one, whose alpha is never shown, at full alpha
			if (!paletted) {
				p.pass[0] = { GfxBlend::None, Texel::Same };
			} else if (opaqueTarget) {
				p.pass[0] = { GfxBlend::Alpha, Texel::OpaqueKey };
			} else {
				p.pass[0] = { GfxBlend::Premultiplied, Texel::ZeroKey };
			}
			break;
		case Mode::Blend:
			p.pass[0] = { GfxBlend::Alpha, Texel::Same };
			break;
		case Mode::Add:
			p.pass[0] = { GfxBlend::Add, Texel::Same };
			break;
		case Mode::Mod:
			p.pass[0] = { GfxBlend::Mod, Texel::WhiteKey };
			break;
		case Mode::Mul:
			p.pass[0] = { GfxBlend::Multiply, Texel::ZeroKey };
			break;
		case Mode::Src:
			p.pass[0] = { GfxBlend::Add, Texel::Square };
			break;
		case Mode::Dst:
			p.pass[0] = { GfxBlend::Multiply, Texel::ZeroAlpha };
			break;
		case Mode::OneMinusDst:
			// d + s * (1 - d) = d * (1 - s) + s
			p.count = 2;
			p.pass[0] = { GfxBlend::Mod, Texel::Invert };
			p.pass[1] = { GfxBlend::Add, Texel::Opaque };
			break;
	}
	return p;
}

uint32_t PassTexel(Texel t, uint32_t s, uint32_t a)
{
	const uint32_t rgb = s & 0x00FFFFFF;
	switch (t) {
		case Texel::Same:
			return rgb | (a << 24);
		case Texel::OpaqueKey:
			return a ? rgb | 0xFF000000 : 0;
		case Texel::WhiteKey:
			return a ? rgb | (a << 24) : 0x00FFFFFF;
		case Texel::ZeroKey:
			return a ? rgb | (a << 24) : 0;
		case Texel::Square:
			{
				if (!a) return 0;
				// as ShaderSrc: c * c / 255, truncated
				const Color c = Unpack(s);
				return Pack(Color(uint8_t(unsigned(c.r) * c.r / 255), uint8_t(unsigned(c.g) * c.g / 255), uint8_t(unsigned(c.b) * c.b / 255), 255));
			}
		case Texel::ZeroAlpha:
			return a ? rgb : 0;
		case Texel::Invert:
			return a ? (~s & 0x00FFFFFF) | 0xFF000000 : 0x00FFFFFF;
		case Texel::Opaque:
			return a ? rgb | 0xFF000000 : 0;
	}
	return 0;
}

// ---------------------------------------------------------------- caches

size_t Gfx2dRenderer::KeyHash::operator()(const std::array<uint64_t, 3>& k) const noexcept
{
	uint64_t h = 1469598103934665603ULL;
	for (uint64_t v : k) {
		h ^= v + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
	}
	return size_t(h ^ (h >> 32));
}

uint32_t Gfx2dRenderer::Cache::Find(const std::array<uint64_t, 3>& k) const
{
	const auto it = index.find(k);
	return it == index.end() ? 0 : it->second + 1;
}

uint32_t Gfx2dRenderer::Cache::Add(const std::array<uint64_t, 3>& k, int32_t handle, size_t size, uint64_t frame)
{
	uint32_t i;
	if (!free.empty()) {
		i = free.back();
		free.pop_back();
	} else {
		i = uint32_t(entries.size());
		entries.emplace_back();
	}
	Entry& e = entries[i];
	e = Entry();
	e.key[0] = k[0];
	e.key[1] = k[1];
	e.key[2] = k[2];
	e.handle = handle;
	e.bytes = size;
	e.frame = frame;
	e.gen = ++gen;
	e.live = true;
	// at the head: the most recently used
	e.next = head;
	if (head) entries[head - 1].prev = i + 1;
	head = i + 1;
	if (!tail) tail = i + 1;
	index[k] = i;
	++live;
	bytes += size;
	return i;
}

void Gfx2dRenderer::Cache::Unlink(uint32_t i)
{
	Entry& e = entries[i];
	if (e.prev) {
		entries[e.prev - 1].next = e.next;
	} else {
		head = e.next;
	}
	if (e.next) {
		entries[e.next - 1].prev = e.prev;
	} else {
		tail = e.prev;
	}
	e.prev = e.next = 0;
}

void Gfx2dRenderer::Cache::Use(uint32_t i, uint64_t frame)
{
	Entry& e = entries[i];
	e.frame = frame;
	if (head == i + 1) return;
	Unlink(i);
	e.next = head;
	if (head) entries[head - 1].prev = i + 1;
	head = i + 1;
	if (!tail) tail = i + 1;
}

int32_t Gfx2dRenderer::Cache::Remove(uint32_t i)
{
	Entry& e = entries[i];
	if (!e.live) return 0;
	Unlink(i);
	index.erase(std::array<uint64_t, 3> { e.key[0], e.key[1], e.key[2] });
	const int32_t handle = e.handle;
	bytes -= e.bytes;
	--live;
	e.live = false;
	e.palette = nullptr;
	e.pixels = nullptr;
	free.push_back(i);
	return handle;
}

// ---------------------------------------------------------------- the renderer

Gfx2dRenderer::Gfx2dRenderer(Gfx2dHost& host)
	: host(host)
{}

Gfx2dRenderer::~Gfx2dRenderer()
{
	if (activeRenderer == this) activeRenderer = nullptr;
}

Gfx2dRenderer* Gfx2dRenderer::Active()
{
	return activeRenderer;
}

void Gfx2dRenderer::Frame::Clear()
{
	cmds.clear();
	rects.clear();
	images.clear();
	compositions.clear();
	changed.clear();
	imageBytes = 0;
}

bool Gfx2dRenderer::Start()
{
	if (!host.CallsAllowed()) return false;
	uint32_t caps[12] {};
	const int32_t n = host.Caps(caps, sizeof(caps));
	if (n < 44) return false; // no service (an older host)
	// words: version, flags (bit 0: GPU), max texture side, max textures, texture MiB, max batch
	// bytes, max batch commands, max fonts, max palettes, screen width, height
	const bool gpu = caps[1] & 1;
	maxSide = Clamp<uint32_t>(caps[2], 64, 8192);
	const uint32_t maxTextures = Clamp<uint32_t>(caps[3], 64, 65536);
	const uint32_t textureMiB = Clamp<uint32_t>(caps[4], 8, 4096);
	const uint32_t maxPalettes = Clamp<uint32_t>(caps[8], 16, 4096);
	// the cache gets three quarters of the quota (the render targets and the atlas the rest),
	// and leaves room in the counts for the targets and palettes made in a frame
	textureBudget = size_t(textureMiB) * (3u << 20) / 4;
	textureCount = maxTextures > 160 ? maxTextures - 128 : maxTextures / 2;
	paletteCount = std::min<uint32_t>(maxPalettes > 64 ? maxPalettes - 32 : maxPalettes / 2, 1536);
	size_t memCap = 0;
	mem = host.BatchMemory(memCap);
	cap = std::min<size_t>(memCap, std::max<uint32_t>(caps[5], 1u << 16));
	if (!mem || cap < (1u << 16)) return false;
	atlasSide = int(std::min<uint32_t>(2048, maxSide));
	masks = host.Masks();
	activeRenderer = this;
	Log(MESSAGE, "Gfx2d", "drawing through the host's 2D service ({}, textures up to {} px, {} MiB, {} textures, {} palettes, {})",
	    gpu ? "GPU" : "CPU renderer", maxSide, textureMiB, maxTextures, maxPalettes, masks ? "wall masks" : "walls shaded here");
	return true;
}

Gfx2dRenderer::Buffer& Gfx2dRenderer::Track(const FBBuffer& buf)
{
	Buffer& b = buffers[buf.id];
	if (b.size.IsInvalid() || b.size.IsZero()) b.size = buf.Size();
	b.opaque = buf.opaque;
	return b;
}

void Gfx2dRenderer::Record(Cmd&& cmd)
{
	if (pending.cmds.size() >= MaxPendingCmds || pending.imageBytes > MaxPendingImageBytes) {
		// draws kept coming where the host allows no calls: what waits is dropped (the buffers
		// show what they last had until they are drawn again)
		if (!dropped) Log(WARNING, "Gfx2d", "too many draws outside a frame: dropped");
		dropped = true;
		pending.Clear();
		shownValid = false; // what was dropped may have changed anything
		if (cmd.op == Op::Fill) return; // its rectangles went too
	}
	// what this draw changes in its buffer (a frame redraws only the changed part of the screen)
	if (cmd.op != Op::Compose) {
		Region r = cmd.dst;
		if (cmd.op == Op::Fill) {
			r = Region();
			for (uint32_t i = 0; i < cmd.count; ++i) {
				const Region& f = pending.rects[cmd.aux + i];
				r = r.size.IsInvalid() ? f : Region::RegionEnclosingRegions(r, f);
			}
		}
		if (!r.size.IsInvalid()) {
			auto it = pending.changed.find(cmd.target);
			if (it == pending.changed.end()) {
				pending.changed.emplace(cmd.target, r);
			} else {
				it->second = Region::RegionEnclosingRegions(it->second, r);
			}
		}
	}
	pending.cmds.push_back(std::move(cmd));
}

bool Gfx2dRenderer::RecordImage(FBBuffer& target, const Region& dst, Image&& image)
{
	if (image.size.IsInvalid() || image.pixels[0].empty()) return false;
	if (target.opaque) {
		// an opaque buffer's alpha is never shown, and stays 255 here (the screen's too, which
		// a host may not ignore): what is copied into it is opaque
		for (uint8_t p = 0; p < image.passes.count; ++p) {
			if (image.passes.pass[p].blend != GfxBlend::None) continue;
			for (uint32_t& px : image.pixels[p]) {
				px |= 0xFF000000;
			}
		}
	}
	const size_t bytes = image.pixels[0].size() * 4 * image.passes.count;
	stats.imagePixels += uint64_t(image.size.w) * uint64_t(image.size.h);
	Cmd cmd;
	cmd.op = Op::Image;
	cmd.target = target.id;
	cmd.dst = dst;
	Record(std::move(cmd));
	pending.cmds.back().aux = uint32_t(pending.images.size());
	pending.images.push_back(std::move(image));
	pending.imageBytes += bytes;
	return true;
}

bool Gfx2dRenderer::StencilCovers(const BlitState& st, const Region& r)
{
	const Surface& s = st.stencil;
	const Region in = Region(r.origin - st.stencilOrigin, r.size).Intersect(Region(0, 0, s.w, s.h));
	if (in.size.IsInvalid()) return false;
	for (int y = in.y; y < in.y + in.h; ++y) {
		const uint32_t* row = s.pixels + size_t(y) * size_t(s.pitch);
		for (int x = in.x; x < in.x + in.w; ++x) {
			if ((row[x] >> st.stencilShift) & 0xFF) return true;
		}
	}
	return false;
}

bool Gfx2dRenderer::ShadeImage(const Holder<Sprite2D>& spr, const Region& src, const Region& dst, const Region& clipped, const BlitState& st, const Color& tint, bool opaqueTarget, Image& out) const
{
	BlitFlags flags = st.flags;
	const Mode mode = BlendModeOf(flags);
	const bool paletted = spr->Format().Bpp == 1;
	SpriteSource source;
	if (!FBSpriteSource(spr, src, flags, tint, source)) return false;
	// what Blit does per pixel (Blitter.h BlitGeneric), up to the blend, which the passes do
	uint32_t globalAlpha = 255;
	if (!paletted && (flags & BlitFlags::ALPHA_MOD)) globalAlpha = tint.a;
	if (flags & BlitFlags::HALFTRANS) globalAlpha /= 2;
	const bool colorMod = !paletted && (flags & BlitFlags::COLOR_MOD);
	const bool grey = !paletted && (flags & BlitFlags::GREY);
	const bool sepia = !paletted && !grey && (flags & BlitFlags::SEPIA);
	const bool stencil = (flags & BlitFlags::STENCIL_MASK) && st.stencil.pixels;
	const bool mirrorX = flags & BlitFlags::MIRRORX;
	const bool mirrorY = flags & BlitFlags::MIRRORY;
	out.passes = PassesFor(mode, paletted, opaqueTarget);
	out.size = clipped.size;
	const size_t n = size_t(clipped.w) * size_t(clipped.h);
	for (uint8_t p = 0; p < out.passes.count; ++p) {
		out.pixels[p].assign(n, 0);
	}
	size_t at = 0;
	for (int y = clipped.y; y < clipped.y + clipped.h; ++y) {
		const int dy = y - dst.y;
		const int v = src.y + (mirrorY ? src.h - 1 - dy : dy);
		const int sy = y - st.stencilOrigin.y;
		const uint32_t* stencilRow = stencil && sy >= 0 && sy < st.stencil.h ? st.stencil.pixels + size_t(sy) * size_t(st.stencil.pitch) : nullptr;
		for (int x = clipped.x; x < clipped.x + clipped.w; ++x, ++at) {
			const int dx = x - dst.x;
			const int u = src.x + (mirrorX ? src.w - 1 - dx : dx);
			uint32_t s;
			if (paletted) {
				s = source.lut[source.pixels8[size_t(v) * size_t(source.pitch) + size_t(u)]];
			} else {
				s = source.pixels32[size_t(v) * size_t(source.pitch) + size_t(u)];
				if (colorMod) {
					Color c = Unpack(s);
					c.r = uint8_t(Div255(c.r * tint.r));
					c.g = uint8_t(Div255(c.g * tint.g));
					c.b = uint8_t(Div255(c.b * tint.b));
					s = Pack(c);
				}
				if (grey) {
					s = Grey(s);
				} else if (sepia) {
					s = Sepia(s);
				}
			}
			const uint32_t raw = s >> 24;
			uint32_t a = raw;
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
			for (uint8_t p = 0; p < out.passes.count; ++p) {
				const Gfx2dPass& pass = out.passes.pass[p];
				// mode none takes the pixel as it is (its own alpha; the colour key aside)
				const uint32_t pa = mode == Mode::None ? raw : a;
				out.pixels[p][at] = PassTexel(pass.texel, s, pa);
			}
		}
	}
	return true;
}

void Gfx2dRenderer::Sprite(FBBuffer& target, const Holder<Sprite2D>& spr, const Region& src, const Region& dst, const Region& clipped, const BlitState& st, const Color& tint)
{
	if (dead) return;
	Track(target);
	const PixelFormat& fmt = spr->Format();
	const bool paletted = fmt.Bpp == 1;
	if (paletted && !fmt.palette) return;
	const Mode mode = BlendModeOf(st.flags);
	const bool stencil = (st.flags & BlitFlags::STENCIL_MASK) && st.stencil.pixels && mode != Mode::None && StencilCovers(st, clipped);
	const bool big = spr->Frame.w > int(maxSide) || spr->Frame.h > int(maxSide);
	// (an unblended true-colour sprite with alpha copies its alpha: into an opaque buffer it is
	// made opaque here, see RecordImage)
	const FBSprite* fbs = dynamic_cast<const FBSprite*>(spr.get());
	const bool rgbaHere = !paletted && ((st.flags & (BlitFlags::GREY | BlitFlags::SEPIA)) || (mode != Mode::None && mode != Mode::Blend && mode != Mode::Add) || (mode == Mode::None && target.opaque && !(fbs && fbs->opaque)));
	// behind a wall: the host masks it where it can, else it is shaded here
	std::shared_ptr<const MaskSnap> mask;
	if (stencil && !big && !rgbaHere && Maskable(mode, paletted, st.dither, target.opaque)) mask = Snapshot(st);
	if ((stencil && !mask) || big || rgbaHere) {
		BlitState here = st;
		if (!stencil) {
			here.flags &= ~BlitFlags::STENCIL_MASK;
			here.stencil = Surface();
		}
		Image image;
		if (ShadeImage(spr, src, dst, clipped, here, tint, target.opaque, image)) RecordImage(target, clipped, std::move(image));
		return;
	}
	// the part of src the clipped rectangle shows (the host mirrors it again)
	const int dx0 = clipped.x - dst.x;
	const int dy0 = clipped.y - dst.y;
	const bool mirrorX = st.flags & BlitFlags::MIRRORX;
	const bool mirrorY = st.flags & BlitFlags::MIRRORY;
	Cmd cmd;
	cmd.op = Op::Sprite;
	cmd.target = target.id;
	cmd.flags = st.flags & ~BlitFlags::STENCIL_MASK;
	cmd.tint = tint;
	cmd.src = Region(mirrorX ? src.x + src.w - dx0 - clipped.w : src.x + dx0, mirrorY ? src.y + src.h - dy0 - clipped.h : src.y + dy0, clipped.w, clipped.h);
	cmd.dst = clipped;
	cmd.sprite = spr;
	cmd.palette = fmt.palette;
	if (cmd.palette) cmd.paletteVersion = cmd.palette->GetVersion().value;
	if (mask) {
		cmd.mask = std::move(mask);
		cmd.maskAt = st.stencilOrigin;
		cmd.dither = st.dither;
		++stats.maskedSprites;
	}
	Record(std::move(cmd));
}

bool Gfx2dRenderer::Maskable(Mode mode, bool paletted, bool dither, bool opaqueTarget) const
{
	if (!masks) return false;
	// dithered: a pixel is hidden whole (the mask's 0 skips it, as the blitters skip a pixel with
	// alpha 0, in every blend mode) or drawn as it is
	if (dither) return true;
	// faded: the mask scales the source's alpha, which only alpha and additive blending read
	// (the colour of the other passes does not follow it)
	if (!paletted) return mode == Mode::Blend || mode == Mode::Add;
	const Gfx2dPasses passes = PassesFor(mode, true, opaqueTarget);
	for (uint8_t p = 0; p < passes.count; ++p) {
		const Gfx2dPass& pass = passes.pass[p];
		if ((pass.blend != GfxBlend::Alpha && pass.blend != GfxBlend::Add) || pass.texel != Texel::Same) return false;
	}
	return true;
}

std::shared_ptr<const Gfx2dRenderer::MaskSnap> Gfx2dRenderer::Snapshot(const BlitState& st)
{
	const Size size(st.stencil.w, st.stencil.h);
	if (size.w <= 0 || size.h <= 0 || size.w > int(maxSide) || size.h > int(maxSide) || !st.stencilId) return nullptr;
	// the one taken of this stencil as it is now, if a frame still holds it
	size_t bytes = 0;
	for (auto it = snaps.begin(); it != snaps.end();) {
		const std::shared_ptr<MaskSnap> s = it->lock();
		if (!s) {
			it = snaps.erase(it);
			continue;
		}
		if (s->id == st.stencilId && s->version == st.stencilVersion && s->shift == st.stencilShift && s->size == size) return s;
		bytes += s->values.size();
		++it;
	}
	const size_t need = size_t(size.w) * size_t(size.h);
	if (snaps.size() >= MaxSnaps || bytes + need > MaxSnapBytes) return nullptr; // shaded here instead
	auto s = std::make_shared<MaskSnap>();
	s->id = st.stencilId;
	s->version = st.stencilVersion;
	s->shift = st.stencilShift;
	s->size = size;
	s->serial = ++snapSerial;
	s->values.resize(need);
	for (int y = 0; y < size.h; ++y) {
		const uint32_t* row = st.stencil.pixels + size_t(y) * size_t(st.stencil.pitch);
		uint8_t* out = &s->values[size_t(y) * size_t(size.w)];
		for (int x = 0; x < size.w; ++x) {
			out[x] = uint8_t(row[x] >> st.stencilShift);
		}
	}
	snaps.push_back(s);
	return s;
}

int32_t Gfx2dRenderer::MaskFor(const MaskSnap& snap, bool dither, const Point& at)
{
	// the blitters dither where the stencil is set by keeping the pixels with (x + y) odd, in the
	// target's coordinates; the host's dither keeps a mask of 255 and skips one of 0, so the
	// checkerboard is in the mask itself, which depends on the parity of where it lies
	const uint8_t parity = dither ? uint8_t((at.x + at.y) & 1) : 0;
	for (MaskTexture& m : maskTextures) {
		if (m.serial == snap.serial && m.dither == dither && m.parity == parity) {
			m.frame = frameNo;
			m.batch = batchNo;
			return m.handle;
		}
	}
	const size_t bytes = snap.values.size();
	while (!maskTextures.empty() && (maskTextures.size() >= MaxMaskTextures || maskBytes + bytes > MaxMaskBytes)) {
		auto lru = std::min_element(maskTextures.begin(), maskTextures.end(), [](const MaskTexture& a, const MaskTexture& b) {
			return a.frame != b.frame ? a.frame < b.frame : a.batch < b.batch;
		});
		// the batch being written draws with it: that batch goes first
		if (lru->batch == batchNo) {
			Submit();
			Begin();
		}
		host.Destroy(KindTexture, uint32_t(lru->handle));
		maskBytes -= lru->bytes;
		targetBytes -= lru->bytes;
		maskTextures.erase(lru);
	}
	std::vector<uint8_t> values(bytes);
	const int w = snap.size.w;
	for (int y = 0; y < snap.size.h; ++y) {
		const uint8_t* in = &snap.values[size_t(y) * size_t(w)];
		uint8_t* out = &values[size_t(y) * size_t(w)];
		for (int x = 0; x < w; ++x) {
			if (dither) {
				out[x] = !in[x] || ((x + y + parity) & 1) ? 255 : 0;
			} else {
				out[x] = uint8_t(255 - in[x]);
			}
		}
	}
	int32_t handle = host.TextureCreate(uint32_t(w), uint32_t(snap.size.h), FormatAlpha8, values.data());
	while (handle == ErrLimit && MakeRoom(0)) {
		handle = host.TextureCreate(uint32_t(w), uint32_t(snap.size.h), FormatAlpha8, values.data());
	}
	if (handle <= 0) {
		LogError("a wall mask", handle);
		return 0;
	}
	++stats.maskUploads;
	stats.uploadBytes += bytes;
	MaskTexture m;
	m.serial = snap.serial;
	m.dither = dither;
	m.parity = parity;
	m.handle = handle;
	m.bytes = bytes;
	m.frame = frameNo;
	m.batch = batchNo;
	maskTextures.push_back(m);
	maskBytes += bytes;
	targetBytes += bytes;
	return handle;
}

void Gfx2dRenderer::BufferBlit(FBBuffer& target, FBBuffer& from, const Region& src, const Region& dst, const Region& clipped, BlitFlags flags, const Color& tint)
{
	if (dead || from.id == target.id) return;
	Track(target);
	const int dx0 = clipped.x - dst.x;
	const int dy0 = clipped.y - dst.y;
	const Region part(src.x + dx0, src.y + dy0, clipped.w, clipped.h);
	if (from.cpu) {
		// a buffer with pixels (never drawn in practice): its pixels as an image
		const Region in = part.Intersect(Region(Point(), from.Size()));
		if (in != part) return;
		Image image;
		image.size = part.size;
		image.passes.pass[0] = { from.opaque ? GfxBlend::None : GfxBlend::Alpha, Texel::Same };
		image.pixels[0].resize(size_t(part.w) * size_t(part.h));
		for (int y = 0; y < part.h; ++y) {
			memcpy(&image.pixels[0][size_t(y) * size_t(part.w)], &from.pixels[size_t(part.y + y) * size_t(from.Size().w) + size_t(part.x)], size_t(part.w) * 4);
		}
		RecordImage(target, clipped, std::move(image));
		return;
	}
	Track(from);
	Cmd cmd;
	cmd.op = Op::BufferBlit;
	cmd.target = target.id;
	cmd.aux = from.id;
	cmd.flags = flags & ~BlitFlags::STENCIL_MASK;
	cmd.tint = tint;
	cmd.shade = from.opaque ? Shade::None : Shade::Blend;
	cmd.src = part;
	cmd.dst = clipped;
	Record(std::move(cmd));
}

void Gfx2dRenderer::Stretch(FBBuffer& target, FBBuffer& from)
{
	if (dead || from.id == target.id || from.cpu) return;
	Track(target);
	Track(from);
	Cmd cmd;
	cmd.op = Op::Stretch;
	cmd.target = target.id;
	cmd.aux = from.id;
	cmd.src = Region(Point(), from.Size());
	cmd.dst = Region(Point(), target.Size());
	Record(std::move(cmd));
}

void Gfx2dRenderer::Fill(FBBuffer& target, const std::vector<Region>& rects, const Color& color, Shade mode)
{
	if (dead) return;
	Track(target);
	Cmd cmd;
	cmd.op = Op::Fill;
	cmd.target = target.id;
	cmd.shade = mode;
	cmd.tint = color;
	cmd.aux = uint32_t(pending.rects.size());
	for (const Region& r : rects) {
		if (!r.size.IsInvalid()) pending.rects.push_back(r);
	}
	cmd.count = uint32_t(pending.rects.size() - cmd.aux);
	if (cmd.count) Record(std::move(cmd));
}

void Gfx2dRenderer::Clear(FBBuffer& target, const Region& r)
{
	if (dead) return;
	Track(target);
	Cmd cmd;
	cmd.op = Op::Clear;
	cmd.target = target.id;
	cmd.dst = r;
	Record(std::move(cmd));
}

void Gfx2dRenderer::Copy(FBBuffer& target, const Region& r, std::vector<uint32_t>&& rgba)
{
	if (dead || rgba.size() != size_t(r.w) * size_t(r.h)) return;
	Track(target);
	Image image;
	image.size = r.size;
	image.passes.pass[0] = { GfxBlend::None, Texel::Same };
	image.pixels[0] = std::move(rgba);
	RecordImage(target, r, std::move(image));
}

void Gfx2dRenderer::Compose(const std::deque<VideoBuffer*>& toDraw, const Size& engine)
{
	if (dead) return;
	Composition c;
	c.engine = engine;
	for (VideoBuffer* vb : toDraw) {
		const FBBuffer& buf = static_cast<const FBBuffer&>(*vb);
		if (buf.cpu) continue; // stencils are never shown
		Track(buf);
		ComposeItem item;
		item.id = buf.id;
		item.rect = buf.Rect();
		item.dirty = buf.dirty;
		item.opaque = buf.opaque;
		c.items.push_back(item);
	}
	Cmd cmd;
	cmd.op = Op::Compose;
	Record(std::move(cmd));
	pending.cmds.back().aux = uint32_t(pending.compositions.size());
	pending.compositions.push_back(std::move(c));
}

void Gfx2dRenderer::BufferGone(uint32_t id)
{
	++pixelChanges;
	const auto it = buffers.find(id);
	if (it == buffers.end()) return;
	if (it->second.handle > 0) {
		doomed.emplace_back(KindTexture, it->second.handle);
		targetBytes -= size_t(it->second.size.w) * size_t(it->second.size.h) * 4;
		--targetCount;
	}
	buffers.erase(it);
}

void Gfx2dRenderer::PixelsGone(const void* pixels)
{
	if (!pixels) return;
	++pixelChanges;
	const auto range = byPixels.equal_range(pixels);
	if (range.first == range.second) return;
	for (auto it = range.first; it != range.second; ++it) {
		const int32_t handle = textures.Remove(it->second);
		if (handle > 0) doomed.emplace_back(KindTexture, handle);
	}
	byPixels.erase(range.first, range.second);
}

void Gfx2dRenderer::DestroyQueued()
{
	for (const auto& d : doomed) {
		host.Destroy(d.first, uint32_t(d.second));
	}
	doomed.clear();
}

void Gfx2dRenderer::LogError(const char* what, int32_t code)
{
	++stats.errors;
	if (code == ErrDevice) {
		dead = true;
		Log(ERROR, "Gfx2d", "the host's 2D service stopped ({}): the picture stays as it is", what);
		return;
	}
	if (errorsLogged >= 20) return;
	++errorsLogged;
	char text[256] {};
	const int32_t n = host.LastError(text, sizeof(text) - 1);
	Log(WARNING, "Gfx2d", "{} failed ({}): {}", what, code, n > 0 ? std::string(text, size_t(std::min<int32_t>(n, sizeof(text) - 1))) : std::string());
}

// ---------------------------------------------------------------- frames

bool Gfx2dRenderer::Composition::operator==(const Composition& other) const
{
	if (engine != other.engine || items.size() != other.items.size()) return false;
	for (size_t i = 0; i < items.size(); ++i) {
		const ComposeItem& a = items[i];
		const ComposeItem& b = other.items[i];
		// the dirty parts change only with draws, which the frame's changed parts have
		if (a.id != b.id || a.rect != b.rect || a.opaque != b.opaque) return false;
	}
	return true;
}

void Gfx2dRenderer::Flush()
{
	if (dead || !host.CallsAllowed()) return;
	// nothing drawn since the last frame (or the same draws again), composed the same way on the
	// same screen: the screen shows it already (a menu, an open window over a paused game), so
	// nothing of it is sent
	if (shownValid && doomed.empty() && !pending.compositions.empty() && pending.compositions.back() == shown && host.Screen() == shownScreen &&
	    (std::all_of(pending.cmds.begin(), pending.cmds.end(), [](const Cmd& cmd) { return cmd.op == Op::Compose; }) || RepeatsShown())) {
		pending.Clear();
		pixelChanges = 0;
		++stats.unchanged;
		// still a frame for the host to show: one transparent pixel, which leaves the screen as it
		// is (a render that draws nothing presents nothing, and tools that read the frame, like
		// valhalla run's screenshots, then find none)
		Begin();
		Prepare(0, GfxBlend::Alpha, AnyPalette, 40);
		FillRect(Region(0, 0, 1, 1), 0);
		Submit();
		return;
	}
	pixelChanges = 0;
	DestroyQueued();
	++frameNo;
	++stats.frames;
	stats.commands = 0;
	stats.batchBytes = 0;
	composed = false;
	const uint64_t errorsBefore = stats.errors;
	atlasPen = Point();
	atlasRow = 0;
	Begin();
	size_t lastComposition = pending.cmds.size();
	for (size_t i = pending.cmds.size(); i-- > 0;) {
		if (pending.cmds[i].op == Op::Compose) {
			lastComposition = i;
			break;
		}
	}
	for (size_t i = 0; i < pending.cmds.size() && !dead; ++i) {
		const Cmd& cmd = pending.cmds[i];
		// only the last composition shows: the others were frames nobody saw
		if (cmd.op == Op::Compose && i != lastComposition) continue;
		if (cmd.op == Op::Compose) {
			DrawComposition(pending.compositions[cmd.aux], &pending.changed);
			continue;
		}
		Translate(cmd, pending, false);
	}
	Submit();
	shownValid = false;
	if (composed && !dead) {
		const Composition& c = pending.compositions[pending.cmds[lastComposition].aux];
		shownScreen = host.Screen();
		host.Presented(shownScreen, c.engine, lastFit);
		shown = c;
		shownValid = stats.errors == errorsBefore;
	}
	stats.liveTextures = textures.live;
	stats.liveTextureBytes = textures.bytes;
	stats.livePalettes = palettes.live;
	stats.targets = targetCount;
	stats.targetBytes = targetBytes;
	stats.liveMasks = uint32_t(maskTextures.size());
	// the frame stays for screenshots (Replay) until the next one
	std::swap(last, pending);
	pending.Clear();
	dropped = false;
}

bool Gfx2dRenderer::RepeatsShown() const
{
	// what the draws read may have changed in place (a sprite unlocked, a palette edited)
	if (pixelChanges || !pending.images.empty() || !last.images.empty()) return false;
	const auto same = [](const Frame& fa, const Cmd& a, const Frame& fb, const Cmd& b) {
		if (a.op != b.op || a.shade != b.shade || a.target != b.target || a.count != b.count || a.flags != b.flags || a.tint != b.tint || a.src != b.src ||
		    a.dst != b.dst || a.sprite.get() != b.sprite.get() || a.palette.get() != b.palette.get() || a.paletteVersion != b.paletteVersion ||
		    a.mask.get() != b.mask.get() || a.maskAt != b.maskAt || a.dither != b.dither) {
			return false;
		}
		if (a.op == Op::Fill) {
			for (uint32_t i = 0; i < a.count; ++i) {
				if (fa.rects[a.aux + i] != fb.rects[b.aux + i]) return false;
			}
		} else if (a.op != Op::Compose && a.aux != b.aux) {
			return false; // the source buffer
		}
		return true;
	};
	if (pending.cmds.size() != last.cmds.size()) return false;
	// each draw lands in a part of its buffer the frame cleared first, so drawing it again gives
	// the same pixels (blending onto what the last frame left would not)
	std::vector<std::pair<uint32_t, Region>> cleared;
	const auto inCleared = [&cleared](uint32_t target, const Region& r) {
		if (r.size.IsInvalid()) return true;
		return std::any_of(cleared.begin(), cleared.end(), [&](const auto& c) { return c.first == target && c.second.RectInside(r); });
	};
	for (size_t i = 0; i < pending.cmds.size(); ++i) {
		const Cmd& cmd = pending.cmds[i];
		if (!same(pending, cmd, last, last.cmds[i])) return false;
		switch (cmd.op) {
			case Op::Compose:
				break;
			case Op::Clear:
				if (cleared.size() >= 64) return false;
				cleared.emplace_back(cmd.target, cmd.dst);
				break;
			case Op::Fill:
				for (uint32_t r = 0; r < cmd.count; ++r) {
					if (!inCleared(cmd.target, pending.rects[cmd.aux + r])) return false;
				}
				break;
			default:
				if (!inCleared(cmd.target, cmd.dst)) return false;
				break;
		}
	}
	return true;
}

void Gfx2dRenderer::Translate(const Cmd& cmd, Frame& frame, bool)
{
	switch (cmd.op) {
		case Op::Sprite:
			DrawSpriteCmd(cmd);
			break;
		case Op::BufferBlit:
		case Op::Stretch:
			DrawBufferCmd(cmd);
			break;
		case Op::Fill:
			{
				const int32_t target = TargetHandle(cmd.target);
				if (target <= 0) break;
				GfxBlend blend = GfxBlend::None;
				Color c = cmd.tint;
				const auto buf = buffers.find(cmd.target);
				if (cmd.shade == Shade::None && buf != buffers.end() && buf->second.opaque) c.a = 255; // its alpha is never shown
				if (cmd.shade == Shade::Blend) {
					blend = GfxBlend::Alpha;
				} else if (cmd.shade == Shade::Half) {
					blend = GfxBlend::Alpha;
					c.a = uint8_t(c.a / 2u);
				} else if (cmd.shade == Shade::Tint) {
					blend = GfxBlend::Mod;
				}
				const uint32_t color = Pack(c);
				for (uint32_t i = 0; i < cmd.count; ++i) {
					Prepare(uint32_t(target), blend, AnyPalette, 40);
					FillRect(frame.rects[cmd.aux + i], color);
				}
				break;
			}
		case Op::Clear:
			{
				const auto it = buffers.find(cmd.target);
				if (it == buffers.end()) break;
				// a target not made yet is clear already
				if (it->second.handle <= 0) break;
				const int32_t target = it->second.handle;
				const uint32_t clear = it->second.opaque ? 0xFF000000 : 0;
				if (cmd.dst == Region(Point(), it->second.size)) {
					Prepare(uint32_t(target), stateBlend, AnyPalette, 16);
					ClearTarget(clear);
				} else {
					Prepare(uint32_t(target), GfxBlend::None, AnyPalette, 40);
					FillRect(cmd.dst, clear);
				}
				break;
			}
		case Op::Image:
			{
				const int32_t target = TargetHandle(cmd.target);
				if (target > 0) DrawImage(uint32_t(target), cmd.dst, frame.images[cmd.aux]);
				break;
			}
		case Op::Compose:
			DrawComposition(frame.compositions[cmd.aux], nullptr);
			break;
	}
}

void Gfx2dRenderer::DrawSpriteCmd(const Cmd& cmd)
{
	const Sprite2D& spr = *cmd.sprite;
	const int32_t target = TargetHandle(cmd.target);
	if (target <= 0) return;
	const Mode mode = BlendModeOf(cmd.flags);
	const uint32_t flip = ((cmd.flags & BlitFlags::MIRRORX) ? 1u : 0u) | ((cmd.flags & BlitFlags::MIRRORY) ? 2u : 0u);
	const float dx = float(cmd.dst.x);
	const float dy = float(cmd.dst.y);
	const float dw = float(cmd.dst.w);
	const float dh = float(cmd.dst.h);
	if (spr.Format().Bpp == 1) {
		const int32_t tex = TextureFor(spr, true);
		if (tex <= 0) return;
		// (made before the batch state is set: making room for it may hand the batch over)
		const int32_t mask = cmd.mask ? MaskFor(*cmd.mask, cmd.dither, cmd.maskAt) : 0;
		const auto buf = buffers.find(cmd.target);
		const Gfx2dPasses passes = PassesFor(mode, true, buf == buffers.end() || buf->second.opaque);
		for (uint8_t p = 0; p < passes.count; ++p) {
			const int32_t pal = PaletteFor(spr, cmd.palette, cmd.flags, cmd.tint, passes.pass[p].texel);
			if (pal <= 0) return;
			Prepare(uint32_t(target), passes.pass[p].blend, uint32_t(pal), 64, mask, cmd.maskAt, cmd.dither);
			DrawQuad(tex, cmd.src, dx, dy, dw, dh, White, flip);
		}
		return;
	}
	const int32_t tex = TextureFor(spr, false);
	if (tex <= 0) return;
	const int32_t mask = cmd.mask ? MaskFor(*cmd.mask, cmd.dither, cmd.maskAt) : 0;
	// what the software driver does with an RGBA8 sprite (Blitter.h Blit): the colour tint, an
	// alpha from the tint and half transparency; mode none ignores both alphas
	uint32_t alpha = (cmd.flags & BlitFlags::ALPHA_MOD) ? cmd.tint.a : 255;
	if (cmd.flags & BlitFlags::HALFTRANS) alpha /= 2;
	GfxBlend blend = GfxBlend::Alpha;
	if (mode == Mode::None) {
		blend = GfxBlend::None;
		alpha = 255;
	} else if (mode == Mode::Add) {
		blend = GfxBlend::Add;
	} else {
		// (a masked one blends: its alpha is the mask's)
		const FBSprite* fbs = dynamic_cast<const FBSprite*>(&spr);
		if (fbs && fbs->opaque && alpha == 255 && !mask) blend = GfxBlend::None;
	}
	const Color tint = (cmd.flags & BlitFlags::COLOR_MOD) ? Color(cmd.tint.r, cmd.tint.g, cmd.tint.b, uint8_t(alpha)) : Color(255, 255, 255, uint8_t(alpha));
	Prepare(uint32_t(target), blend, AnyPalette, 64, mask, cmd.maskAt, cmd.dither);
	DrawQuad(tex, cmd.src, dx, dy, dw, dh, Pack(tint), flip);
}

void Gfx2dRenderer::DrawBufferCmd(const Cmd& cmd)
{
	const auto from = buffers.find(cmd.aux);
	if (from == buffers.end() || from->second.handle <= 0) return; // never drawn: nothing to copy
	const int32_t source = from->second.handle;
	const int32_t target = TargetHandle(cmd.target);
	if (target <= 0 || target == source) return;
	if (cmd.op == Op::Stretch) {
		Prepare(uint32_t(target), GfxBlend::None, AnyPalette, 64);
		DrawQuad(source, cmd.src, float(cmd.dst.x), float(cmd.dst.y), float(cmd.dst.w), float(cmd.dst.h), White, 0);
		return;
	}
	const Mode mode = BlendModeOf(cmd.flags);
	uint32_t alpha = (cmd.flags & BlitFlags::ALPHA_MOD) ? cmd.tint.a : 255;
	if (cmd.flags & BlitFlags::HALFTRANS) alpha /= 2;
	GfxBlend blend = GfxBlend::Alpha;
	if (mode == Mode::None || (cmd.shade == Shade::None && alpha == 255 && mode == Mode::Blend)) {
		blend = GfxBlend::None;
		alpha = mode == Mode::None ? 255 : alpha;
	} else if (mode == Mode::Add) {
		blend = GfxBlend::Add;
	}
	const Color tint = (cmd.flags & BlitFlags::COLOR_MOD) ? Color(cmd.tint.r, cmd.tint.g, cmd.tint.b, uint8_t(alpha)) : Color(255, 255, 255, uint8_t(alpha));
	Prepare(uint32_t(target), blend, AnyPalette, 64);
	DrawQuad(source, cmd.src, float(cmd.dst.x), float(cmd.dst.y), float(cmd.dst.w), float(cmd.dst.h), Pack(tint), 0);
}

void Gfx2dRenderer::DrawImage(uint32_t target, const Region& dst, const Image& image)
{
	const int w = image.size.w;
	const int h = image.size.h;
	if (w <= 0 || h <= 0 || atlasSide <= 0) return;
	// in tiles of at most the atlas's side
	for (int ty = 0; ty < h; ty += atlasSide) {
		for (int tx = 0; tx < w; tx += atlasSide) {
			const Size tile(std::min(atlasSide, w - tx), std::min(atlasSide, h - ty));
			for (uint8_t p = 0; p < image.passes.count; ++p) {
				Point at;
				if (!AtlasRoom(tile, at)) return;
				const uint32_t* data = image.pixels[p].data() + size_t(ty) * size_t(w) + size_t(tx);
				const size_t stride = size_t(w) * 4;
				const size_t bytes = (size_t(tile.h) - 1) * stride + size_t(tile.w) * 4;
				const int32_t r = host.TextureUpdate(uint32_t(atlas), uint32_t(at.x), uint32_t(at.y), uint32_t(tile.w), uint32_t(tile.h), data, bytes, uint32_t(stride));
				if (r < 0) {
					LogError("an image", r);
					return;
				}
				stats.uploadBytes += uint64_t(tile.w) * uint64_t(tile.h) * 4;
				Prepare(target, image.passes.pass[p].blend, AnyPalette, 64);
				DrawQuad(atlas, Region(at, tile), float(dst.x + tx), float(dst.y + ty), float(tile.w), float(tile.h), White, 0);
			}
		}
	}
}

void Gfx2dRenderer::DrawComposition(const Composition& c, const std::unordered_map<uint32_t, Region>* changed)
{
	const Size screen = host.Screen();
	if (screen.w <= 0 || screen.h <= 0 || c.engine.w <= 0 || c.engine.h <= 0) return;
	// the engine's screen on the host's: as large as fits, centred (as the host fits a
	// presented framebuffer), nearest neighbour
	float k = 1.0F;
	float ox = 0.0F;
	float oy = 0.0F;
	if (c.engine != screen) {
		k = std::min(float(screen.w) / float(c.engine.w), float(screen.h) / float(c.engine.h));
		ox = std::floor((float(screen.w) - float(c.engine.w) * k) * 0.5F);
		oy = std::floor((float(screen.h) - float(c.engine.h) * k) * 0.5F);
	}
	lastFit = Region(int(ox), int(oy), int(std::lround(float(c.engine.w) * k)), int(std::lround(float(c.engine.h) * k)));
	composed = true;

	// the screen keeps what the last frame put there: when the buffers lie as they did, only
	// what changed in them is composed again (clipped to it), else all of it
	std::vector<Region> parts;
	bool whole = !changed || !shownValid || !(c == shown) || screen != shownScreen;
	if (!whole) {
		const Region onScreen(Point(), screen);
		int64_t area = 0;
		for (const ComposeItem& item : c.items) {
			const auto it = changed->find(item.id);
			if (it == changed->end()) continue;
			const Region r = Region(it->second.origin + item.rect.origin, it->second.size).Intersect(item.rect).Intersect(Region(Point(), c.engine));
			if (r.size.IsInvalid()) continue;
			// in screen pixels, every pixel the scaled rectangle touches
			const int x0 = int(std::floor(ox + float(r.x) * k));
			const int y0 = int(std::floor(oy + float(r.y) * k));
			const int x1 = int(std::ceil(ox + float(r.x + r.w) * k));
			const int y1 = int(std::ceil(oy + float(r.y + r.h) * k));
			Region part = Region(x0, y0, x1 - x0, y1 - y0).Intersect(onScreen);
			if (part.size.IsInvalid()) continue;
			// overlapping parts merge (a few clipped passes, never many)
			for (auto p = parts.begin(); p != parts.end();) {
				if (!p->Intersect(part).size.IsInvalid() || parts.size() >= 8) {
					part = Region::RegionEnclosingRegions(part, *p);
					p = parts.erase(p);
				} else {
					++p;
				}
			}
			parts.push_back(part);
		}
		for (const Region& p : parts) {
			area += int64_t(p.w) * p.h;
		}
		// nothing changed on the screen: it stays; much changed: all of it again
		if (parts.empty()) return;
		whole = area * 2 > int64_t(screen.w) * screen.h;
	}
	if (whole) {
		parts.assign(1, Region(Point(), screen));
		stats.composedPixels += uint64_t(screen.w) * uint64_t(screen.h);
	} else {
		for (const Region& p : parts) {
			stats.composedPixels += uint64_t(p.w) * uint64_t(p.h);
		}
	}

	const bool exact = c.engine == screen;
	const bool covered = exact && !c.items.empty() && c.items.front().opaque && c.items.front().rect.Intersect(Region(Point(), c.engine)).size == c.engine;
	for (const Region& clip : parts) {
		if (!whole) {
			clipOn = true;
			clipRect = clip;
		}
		if (!covered) {
			if (whole) {
				Prepare(0, stateBlend, AnyPalette, 16);
				ClearTarget(0xFF000000);
			} else {
				Prepare(0, GfxBlend::None, AnyPalette, 40);
				FillRect(clip, 0xFF000000);
			}
		}
		for (const ComposeItem& item : c.items) {
			const auto it = buffers.find(item.id);
			if (it == buffers.end() || it->second.handle <= 0) {
				// nothing drawn in it yet: an opaque buffer still covers its part with black (as
				// the blitters compose a cleared one), else what the screen had would show through
				if (item.opaque) {
					const Region r = item.rect.Intersect(Region(Point(), c.engine));
					if (r.size.IsInvalid()) continue;
					const int x0 = int(std::floor(ox + float(r.x) * k));
					const int y0 = int(std::floor(oy + float(r.y) * k));
					const int x1 = int(std::ceil(ox + float(r.x + r.w) * k));
					const int y1 = int(std::ceil(oy + float(r.y + r.h) * k));
					Prepare(0, GfxBlend::None, AnyPalette, 40);
					FillRect(Region(x0, y0, x1 - x0, y1 - y0), 0xFF000000);
				}
				continue;
			}
			Region part = item.opaque ? Region(Point(), item.rect.size) : item.dirty;
			part = part.Intersect(Region(Point(), it->second.size));
			if (part.size.IsInvalid()) continue;
			const float x = ox + float(item.rect.x + part.x) * k;
			const float y = oy + float(item.rect.y + part.y) * k;
			Prepare(0, item.opaque ? GfxBlend::None : GfxBlend::Alpha, AnyPalette, 64);
			DrawQuad(it->second.handle, part, x, y, float(part.w) * k, float(part.h) * k, White, 0);
		}
	}
	clipOn = false;
}

int32_t Gfx2dRenderer::TargetHandle(uint32_t id)
{
	const auto it = buffers.find(id);
	if (it == buffers.end()) return 0;
	Buffer& b = it->second;
	if (b.handle > 0 || b.failed) return b.handle;
	if (b.size.w <= 0 || b.size.h <= 0 || b.size.w > int(maxSide) || b.size.h > int(maxSide)) {
		b.failed = true;
		Log(WARNING, "Gfx2d", "a {}x{} buffer is larger than the host's textures: not drawn", b.size.w, b.size.h);
		return 0;
	}
	const size_t bytes = size_t(b.size.w) * size_t(b.size.h) * 4;
	int32_t handle = host.TextureCreate(uint32_t(b.size.w), uint32_t(b.size.h), FormatRGBA8 | RenderTarget, nullptr);
	while (handle == ErrLimit && MakeRoom(0)) {
		handle = host.TextureCreate(uint32_t(b.size.w), uint32_t(b.size.h), FormatRGBA8 | RenderTarget, nullptr);
	}
	if (handle <= 0) {
		b.failed = true;
		LogError("a render target", handle);
		return 0;
	}
	b.handle = handle;
	// a new target is transparent black: an opaque one starts opaque black (its alpha stays 255)
	if (b.opaque) freshTargets.push_back(handle);
	targetBytes += bytes;
	++targetCount;
	return handle;
}

bool Gfx2dRenderer::MakeRoom(size_t bytes)
{
	// bytes 0: the host refused a texture (ErrLimit): one entry this frame does not use goes;
	// otherwise as many as the cache's own budget wants gone for bytes more
	const auto over = [this, bytes]() {
		return textures.bytes + bytes > textureBudget || textures.live + 1 > textureCount;
	};
	bool freed = false;
	while (textures.tail && (bytes == 0 ? !freed : over())) {
		const uint32_t i = textures.tail - 1;
		// the least recently used is in use by this frame: so is every other
		if (textures.entries[i].frame == frameNo) break;
		const void* px = textures.entries[i].pixels;
		const int32_t handle = textures.Remove(i);
		const auto range = byPixels.equal_range(px);
		for (auto it = range.first; it != range.second; ++it) {
			if (it->second == i) {
				byPixels.erase(it);
				break;
			}
		}
		if (handle > 0) host.Destroy(KindTexture, uint32_t(handle));
		++stats.evictions;
		freed = true;
	}
	return bytes == 0 ? freed : !over();
}

int32_t Gfx2dRenderer::TextureFor(const Sprite2D& spr, bool indexed)
{
	const FBSprite* fbs = dynamic_cast<const FBSprite*>(&spr);
	if (!fbs) return 0;
	const void* own = spr.LockSprite(); // the name: copies share it
	const void* data = fbs->TexturePixels();
	if (!own || !data) return 0;
	const uint32_t w = uint32_t(spr.Frame.w);
	const uint32_t h = uint32_t(spr.Frame.h);
	if (w == 0 || h == 0 || w > maxSide || h > maxSide) return 0;
	// the memo: this sprite's entry, if it is still the one for these pixels
	if (fbs->gfxTexture) {
		const uint32_t i = fbs->gfxTexture - 1;
		if (i < textures.entries.size()) {
			const Entry& e = textures.entries[i];
			if (e.live && e.gen == fbs->gfxTextureGen && e.pixels == own && e.key[1] == (uint64_t(w) << 32 | h) && e.key[2] == uint64_t(indexed)) {
				textures.Use(i, frameNo);
				return e.handle;
			}
		}
	}
	const std::array<uint64_t, 3> key { uint64_t(reinterpret_cast<uintptr_t>(own)), uint64_t(w) << 32 | h, uint64_t(indexed) };
	if (const uint32_t found = textures.Find(key)) {
		const uint32_t i = found - 1;
		textures.Use(i, frameNo);
		fbs->gfxTexture = i + 1;
		fbs->gfxTextureGen = textures.entries[i].gen;
		return textures.entries[i].handle;
	}
	const size_t bytes = size_t(w) * size_t(h) * (indexed ? 1 : 4);
	MakeRoom(bytes);
	int32_t handle = host.TextureCreate(w, h, indexed ? FormatIndex8 : FormatRGBA8, data);
	while (handle == ErrLimit && MakeRoom(0)) {
		handle = host.TextureCreate(w, h, indexed ? FormatIndex8 : FormatRGBA8, data);
	}
	if (handle <= 0) {
		LogError("a texture", handle);
		return 0;
	}
	++stats.textureUploads;
	stats.uploadBytes += bytes;
	const uint32_t i = textures.Add(key, handle, bytes, frameNo);
	textures.entries[i].pixels = own;
	byPixels.emplace(own, i);
	fbs->gfxTexture = i + 1;
	fbs->gfxTextureGen = textures.entries[i].gen;
	return handle;
}

int32_t Gfx2dRenderer::PaletteFor(const Sprite2D& spr, const Holder<Palette>& pal, BlitFlags flags, const Color& tint, Texel texel)
{
	const PixelFormat& fmt = spr.Format();
	if (!pal) return 0;
	// the software driver's colour table (FBSpriteSource), then the pass's texels
	BlitFlags shade = flags & (BlitFlags::GREY | BlitFlags::SEPIA | BlitFlags::COLOR_MOD | BlitFlags::ALPHA_MOD);
	if (shade & BlitFlags::GREY) shade &= ~BlitFlags::SEPIA;
	if (flags & (BlitFlags::ONE_MINUS_DST | BlitFlags::DST | BlitFlags::SRC)) shade |= BlitFlags(0x40000000); // entry 0 black
	const bool half = flags & BlitFlags::HALFTRANS;
	const uint32_t tintKey = (shade & (BlitFlags::COLOR_MOD | BlitFlags::ALPHA_MOD)) ? tint.Packed() : 0;
	const int colorKey = fmt.HasColorKey ? int(fmt.ColorKey & 0xFF) : -1;
	const std::array<uint64_t, 3> key { uint64_t(reinterpret_cast<uintptr_t>(pal.get())), uint64_t(pal->GetVersion().value) << 32 | uint32_t(shade),
					    uint64_t(tintKey) << 32 | uint64_t(colorKey + 1) << 16 | uint64_t(uint8_t(texel)) << 8 | uint64_t(half) };
	const FBSprite* fbs = dynamic_cast<const FBSprite*>(&spr);
	if (fbs && fbs->gfxPalette) {
		const uint32_t i = fbs->gfxPalette - 1;
		if (i < palettes.entries.size()) {
			const Entry& e = palettes.entries[i];
			if (e.live && e.gen == fbs->gfxPaletteGen && e.key[0] == key[0] && e.key[1] == key[1] && e.key[2] == key[2]) {
				palettes.Use(i, frameNo);
				return e.handle;
			}
		}
	}
	if (const uint32_t found = palettes.Find(key)) {
		const uint32_t i = found - 1;
		palettes.Use(i, frameNo);
		if (fbs) {
			fbs->gfxPalette = i + 1;
			fbs->gfxPaletteGen = palettes.entries[i].gen;
		}
		return palettes.entries[i].handle;
	}
	// room: the least recently used palette this frame does not need
	while (palettes.live >= paletteCount && palettes.tail) {
		const uint32_t i = palettes.tail - 1;
		if (palettes.entries[i].frame == frameNo) break;
		const int32_t handle = palettes.Remove(i);
		if (handle > 0) host.Destroy(KindPalette, uint32_t(handle));
		++stats.evictions;
	}
	uint32_t lut[256];
	BuildColors(*pal, shade, tint, colorKey, lut);
	uint32_t entries[256];
	for (int i = 0; i < 256; ++i) {
		const uint32_t a = lut[i] >> 24;
		const uint32_t effective = half ? Div255(a * 127) : a;
		entries[i] = PassTexel(texel, lut[i], texel == Texel::OpaqueKey ? a : effective);
	}
	const int32_t handle = host.PaletteCreate(entries, 256);
	if (handle <= 0) {
		LogError("a palette", handle);
		return 0;
	}
	++stats.paletteUploads;
	const uint32_t i = palettes.Add(key, handle, 1024, frameNo);
	palettes.entries[i].palette = pal;
	if (fbs) {
		fbs->gfxPalette = i + 1;
		fbs->gfxPaletteGen = palettes.entries[i].gen;
	}
	return handle;
}

bool Gfx2dRenderer::AtlasRoom(const Size& size, Point& at)
{
	if (atlasFailed) return false;
	if (atlas <= 0) {
		const size_t bytes = size_t(atlasSide) * size_t(atlasSide) * 4;
		MakeRoom(bytes);
		atlas = host.TextureCreate(uint32_t(atlasSide), uint32_t(atlasSide), FormatRGBA8, nullptr);
		if (atlas <= 0) {
			atlasFailed = true;
			LogError("the image atlas", atlas);
			return false;
		}
		targetBytes += bytes;
	}
	if (size.w > atlasSide || size.h > atlasSide) return false;
	if (atlasPen.x + size.w > atlasSide) {
		atlasPen.x = 0;
		atlasPen.y += atlasRow;
		atlasRow = 0;
	}
	if (atlasPen.y + size.h > atlasSide) {
		// full: what was drawn from it goes first, then it is filled again
		Submit();
		Begin();
		atlasPen = Point();
		atlasRow = 0;
	}
	at = atlasPen;
	atlasPen.x += size.w;
	atlasRow = std::max(atlasRow, size.h);
	return true;
}

// ---------------------------------------------------------------- the batch

void Gfx2dRenderer::Begin()
{
	len = 16;
	count = 0;
	quads = 0;
	stateTarget = 0;
	stateBlend = GfxBlend::Alpha;
	statePalette = 0;
	stateClipOn = false;
	stateMask = 0; // every batch starts without a mask
	runAt = 0;
	++batchNo;
}

void Gfx2dRenderer::Submit()
{
	CloseRun();
	if (count == 0) return;
	const uint32_t header[4] = { BatchMagic, 1, count, uint32_t(len) };
	memcpy(mem, header, sizeof(header));
	const int32_t r = host.Batch(mem, len);
	++stats.batches;
	stats.commands += count;
	stats.batchBytes += len;
	if (r < 0) LogError("a batch", r);
	len = 16;
	count = 0;
	quads = 0;
}

void Gfx2dRenderer::Need(size_t bytes)
{
	if (len + bytes > cap || quads + 2 > MaxQuads) {
		Submit();
		Begin();
	}
}

void Gfx2dRenderer::Put32(uint32_t v)
{
	memcpy(mem + len, &v, 4);
	len += 4;
}

void Gfx2dRenderer::PutF(float v)
{
	memcpy(mem + len, &v, 4);
	len += 4;
}

size_t Gfx2dRenderer::Command(uint16_t op, uint16_t flags, size_t payload)
{
	const size_t at = len;
	const uint32_t head = uint32_t(op) | uint32_t(flags) << 16;
	Put32(head);
	Put32(uint32_t(8 + payload));
	++count;
	return at;
}

void Gfx2dRenderer::CloseRun()
{
	if (!runAt) return;
	const uint32_t size = uint32_t(len - runAt);
	memcpy(mem + runAt + 4, &size, 4);
	// the count follows the texture (DRAW_SPRITES) or opens the payload (FILL_RECTS)
	memcpy(mem + runAt + (runOp == OpDrawSprites ? 12 : 8), &runN, 4);
	runAt = 0;
}

void Gfx2dRenderer::SetTarget(uint32_t handle)
{
	if (handle == stateTarget) return;
	CloseRun();
	Command(OpSetTarget, 0, 4);
	Put32(handle);
	stateTarget = handle;
}

void Gfx2dRenderer::SetBlend(GfxBlend blend)
{
	if (blend == stateBlend) return;
	CloseRun();
	Command(OpSetBlend, 0, 4);
	Put32(uint32_t(blend));
	stateBlend = blend;
}

void Gfx2dRenderer::SetPalette(uint32_t palette)
{
	if (palette == AnyPalette || palette == statePalette) return;
	CloseRun();
	Command(OpSetPalette, 0, 4);
	Put32(palette);
	statePalette = palette;
}

void Gfx2dRenderer::Prepare(uint32_t target, GfxBlend blend, uint32_t palette, size_t drawBytes, int32_t mask, const Point& maskAt, bool dither)
{
	Need(drawBytes + 3 * 12 + 24 + 16 + 16 + 20);
	SetTarget(target);
	if (!freshTargets.empty()) {
		const auto fresh = std::find(freshTargets.begin(), freshTargets.end(), int32_t(target));
		if (fresh != freshTargets.end()) {
			freshTargets.erase(fresh);
			ClearTarget(0xFF000000);
		}
	}
	SetBlend(blend);
	SetPalette(palette);
	SetClip();
	SetMask(mask, maskAt, dither);
}

void Gfx2dRenderer::SetMask(int32_t tex, const Point& at, bool dither)
{
	if (tex <= 0) {
		if (!stateMask) return;
		CloseRun();
		Command(OpSetMask, MaskNone, 12);
		Put32(0);
		Put32(0);
		Put32(0);
		stateMask = 0;
		return;
	}
	// the batch being written draws with it (MaskFor keeps it until that batch went)
	for (MaskTexture& m : maskTextures) {
		if (m.handle == tex) m.batch = batchNo;
	}
	if (tex == stateMask && at == stateMaskAt && dither == stateMaskDither) return;
	CloseRun();
	Command(OpSetMask, dither ? MaskDither : 0, 12);
	Put32(uint32_t(tex));
	Put32(uint32_t(at.x));
	Put32(uint32_t(at.y));
	stateMask = tex;
	stateMaskAt = at;
	stateMaskDither = dither;
}

void Gfx2dRenderer::SetClip()
{
	// the clip applies to the screen only (the partial compositions)
	const bool on = clipOn && stateTarget == 0;
	if (on == stateClipOn && (!on || clipRect == stateClip)) return;
	CloseRun();
	Command(OpSetClip, on ? 0 : 1, 16);
	const Region r = on ? clipRect : Region();
	Put32(uint32_t(r.x));
	Put32(uint32_t(r.y));
	Put32(uint32_t(r.w));
	Put32(uint32_t(r.h));
	stateClipOn = on;
	stateClip = r;
}

void Gfx2dRenderer::DrawQuad(int32_t tex, const Region& src, float dx, float dy, float dw, float dh, uint32_t tint, uint32_t flip)
{
	if (!(runAt && runOp == OpDrawSprites && runTex == tex)) {
		CloseRun();
		runAt = Command(OpDrawSprites, 0, 8);
		Put32(uint32_t(tex));
		Put32(0);
		runOp = OpDrawSprites;
		runTex = tex;
		runN = 0;
	}
	PutF(float(src.x));
	PutF(float(src.y));
	PutF(float(src.w));
	PutF(float(src.h));
	PutF(dx);
	PutF(dy);
	PutF(dw);
	PutF(dh);
	Put32(tint);
	Put32(flip);
	++runN;
	++quads;
}

void Gfx2dRenderer::FillRect(const Region& r, uint32_t color)
{
	if (!(runAt && runOp == OpFillRects)) {
		CloseRun();
		runAt = Command(OpFillRects, 0, 4);
		Put32(0);
		runOp = OpFillRects;
		runN = 0;
	}
	Put32(uint32_t(r.x));
	Put32(uint32_t(r.y));
	Put32(uint32_t(r.w));
	Put32(uint32_t(r.h));
	Put32(color);
	++runN;
	++quads;
}

void Gfx2dRenderer::ClearTarget(uint32_t color)
{
	CloseRun();
	Command(OpClear, 0, 4);
	Put32(color);
}

// ---------------------------------------------------------------- screenshots

void Gfx2dRenderer::ReplayFrame(uint32_t id, const Frame& f, const Surface& to, int depth) const
{
	for (const Cmd& cmd : f.cmds) {
		if (cmd.target != id) continue;
		switch (cmd.op) {
			case Op::Sprite:
				{
					// with the palette it was drawn with (lent as BlitGameSpriteWithPalette lends it)
					const Holder<Palette> own = cmd.sprite->GetPalette();
					const bool lend = cmd.palette && cmd.palette != own;
					if (lend) cmd.sprite->SetPalette(cmd.palette);
					BlitFlags flags = cmd.flags;
					SpriteSource source;
					if (FBSpriteSource(cmd.sprite, cmd.src, flags, cmd.tint, source)) {
						BlitState st;
						st.flags = flags;
						// behind a wall: the stencil's channel as it was (in the alpha channel here)
						std::vector<uint32_t> stencil;
						if (cmd.mask) {
							const MaskSnap& m = *cmd.mask;
							stencil.resize(m.values.size());
							for (size_t i = 0; i < stencil.size(); ++i) {
								stencil[i] = uint32_t(m.values[i]) << 24;
							}
							st.flags |= BlitFlags::STENCIL_ALPHA;
							st.stencil = Surface { stencil.data(), m.size.w, m.size.h, m.size.w };
							st.stencilOrigin = cmd.maskAt;
							st.stencilShift = 24;
							st.dither = cmd.dither;
						}
						Blit(to, cmd.dst.Intersect(Region(0, 0, to.w, to.h)), cmd.dst, source, st, cmd.tint);
					}
					if (lend) cmd.sprite->SetPalette(own);
					break;
				}
			case Op::Fill:
				for (uint32_t i = 0; i < cmd.count; ++i) {
					FillShaded(to, f.rects[cmd.aux + i], cmd.tint, cmd.shade);
				}
				break;
			case Op::Clear:
				GemRB::Fill(to, cmd.dst, 0);
				break;
			case Op::Image:
				{
					const Image& image = f.images[cmd.aux];
					const Region r = Region(cmd.dst.origin, image.size).Intersect(Region(0, 0, to.w, to.h));
					for (uint8_t p = 0; p < image.passes.count; ++p) {
						for (int y = r.y; y < r.y + r.h; ++y) {
							for (int x = r.x; x < r.x + r.w; ++x) {
								uint32_t& d = to.pixels[size_t(y) * size_t(to.pitch) + size_t(x)];
								const uint32_t s = image.pixels[p][size_t(y - cmd.dst.y) * size_t(image.size.w) + size_t(x - cmd.dst.x)];
								d = BlendGfx(image.passes.pass[p].blend, s, d);
							}
						}
					}
					break;
				}
			case Op::BufferBlit:
			case Op::Stretch:
				{
					// the source buffer (the zoomed game window's) redrawn first; one level deep
					const auto from = buffers.find(cmd.aux);
					if (depth > 1 || from == buffers.end()) break;
					const Size s = from->second.size;
					if (s.w <= 0 || s.h <= 0 || s.w > 8192 || s.h > 8192) break;
					std::vector<uint32_t> pixels(size_t(s.w) * size_t(s.h), 0);
					const Surface in { pixels.data(), s.w, s.h, s.w };
					ReplayFrame(cmd.aux, last, in, depth + 1);
					if (&f != &last) ReplayFrame(cmd.aux, f, in, depth + 1);
					if (cmd.op == Op::Stretch) {
						const Region r = cmd.dst.Intersect(Region(0, 0, to.w, to.h));
						if (r == cmd.dst) GemRB::Stretch(in, to);
						break;
					}
					SpriteSource source;
					source.w = s.w;
					source.h = s.h;
					source.rect = cmd.src;
					source.pixels32 = pixels.data();
					source.pitch = s.w;
					source.opaque = cmd.shade == Shade::None;
					BlitState st;
					st.flags = cmd.flags;
					Blit(to, cmd.dst.Intersect(Region(0, 0, to.w, to.h)), cmd.dst, source, st, cmd.tint);
					break;
				}
			case Op::Compose:
				break;
		}
	}
}

void Gfx2dRenderer::Replay(const FBBuffer* buffer, const Surface& out)
{
	if (!out.pixels) return;
	if (buffer) {
		ReplayFrame(buffer->id, last, out, 0);
		ReplayFrame(buffer->id, pending, out, 0);
		return;
	}
	// the screen: the last composition, each buffer redrawn from its last frame
	const Composition* c = nullptr;
	for (const Frame* f : { &pending, &last }) {
		if (!f->compositions.empty()) {
			c = &f->compositions.back();
			break;
		}
	}
	if (!c) return;
	GemRB::Fill(out, Region(0, 0, out.w, out.h), 0xFF000000);
	std::vector<uint32_t> scratch;
	for (const ComposeItem& item : c->items) {
		const Size s = item.rect.size;
		if (s.w <= 0 || s.h <= 0 || s.w > 8192 || s.h > 8192) continue;
		scratch.assign(size_t(s.w) * size_t(s.h), 0);
		const Surface tmp { scratch.data(), s.w, s.h, s.w };
		ReplayFrame(item.id, last, tmp, 0);
		ReplayFrame(item.id, pending, tmp, 0);
		if (item.opaque) {
			ComposeOpaque(out, tmp, item.rect.origin);
		} else if (!item.dirty.size.IsInvalid()) {
			ComposeBlended(out, tmp, item.rect.origin, item.dirty);
		}
	}
}

}
