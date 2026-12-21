// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The framebuffer video driver (FBVideo.h). In software mode every frame is composed into one
// RGBA8 framebuffer, what the Valhalla client module presents with fb_present. No SDL: sprites stay
// in their own format (8-bit paletted frames are drawn through a per-sprite colour table that is
// rebuilt only when the palette, tint or effect changes; other formats are converted once to
// RGBA8), buffers are plain RGBA8 arrays, and the drawing buffers are composed in order when the
// frame is swapped. Blending follows the SDL 2 driver's modes (BlitFlags), stencils follow its
// shader (dithering included). In gfx2d mode the same calls are recorded for the host's renderer
// (Gfx2dRenderer.h) and only stencils keep their pixels here.
//
// Input comes from a FramebufferHost (Video/FramebufferHost.h); without one the driver has none.

#include "FBVideo.h"

#include "Geometry.h"
#include "Gfx2dRenderer.h"
#include "Polygon.h"

#include "GUI/EventMgr.h"
#include "Logging/Logging.h"
#include "Video/FramebufferHost.h"
#include "Video/RLE.h"

#include <algorithm>
#include <cstdarg>
#include <cstring>

namespace GemRB {

const PixelFormat& FBDisplayFormat()
{
	static const PixelFormat fmt(0, 0, 0, 0, 0, 8, 16, 24, 0x000000FF, 0x0000FF00, 0x00FF0000, 0xFF000000, 4, 32, 0, false, false, {});
	return fmt;
}

PixelFormat FBWithShifts(const PixelFormat& fmt)
{
	// pixel iterators (Sprite2D::GetIterator, ReadRGBA) need the shifts and losses, which the SDL
	// drivers take from the surface they make
	PixelFormat out = fmt;
	auto shift = [](uint32_t mask) { return uint8_t(mask ? __builtin_ctz(mask) : 0); };
	auto loss = [](uint32_t mask) { return uint8_t(mask ? std::max(0, 8 - __builtin_popcount(mask)) : 0); };
	out.Rshift = shift(fmt.Rmask);
	out.Gshift = shift(fmt.Gmask);
	out.Bshift = shift(fmt.Bmask);
	out.Ashift = shift(fmt.Amask);
	out.Rloss = loss(fmt.Rmask);
	out.Gloss = loss(fmt.Gmask);
	out.Bloss = loss(fmt.Bmask);
	out.Aloss = loss(fmt.Amask);
	out.Depth = uint8_t(fmt.Bpp * 8);
	return out;
}

bool FBIsDisplayFormat(const PixelFormat& fmt)
{
	return fmt.Bpp == 4 && fmt.Rmask == 0x000000FF && fmt.Gmask == 0x0000FF00 && fmt.Bmask == 0x00FF0000 && !fmt.RLE && fmt.Amask == 0xFF000000;
}

namespace {

	uint32_t nextBufferId = 0;

	uint32_t NewBufferId()
	{
		if (++nextBufferId == 0) ++nextBufferId; // 0 is no buffer
		return nextBufferId;
	}

	// the primitives' pixels as rectangles, as HLine, VLine and Line (Blitter.h) draw them
	void AddHLine(std::vector<Region>& out, int x1, int x2, int y, const Region& clip)
	{
		if (x2 < x1) std::swap(x1, x2);
		const Region r = Region(x1, y, x2 - x1 + 1, 1).Intersect(clip);
		if (!r.size.IsInvalid()) out.push_back(r);
	}

	void AddVLine(std::vector<Region>& out, int x, int y1, int y2, const Region& clip)
	{
		if (y2 < y1) std::swap(y1, y2);
		const Region r = Region(x, y1, 1, y2 - y1 + 1).Intersect(clip);
		if (!r.size.IsInvalid()) out.push_back(r);
	}

	void AddLine(std::vector<Region>& out, Point a, Point b, const Region& clip)
	{
		if (a.y == b.y) return AddHLine(out, a.x, b.x, a.y, clip);
		if (a.x == b.x) return AddVLine(out, a.x, a.y, b.y, clip);
		// fixed point stepping along the longer axis (Blitter.h Line); neighbours on a row merge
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
		const size_t first = out.size();
		for (int i = 0; i <= steps; ++i) {
			const int l = (yLonger ? a.y : a.x) + i * dir;
			const Point p = yLonger ? Point(j >> 16, l) : Point(l, j >> 16);
			j += inc;
			if (!clip.PointInside(p)) continue;
			if (out.size() > first) {
				Region& last = out.back();
				if (last.y == p.y && last.h == 1 && (p.x == last.x + last.w || p.x == last.x - 1)) {
					if (p.x < last.x) last.x = p.x;
					last.w += 1;
					continue;
				}
			}
			out.emplace_back(p.x, p.y, 1, 1);
		}
	}

}

// ---------------------------------------------------------------- buffers

FBBuffer::FBBuffer(const Region& r, Video::BufferFormat fmt, bool withPixels)
	: VideoBuffer(r), format(fmt), cpu(withPixels), id(NewBufferId())
{
	if (cpu) pixels.assign(size_t(std::max(r.w, 0)) * size_t(std::max(r.h, 0)), 0);
	opaque = fmt == Video::BufferFormat::DISPLAY || fmt == Video::BufferFormat::RGB555 || fmt == Video::BufferFormat::RGBPAL8 || fmt == Video::BufferFormat::YV12;
}

FBBuffer::~FBBuffer()
{
	if (Gfx2dRenderer* gfx = Gfx2dRenderer::Active()) gfx->BufferGone(id);
}

void FBBuffer::MakeCpu()
{
	if (cpu) return;
	cpu = true;
	pixels.assign(size_t(std::max(rect.w, 0)) * size_t(std::max(rect.h, 0)), 0);
	dirty = Region();
	++version;
}

void FBBuffer::Clear(const Region& rgn)
{
	// nothing outside dirty was drawn since the last full clear: it is still clear
	if (dirty.size.IsInvalid()) return;
	const Region whole = rgn.Intersect(Region(Point(), rect.size));
	const Region r = whole.Intersect(dirty);
	if (r.size.IsInvalid()) return;
	++version;
	if (cpu) {
		for (int y = r.y; y < r.y + r.h; ++y) {
			std::fill_n(&pixels[size_t(y) * size_t(rect.w) + size_t(r.x)], r.w, 0u);
		}
	} else if (Gfx2dRenderer* gfx = Gfx2dRenderer::Active()) {
		gfx->Clear(*this, r);
	}
	if (whole.RectInside(dirty)) dirty = Region();
}

void FBBuffer::CopyPixels(const Region& bufDest, const void* pixelBuf, const int* pitch, ...)
{
	const Region r = bufDest.Intersect(Region(Point(), rect.size));
	if (r.size.IsInvalid() || r != bufDest || !pixelBuf) return; // movies always fit
	Touch(r);
	// a render target takes the frame as an image (converted here, drawn by the host)
	std::vector<uint32_t> image;
	Surface out;
	Region at = r;
	if (cpu) {
		out = View();
	} else {
		image.assign(size_t(r.w) * size_t(r.h), 0);
		out = Surface { image.data(), r.w, r.h, r.w };
		at = Region(Point(), r.size);
	}
	va_list args;
	va_start(args, pitch);
	if (format == Video::BufferFormat::YV12) {
		const uint8_t* planeY = static_cast<const uint8_t*>(pixelBuf);
		const int strideY = pitch ? *pitch : r.w;
		// as the SDL drivers read them: the second plane is V (Cr), the third U (Cb)
		const uint8_t* planeV = va_arg(args, const uint8_t*);
		const int strideV = *va_arg(args, const int*);
		const uint8_t* planeU = va_arg(args, const uint8_t*);
		const int strideU = *va_arg(args, const int*);
		ConvertYV12(out, at, planeY, strideY, planeU, strideU, planeV, strideV);
	} else if (format == Video::BufferFormat::RGBPAL8) {
		const Palette* pal = va_arg(args, const Palette*);
		const uint8_t* src = static_cast<const uint8_t*>(pixelBuf);
		const int srcPitch = pitch ? *pitch : r.w;
		uint32_t lut[256];
		for (int i = 0; i < 256; ++i) {
			lut[i] = pal ? Pack(pal->GetColorAt(size_t(i))) | 0xFF000000 : 0xFF000000;
		}
		for (int y = 0; y < r.h; ++y) {
			uint32_t* dst = &out.pixels[size_t(at.y + y) * size_t(out.pitch) + size_t(at.x)];
			const uint8_t* row = src + size_t(y) * size_t(srcPitch);
			for (int x = 0; x < r.w; ++x) {
				dst[x] = lut[row[x]];
			}
		}
	} else if (format == Video::BufferFormat::RGB555) {
		const uint8_t* src = static_cast<const uint8_t*>(pixelBuf);
		const int srcPitch = pitch ? *pitch : r.w * 2;
		for (int y = 0; y < r.h; ++y) {
			uint32_t* dst = &out.pixels[size_t(at.y + y) * size_t(out.pitch) + size_t(at.x)];
			const uint8_t* row = src + size_t(y) * size_t(srcPitch);
			for (int x = 0; x < r.w; ++x) {
				const uint16_t p = uint16_t(row[2 * x] | (row[2 * x + 1] << 8));
				const uint32_t r5 = (p >> 10) & 31, g5 = (p >> 5) & 31, b5 = p & 31;
				dst[x] = ((r5 << 3) | (r5 >> 2)) | (((g5 << 3) | (g5 >> 2)) << 8) | (((b5 << 3) | (b5 >> 2)) << 16) | 0xFF000000;
			}
		}
	} else if (format == Video::BufferFormat::RGBA8888) {
		// 0xRRGGBBAA words, as the SDL drivers declare it
		const uint32_t* src = static_cast<const uint32_t*>(pixelBuf);
		const int srcPitch = pitch ? *pitch / 4 : r.w;
		for (int y = 0; y < r.h; ++y) {
			uint32_t* dst = &out.pixels[size_t(at.y + y) * size_t(out.pitch) + size_t(at.x)];
			const uint32_t* row = src + size_t(y) * size_t(srcPitch);
			for (int x = 0; x < r.w; ++x) {
				dst[x] = Pack(Color(row[x]));
			}
		}
	} else {
		// the display format
		const uint32_t* src = static_cast<const uint32_t*>(pixelBuf);
		const int srcPitch = pitch ? *pitch / 4 : r.w;
		for (int y = 0; y < r.h; ++y) {
			memcpy(&out.pixels[size_t(at.y + y) * size_t(out.pitch) + size_t(at.x)], src + size_t(y) * size_t(srcPitch), size_t(r.w) * 4);
		}
	}
	va_end(args);
	if (!cpu) {
		if (Gfx2dRenderer* gfx = Gfx2dRenderer::Active()) gfx->Copy(*this, r, std::move(image));
	}
}

// ---------------------------------------------------------------- sprites

FBSprite::FBSprite(const Region& rgn, void* px, const PixelFormat& fmt, uint16_t pitch) noexcept
	: Sprite2D(rgn, px, fmt, pitch)
{
	Analyse();
}

FBSprite::FBSprite(const FBSprite& other) noexcept
	: Sprite2D(other), opaque(other.opaque) {}

FBSprite::~FBSprite() noexcept
{
	// copies share the pixels and the texture made of them; the owner's go with it
	if (freePixels && pixels) {
		if (Gfx2dRenderer* gfx = Gfx2dRenderer::Active()) gfx->PixelsGone(pixels);
	}
}

void FBSprite::UnlockSprite()
{
	Analyse();
	if (Gfx2dRenderer* gfx = Gfx2dRenderer::Active()) gfx->PixelsGone(pixels);
}

const uint32_t* FBSprite::Colors(BlitFlags shade, const Color& tint) const
{
	const Holder<Palette>& pal = format.palette;
	const uint32_t tintKey = (shade & (BlitFlags::COLOR_MOD | BlitFlags::ALPHA_MOD)) ? tint.Packed() : 0;
	if (!lutValid || pal->GetVersion() != lutVersion || shade != lutFlags || tintKey != lutTint || lutKey != (format.HasColorKey ? int(format.ColorKey) : -1)) {
		BuildColors(*pal, shade, tint, format.HasColorKey ? int(format.ColorKey & 0xFF) : -1, lut);
		lutValid = true;
		lutVersion = pal->GetVersion();
		lutFlags = shade;
		lutTint = tintKey;
		lutKey = format.HasColorKey ? int(format.ColorKey) : -1;
		lutOpaque = std::all_of(lut, lut + 256, [](uint32_t c) { return (c >> 24) == 0xFF; });
	}
	return lut;
}

const uint32_t* FBSprite::Converted() const
{
	if (!convertedValid) {
		Convert();
		convertedValid = true;
	}
	return converted.empty() ? nullptr : converted.data();
}

const void* FBSprite::TexturePixels() const
{
	if (format.Bpp == 1) return format.palette ? pixels : nullptr;
	if (FBIsDisplayFormat(format) && pitch == Frame.w * 4) return pixels;
	return Converted();
}

void FBSprite::Analyse() noexcept
{
	lutValid = false;
	convertedValid = false;
	if (!FBIsDisplayFormat(format) || !pixels) return;
	opaque = OpaqueRows(static_cast<const uint32_t*>(pixels), pitch / 4);
}

bool FBSprite::OpaqueRows(const uint32_t* px, int pitchPx) const noexcept
{
	for (int y = 0; y < Frame.h; ++y) {
		const uint32_t* row = px + size_t(y) * size_t(pitchPx);
		for (int x = 0; x < Frame.w; ++x) {
			if ((row[x] >> 24) != 0xFF) return false;
		}
	}
	return true;
}

void FBSprite::Convert() const
{
	const int w = std::max(Frame.w, 0);
	const int h = std::max(Frame.h, 0);
	converted.assign(size_t(w) * size_t(h), 0);
	if (!pixels || converted.empty()) return;
	auto it = GetIterator();
	for (size_t i = 0; i < converted.size(); ++i, ++it) {
		converted[i] = Pack(it.ReadRGBA());
	}
	if (format.HasColorKey && !format.Amask) {
		// a colour key on a format without alpha: those pixels are transparent
		const Color key = Color::FromARGB(format.ColorKey);
		for (uint32_t& px : converted) {
			const Color c = Unpack(px);
			if (c.r == key.r && c.g == key.g && c.b == key.b) px = 0;
		}
	}
	opaque = OpaqueRows(converted.data(), w);
}

bool FBSpriteSource(const Holder<Sprite2D>& spr, const Region& src, BlitFlags& flags, const Color& tint, SpriteSource& source)
{
	const PixelFormat& fmt = spr->Format();
	source.w = spr->Frame.w;
	source.h = spr->Frame.h;
	source.rect = src;
	const FBSprite* fbs = dynamic_cast<const FBSprite*>(spr.get());
	if (!fbs) return false; // every sprite comes from CreateSprite
	if (fmt.Bpp == 1) {
		if (!fmt.palette) return false; // nothing to draw it with
		// shading goes into the colour table (as SDL drivers shade the palette)
		BlitFlags shade = flags & (BlitFlags::GREY | BlitFlags::SEPIA | BlitFlags::COLOR_MOD | BlitFlags::ALPHA_MOD);
		if (shade & BlitFlags::GREY) shade &= ~BlitFlags::SEPIA;
		if (flags & (BlitFlags::ONE_MINUS_DST | BlitFlags::DST | BlitFlags::SRC)) shade |= BlitFlags(0x40000000); // entry 0 black
		source.pixels8 = static_cast<const uint8_t*>(spr->LockSprite());
		source.pitch = spr->GetPitch();
		source.lut = fbs->Colors(shade, tint);
		source.lutOpaque = fbs->ColorsOpaque();
		flags &= ~(BlitFlags::GREY | BlitFlags::SEPIA | BlitFlags::COLOR_MOD | BlitFlags::ALPHA_MOD);
		return source.pixels8 != nullptr;
	}
	if (fmt.Bpp == 4 && FBIsDisplayFormat(fmt)) {
		source.pixels32 = static_cast<const uint32_t*>(spr->LockSprite());
		source.pitch = spr->GetPitch() / 4;
		source.opaque = fbs->opaque;
		return source.pixels32 != nullptr;
	}
	source.pixels32 = fbs->Converted();
	source.pitch = spr->Frame.w;
	source.opaque = fbs->opaque;
	return source.pixels32 != nullptr;
}

// ---------------------------------------------------------------- the driver

FBVideoDriver::FBVideoDriver() noexcept = default;

FBVideoDriver::~FBVideoDriver() noexcept
{
	scratch = nullptr;
	DestroyBuffers();
	renderer.reset();
}

int FBVideoDriver::GetDisplayRefreshRate() const
{
	const FramebufferHost* host = FramebufferHost::Get();
	return host ? host->RefreshRate() : 60;
}

void FBVideoDriver::StartTextInput()
{
	textInput = true;
	if (FramebufferHost* host = FramebufferHost::Get()) host->TextInput(true);
}

void FBVideoDriver::StopTextInput()
{
	textInput = false;
	if (FramebufferHost* host = FramebufferHost::Get()) host->TextInput(false);
}

Holder<Sprite2D> FBVideoDriver::CreateSprite(const Region& rgn, void* pixels, const PixelFormat& fmt)
{
	if (fmt.RLE) {
		void* decoded = pixels ? DecodeRLEData(static_cast<uint8_t*>(pixels), rgn.size, fmt.ColorKey) : nullptr;
		free(pixels);
		PixelFormat plain = fmt;
		plain.RLE = false;
		return MakeHolder<FBSprite>(rgn, decoded ? decoded : calloc(size_t(std::max(rgn.w, 1)) * size_t(std::max(rgn.h, 1)), 1), plain, uint16_t(rgn.w));
	}
	if (fmt.Bpp == 1) {
		if (!pixels) pixels = calloc(size_t(std::max(rgn.w, 1)) * size_t(std::max(rgn.h, 1)), 1);
		return MakeHolder<FBSprite>(rgn, pixels, fmt, uint16_t(rgn.w));
	}
	// other formats keep theirs (a sprite may be data, like TileProps); drawing uses an RGBA8
	// copy made once (FBSprite::Converted)
	if (!pixels) pixels = calloc(size_t(std::max(rgn.w, 1)) * size_t(std::max(rgn.h, 1)), std::max<size_t>(fmt.Bpp, 1));
	return MakeHolder<FBSprite>(rgn, pixels, FBWithShifts(fmt), uint16_t(rgn.w * fmt.Bpp));
}

void FBVideoDriver::BlitSprite(const Holder<Sprite2D>& spr, const Region& src, Region dst, BlitFlags flags, Color tint)
{
	dst.x -= spr->Frame.x;
	dst.y -= spr->Frame.y;
	BlitSpriteClipped(spr, src, dst, flags, tint);
}

void FBVideoDriver::BlitGameSprite(const Holder<Sprite2D>& spr, const Point& p, BlitFlags flags, Color tint)
{
	const Region src(Point(), spr->Frame.size);
	const Region dst(p - spr->Frame.origin, spr->Frame.size);
	BlitSpriteClipped(spr, src, dst, flags, tint);
}

void FBVideoDriver::BlitVideoBuffer(const VideoBufferPtr& buf, const Point& p, BlitFlags flags, Color tint)
{
	auto& source = static_cast<FBBuffer&>(*buf);
	const Region& r = buf->Rect();
	BlitBuffer(source, Region(Point(), r.size), Region(r.origin + p, r.size), flags, tint);
}

void FBVideoDriver::BlitVideoBufferFully(const VideoBufferPtr& buf, BlitFlags flags, Color tint)
{
	auto& source = static_cast<FBBuffer&>(*buf);
	const Region target(Point(), drawingBuffer->Size());
	if (source.Size() != target.size) {
		// zoomed game window: nearest neighbour into the whole target
		FBBuffer& dst = Current();
		if (renderer && !dst.cpu) {
			renderer->Stretch(dst, source);
		} else if (source.cpu) {
			Stretch(source.View(), dst.View());
		}
		dst.Touch(target);
		return;
	}
	BlitBuffer(source, Region(Point(), source.Size()), target, flags, tint);
}

Holder<Sprite2D> FBVideoDriver::GetScreenshot(Region r, const VideoBufferPtr& buf)
{
	Surface from;
	std::vector<uint32_t> replayed;
	FBBuffer* fb = buf ? static_cast<FBBuffer*>(buf.get()) : nullptr;
	if (fb && fb->cpu) {
		from = fb->View();
	} else if (renderer) {
		// nothing is read back from the host: the buffer's last frame again, drawn here
		const Size size = fb ? fb->Size() : screenSize;
		if (size.w <= 0 || size.h <= 0 || size.w > 8192 || size.h > 8192) return nullptr;
		replayed.assign(size_t(size.w) * size_t(size.h), 0);
		from = Surface { replayed.data(), size.w, size.h, size.w };
		renderer->Replay(fb, from);
	} else {
		from = Surface { framePixels, screenSize.w, screenSize.h, screenSize.w };
	}
	if (r.w <= 0 || r.h <= 0) r = Region(0, 0, from.w, from.h);
	r = r.Intersect(Region(0, 0, from.w, from.h));
	if (!from.pixels || r.size.IsInvalid()) return nullptr;
	uint32_t* copy = static_cast<uint32_t*>(malloc(size_t(r.w) * size_t(r.h) * 4));
	if (!copy) return nullptr;
	for (int y = 0; y < r.h; ++y) {
		for (int x = 0; x < r.w; ++x) {
			copy[size_t(y) * size_t(r.w) + size_t(x)] = from.pixels[size_t(r.y + y) * size_t(from.pitch) + size_t(r.x + x)] | 0xFF000000;
		}
	}
	return MakeHolder<FBSprite>(Region(0, 0, r.w, r.h), copy, FBDisplayFormat(), uint16_t(r.w * 4));
}

VideoBufferPtr FBVideoDriver::CreateStencilBuffer(const Region& r)
{
	// stencils are read per pixel by the blits behind walls: they keep their pixels here
	VideoBufferPtr buf = CreateBuffer(r, BufferFormat::DISPLAY_ALPHA);
	if (buf) static_cast<FBBuffer&>(*buf).MakeCpu();
	return buf;
}

VideoBuffer* FBVideoDriver::NewVideoBuffer(const Region& r, BufferFormat fmt)
{
	if (r.w < 0 || r.h < 0 || r.w > 16384 || r.h > 16384) return nullptr;
	return new FBBuffer(r, fmt, renderer == nullptr);
}

void FBVideoDriver::SwapBuffers(VideoBuffers& toDraw)
{
	if (renderer) {
		renderer->Compose(toDraw, screenSize);
		renderer->Flush();
		return;
	}
	FramebufferHost* host = FramebufferHost::Get();
	uint32_t* frame = host ? host->FrameStorage(screenSize) : nullptr;
	if (!frame) {
		ownFrame.resize(size_t(screenSize.w) * size_t(screenSize.h));
		frame = ownFrame.data();
	}
	framePixels = frame;
	Surface out { frame, screenSize.w, screenSize.h, screenSize.w };
	const Region screen(Point(), screenSize);

	// nothing to clear when the first buffer is opaque and covers the screen (the game window)
	const FBBuffer* first = toDraw.empty() ? nullptr : static_cast<const FBBuffer*>(toDraw.front());
	if (!first || !first->opaque || first->Rect().Intersect(screen).size != screenSize) {
		Fill(out, screen, 0xFF000000);
	}
	for (VideoBuffer* vb : toDraw) {
		FBBuffer& buf = static_cast<FBBuffer&>(*vb);
		if (buf.opaque) {
			ComposeOpaque(out, buf.View(), buf.Rect().origin);
		} else if (!buf.dirty.size.IsInvalid()) {
			ComposeBlended(out, buf.View(), buf.Rect().origin, buf.dirty);
		}
	}
	if (host) host->FrameReady(screenSize);
}

int FBVideoDriver::PollEvents()
{
	FramebufferHost* host = FramebufferHost::Get();
	if (host && EvntManager) {
		host->PollInput([this](Event&& e) {
			if (EvntManager) EvntManager->DispatchEvent(std::move(e));
		});
	}
	return GEM_OK;
}

int FBVideoDriver::CreateDriverDisplay(const char*, bool)
{
	if (screenSize.w <= 0 || screenSize.h <= 0 || screenSize.w > 8192 || screenSize.h > 8192) return GEM_ERROR;
	// gfx2d when the host offers it, chosen once: sprites and buffers are made for one way
	if (!renderer) {
		FramebufferHost* host = FramebufferHost::Get();
		Gfx2dHost* gfx = host ? host->Gfx2d() : nullptr;
		if (gfx) {
			renderer = std::make_unique<Gfx2dRenderer>(*gfx);
			if (!renderer->Start()) {
				Log(WARNING, "FBVideo", "the host's 2D drawing service did not start: frames are drawn here");
				renderer.reset();
			}
			gfx->Started(renderer != nullptr);
		}
	}
	scratch = CreateBuffer(Region(Point(), screenSize), BufferFormat::DISPLAY_ALPHA);
	return scratch ? GEM_OK : GEM_ERROR;
}

bool FBVideoDriver::ResizeDriverDisplay()
{
	if (screenSize.w <= 0 || screenSize.h <= 0 || screenSize.w > 8192 || screenSize.h > 8192) return false;
	scratch = CreateBuffer(Region(Point(), screenSize), BufferFormat::DISPLAY_ALPHA);
	return scratch != nullptr;
}

FBBuffer& FBVideoDriver::Current() const
{
	assert(drawingBuffer);
	return static_cast<FBBuffer&>(*drawingBuffer);
}

BlitState FBVideoDriver::MakeState(BlitFlags flags) const
{
	BlitState st;
	st.flags = flags;
	FBBuffer* stencil = stencilBuffer ? static_cast<FBBuffer*>(stencilBuffer.get()) : nullptr;
	if ((flags & BlitFlags::STENCIL_MASK) && stencil && stencil->cpu) {
		st.stencil = stencil->View();
		st.stencilOrigin = stencil->Origin();
		if (flags & BlitFlags::STENCIL_RED) {
			st.stencilShift = 0;
		} else if (flags & BlitFlags::STENCIL_GREEN) {
			st.stencilShift = 8;
		} else if (flags & BlitFlags::STENCIL_BLUE) {
			st.stencilShift = 16;
		} else {
			st.stencilShift = 24;
		}
		st.dither = flags & BlitFlags::STENCIL_DITHER;
		st.stencilId = stencil->id;
		st.stencilVersion = stencil->version;
	} else {
		st.flags &= ~BlitFlags::STENCIL_MASK;
	}
	return st;
}

void FBVideoDriver::BlitSpriteClipped(const Holder<Sprite2D>& spr, const Region& src, const Region& dst, BlitFlags flags, const Color& tint)
{
	const Region clip = RenderClip();
	const Region target = dst.Intersect(clip);
	if (target.size.IsInvalid() || src.size.IsInvalid()) return;

	if (spr->renderFlags & BlitFlags::MIRRORX) flags ^= BlitFlags::MIRRORX;
	if (spr->renderFlags & BlitFlags::MIRRORY) flags ^= BlitFlags::MIRRORY;
	flags |= spr->renderFlags & BlitFlags::BLEND_MASK;
	if (!spr->HasTransparency()) flags &= ~BlitFlags::BLENDED;
	// callers pass rectangles within the sprite
	if (src.Intersect(Region(Point(), spr->Frame.size)) != src || dst.size != src.size) return;

	FBBuffer& buf = Current();
	if (renderer && !buf.cpu) {
		renderer->Sprite(buf, spr, src, dst, target, MakeState(flags), tint);
		buf.Touch(target);
		return;
	}
	SpriteSource source;
	if (!FBSpriteSource(spr, src, flags, tint, source)) return;
	Blit(buf.View(), target, dst, source, MakeState(flags), tint);
	buf.Touch(target);
}

void FBVideoDriver::BlitBuffer(FBBuffer& from, const Region& src, const Region& dst, BlitFlags flags, const Color& tint)
{
	const Region target = dst.Intersect(RenderClip());
	if (target.size.IsInvalid()) return;
	FBBuffer& buf = Current();
	if (renderer && !buf.cpu) {
		renderer->BufferBlit(buf, from, src, dst, target, flags, tint);
		buf.Touch(target);
		return;
	}
	if (!from.cpu) return; // a render target cannot be read here
	SpriteSource source;
	source.w = from.Size().w;
	source.h = from.Size().h;
	source.rect = src;
	source.pixels32 = from.pixels.data();
	source.pitch = source.w;
	source.opaque = from.opaque;
	Blit(buf.View(), target, dst, source, MakeState(flags), tint);
	buf.Touch(target);
}

void FBVideoDriver::FillRects(const std::vector<Region>& rects, const Color& color, Shade mode)
{
	FBBuffer& buf = Current();
	Region touched;
	for (const Region& r : rects) {
		if (r.size.IsInvalid()) continue;
		touched = touched.size.IsInvalid() ? r : Region::RegionEnclosingRegions(touched, r);
	}
	if (touched.size.IsInvalid()) return;
	if (renderer && !buf.cpu) {
		renderer->Fill(buf, rects, color, mode);
	} else {
		const Surface s = buf.View();
		for (const Region& r : rects) {
			FillShaded(s, r, color, mode);
		}
	}
	buf.Touch(touched);
}

void FBVideoDriver::DrawRectImp(const Region& rgn, const Color& color, bool fill, BlitFlags flags)
{
	const Region clip = RenderClip();
	rectScratch.clear();
	if (fill) {
		const Region r = rgn.Intersect(clip);
		if (!r.size.IsInvalid()) rectScratch.push_back(r);
	} else {
		// as HLine and VLine draw it: the corners twice
		AddHLine(rectScratch, rgn.x, rgn.x + rgn.w - 1, rgn.y, clip);
		AddHLine(rectScratch, rgn.x, rgn.x + rgn.w - 1, rgn.y + rgn.h - 1, clip);
		AddVLine(rectScratch, rgn.x, rgn.y, rgn.y + rgn.h - 1, clip);
		AddVLine(rectScratch, rgn.x + rgn.w - 1, rgn.y, rgn.y + rgn.h - 1, clip);
	}
	FillRects(rectScratch, color, PrimitiveShade(color, flags));
}

void FBVideoDriver::DrawPointImp(const BasePoint& p, const Color& color, BlitFlags flags)
{
	if (!RenderClip().PointInside(Point(p.x, p.y))) return;
	rectScratch.assign(1, Region(p.x, p.y, 1, 1));
	FillRects(rectScratch, color, PrimitiveShade(color, flags));
}

void FBVideoDriver::DrawPointsImp(const std::vector<BasePoint>& points, const Color& color, BlitFlags flags)
{
	const Region clip = RenderClip();
	rectScratch.clear();
	for (const BasePoint& p : points) {
		if (clip.PointInside(Point(p.x, p.y))) rectScratch.emplace_back(p.x, p.y, 1, 1);
	}
	FillRects(rectScratch, color, PrimitiveShade(color, flags));
}

void FBVideoDriver::DrawCircleImp(const Point& origin, uint16_t r, const Color& color, BlitFlags flags)
{
	DrawPoints(PlotCircle(origin, r, 0xff), color, flags);
}

void FBVideoDriver::DrawEllipseImp(const Region& rect, const Color& color, BlitFlags flags)
{
	DrawPoints(PlotEllipse(rect), color, flags);
}

void FBVideoDriver::DrawPolygonImp(const Gem_Polygon* poly, const Point& origin, const Color& color, bool fill, BlitFlags flags)
{
	if (!poly || poly->Count() == 0) return;
	const Region clip = RenderClip();
	rectScratch.clear();
	if (fill) {
		for (const auto& lineSegments : poly->rasterData) {
			for (const auto& segment : lineSegments) {
				const Point a = segment.first + origin;
				const Point b = segment.second + origin;
				AddHLine(rectScratch, a.x, b.x, a.y, clip);
			}
		}
	} else {
		const Point first = poly->vertices[0] - poly->BBox.origin + origin;
		Point prev = first;
		for (size_t i = 1; i < poly->Count(); ++i) {
			const Point v = poly->vertices[i] - poly->BBox.origin + origin;
			AddLine(rectScratch, prev, v, clip);
			prev = v;
		}
		AddLine(rectScratch, prev, first, clip);
	}
	FillRects(rectScratch, color, PrimitiveShade(color, flags));
}

void FBVideoDriver::DrawLineImp(const BasePoint& start, const BasePoint& end, const Color& color, BlitFlags flags)
{
	rectScratch.clear();
	AddLine(rectScratch, Point(start.x, start.y), Point(end.x, end.y), RenderClip());
	FillRects(rectScratch, color, PrimitiveShade(color, flags));
}

void FBVideoDriver::DrawLinesImp(const std::vector<Point>& points, const Color& color, BlitFlags flags)
{
	const Region clip = RenderClip();
	rectScratch.clear();
	for (size_t i = 0; i + 1 < points.size(); i += 2) {
		AddLine(rectScratch, points[i], points[i + 1], clip);
	}
	FillRects(rectScratch, color, PrimitiveShade(color, flags));
}

Shade FBVideoDriver::PrimitiveShade(const Color& color, BlitFlags flags)
{
	if ((flags & BlitFlags::BLENDED) && color.a < 0xff) return Shade::Blend;
	if (flags & BlitFlags::HALFTRANS) return Shade::Half;
	if (flags & BlitFlags::MOD) return Shade::Tint;
	return Shade::None;
}

}
