// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// A software video driver that composes every frame into one RGBA8 framebuffer (fork/CLIENT.md,
// M5): what the Valhalla client module presents with fb_present. No SDL: sprites stay in their
// own format (8-bit paletted frames are drawn through a per-sprite colour table that is rebuilt
// only when the palette, tint or effect changes; other formats are converted once to RGBA8),
// buffers are plain RGBA8 arrays, and the drawing buffers are composed in order when the frame
// is swapped. Blending follows the SDL 2 driver's modes (BlitFlags), stencils follow its
// shader (dithering included).
//
// Input comes from a FramebufferHost (Video/FramebufferHost.h); without one the driver has none.

#include "Blitter.h"
#include "Geometry.h"
#include "Polygon.h"

#include "GUI/EventMgr.h"
#include "Logging/Logging.h"
#include "Video/FramebufferHost.h"
#include "Video/RLE.h"
#include "Video/Video.h"

#include <algorithm>
#include <cstdarg>
#include <cstring>
#include <vector>

namespace GemRB {

namespace {

	// RGBA8 in memory: R at the lowest address, so on little-endian targets 0xAABBGGRR
	const PixelFormat& DisplayFormat()
	{
		static const PixelFormat fmt(0, 0, 0, 0, 0, 8, 16, 24, 0x000000FF, 0x0000FF00, 0x00FF0000, 0xFF000000, 4, 32, 0, false, false, {});
		return fmt;
	}

	/** fmt with the shifts and losses its masks give: importers often pass only the masks, and
	 * pixel iterators (Sprite2D::GetIterator, ReadRGBA) need the rest, which the SDL drivers take
	 * from the surface they make. */
	PixelFormat WithShifts(const PixelFormat& fmt)
	{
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

	bool IsDisplayFormat(const PixelFormat& fmt)
	{
		return fmt.Bpp == 4 && fmt.Rmask == 0x000000FF && fmt.Gmask == 0x0000FF00 && fmt.Bmask == 0x00FF0000 && !fmt.RLE && fmt.Amask == 0xFF000000;
	}

	class FBBuffer : public VideoBuffer {
	public:
		FBBuffer(const Region& r, Video::BufferFormat fmt)
			: VideoBuffer(r), format(fmt), pixels(size_t(std::max(r.w, 0)) * size_t(std::max(r.h, 0)), 0)
		{
			opaque = fmt == Video::BufferFormat::DISPLAY || fmt == Video::BufferFormat::RGB555 || fmt == Video::BufferFormat::RGBPAL8 || fmt == Video::BufferFormat::YV12;
		}

		Surface View()
		{
			return Surface { pixels.data(), rect.w, rect.h, rect.w };
		}

		void Clear(const Region& rgn) override
		{
			// nothing outside dirty was drawn since the last full clear: it is still clear
			if (dirty.size.IsInvalid()) return;
			const Region whole = rgn.Intersect(Region(Point(), rect.size));
			const Region r = whole.Intersect(dirty);
			if (r.size.IsInvalid()) return;
			for (int y = r.y; y < r.y + r.h; ++y) {
				std::fill_n(&pixels[size_t(y) * size_t(rect.w) + size_t(r.x)], r.w, 0u);
			}
			if (whole.RectInside(dirty)) dirty = Region();
		}

		void CopyPixels(const Region& bufDest, const void* pixelBuf, const int* pitch, ...) override
		{
			const Region r = bufDest.Intersect(Region(Point(), rect.size));
			if (r.size.IsInvalid() || r != bufDest || !pixelBuf) return; // movies always fit
			Touch(r);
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
				ConvertYV12(View(), r, planeY, strideY, planeU, strideU, planeV, strideV);
			} else if (format == Video::BufferFormat::RGBPAL8) {
				const Palette* pal = va_arg(args, const Palette*);
				const uint8_t* src = static_cast<const uint8_t*>(pixelBuf);
				const int srcPitch = pitch ? *pitch : r.w;
				uint32_t lut[256];
				for (int i = 0; i < 256; ++i) {
					lut[i] = pal ? Pack(pal->GetColorAt(size_t(i))) | 0xFF000000 : 0xFF000000;
				}
				for (int y = 0; y < r.h; ++y) {
					uint32_t* dst = &pixels[size_t(r.y + y) * size_t(rect.w) + size_t(r.x)];
					const uint8_t* row = src + size_t(y) * size_t(srcPitch);
					for (int x = 0; x < r.w; ++x) {
						dst[x] = lut[row[x]];
					}
				}
			} else if (format == Video::BufferFormat::RGB555) {
				const uint8_t* src = static_cast<const uint8_t*>(pixelBuf);
				const int srcPitch = pitch ? *pitch : r.w * 2;
				for (int y = 0; y < r.h; ++y) {
					uint32_t* dst = &pixels[size_t(r.y + y) * size_t(rect.w) + size_t(r.x)];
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
					uint32_t* dst = &pixels[size_t(r.y + y) * size_t(rect.w) + size_t(r.x)];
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
					memcpy(&pixels[size_t(r.y + y) * size_t(rect.w) + size_t(r.x)], src + size_t(y) * size_t(srcPitch), size_t(r.w) * 4);
				}
			}
			va_end(args);
		}

		bool RenderOnDisplay(void*) const override { return true; }

		/** Something may have been drawn in r (buffer coordinates). */
		void Touch(const Region& r)
		{
			if (r.size.IsInvalid()) return;
			dirty = dirty.size.IsInvalid() ? r : Region::RegionEnclosingRegions(dirty, r);
		}

		Video::BufferFormat format;
		std::vector<uint32_t> pixels;
		// what was drawn since the buffer was last cleared (composition reads only this)
		Region dirty;
		bool opaque = false;
	};

	class FBSprite : public Sprite2D {
	public:
		FBSprite(const Region& rgn, void* px, const PixelFormat& fmt, uint16_t pitch) noexcept
			: Sprite2D(rgn, px, fmt, pitch)
		{
			Analyse();
		}
		FBSprite(const FBSprite& other) noexcept
			: Sprite2D(other), opaque(other.opaque) {}

		Holder<Sprite2D> copy() const override { return MakeHolder<FBSprite>(*this); }

		void UnlockSprite() override { Analyse(); }

		/** The colours of the palette after the shading the flags ask for (cached). */
		const uint32_t* Colors(BlitFlags shade, const Color& tint) const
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

		/** Every colour of the table Colors last returned has alpha 255. */
		bool ColorsOpaque() const { return lutOpaque; }

		/** The sprite in RGBA8, for formats other than 8-bit paletted and RGBA8: converted on the
		 * first draw and again after the pixels change (UnlockSprite), never per blit. The sprite
		 * itself keeps its own format, since some are data more than images (TileProps). */
		const uint32_t* Converted() const
		{
			if (!convertedValid) {
				Convert();
				convertedValid = true;
			}
			return converted.empty() ? nullptr : converted.data();
		}

		/** No pixel with alpha below 255 (32-bit sprites only; for others once Converted). */
		mutable bool opaque = false;

	protected:
		void UpdatePalette() noexcept override { lutValid = false; }
		void UpdateColorKey() noexcept override { lutValid = false; }

	private:
		void Analyse() noexcept
		{
			lutValid = false;
			convertedValid = false;
			if (!IsDisplayFormat(format) || !pixels) return;
			opaque = OpaqueRows(static_cast<const uint32_t*>(pixels), pitch / 4);
		}

		bool OpaqueRows(const uint32_t* px, int pitchPx) const noexcept
		{
			for (int y = 0; y < Frame.h; ++y) {
				const uint32_t* row = px + size_t(y) * size_t(pitchPx);
				for (int x = 0; x < Frame.w; ++x) {
					if ((row[x] >> 24) != 0xFF) return false;
				}
			}
			return true;
		}

		void Convert() const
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

		mutable uint32_t lut[256] {};
		mutable bool lutValid = false;
		mutable Hash lutVersion;
		mutable BlitFlags lutFlags = BlitFlags::NONE;
		mutable uint32_t lutTint = 0;
		mutable int lutKey = -1;
		mutable bool lutOpaque = false;
		mutable std::vector<uint32_t> converted;
		mutable bool convertedValid = false;
	};

}

class FBVideoDriver : public Video {
public:
	~FBVideoDriver() noexcept override
	{
		scratch = nullptr;
		DestroyBuffers();
	}

	int Init() override { return GEM_OK; }
	void SetWindowTitle(const char*) override { /* no window */ }
	bool SetFullscreenMode(bool) override { return false; }
	bool ToggleGrabInput() override { return false; }
	void CaptureMouse(bool) override { /* the host owns the pointer */ }
	int GetDisplayRefreshRate() const override
	{
		const FramebufferHost* host = FramebufferHost::Get();
		return host ? host->RefreshRate() : 60;
	}
	int GetVirtualRefreshCap() const override { return 0; }
	void StartTextInput() override
	{
		textInput = true;
		if (FramebufferHost* host = FramebufferHost::Get()) host->TextInput(true);
	}
	void StopTextInput() override
	{
		textInput = false;
		if (FramebufferHost* host = FramebufferHost::Get()) host->TextInput(false);
	}
	bool InTextInput() override { return textInput; }
	bool TouchInputEnabled() override { return false; }
	void ConfigurePointer(int, int, int, int) override { /* controller mode has its own settings */ }

	Holder<Sprite2D> CreateSprite(const Region& rgn, void* pixels, const PixelFormat& fmt) override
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
		return MakeHolder<FBSprite>(rgn, pixels, WithShifts(fmt), uint16_t(rgn.w * fmt.Bpp));
	}

	void BlitSprite(const Holder<Sprite2D>& spr, const Region& src, Region dst, BlitFlags flags, Color tint) override
	{
		dst.x -= spr->Frame.x;
		dst.y -= spr->Frame.y;
		BlitSpriteClipped(spr, src, dst, flags, tint);
	}

	void BlitGameSprite(const Holder<Sprite2D>& spr, const Point& p, BlitFlags flags, Color tint) override
	{
		const Region src(Point(), spr->Frame.size);
		const Region dst(p - spr->Frame.origin, spr->Frame.size);
		BlitSpriteClipped(spr, src, dst, flags, tint);
	}

	void BlitVideoBuffer(const VideoBufferPtr& buf, const Point& p, BlitFlags flags, Color tint) override
	{
		auto& source = static_cast<FBBuffer&>(*buf);
		const Region& r = buf->Rect();
		BlitBuffer(source, Region(Point(), r.size), Region(r.origin + p, r.size), flags, tint);
	}

	void BlitVideoBufferFully(const VideoBufferPtr& buf, BlitFlags flags, Color tint) override
	{
		auto& source = static_cast<FBBuffer&>(*buf);
		const Region target(Point(), drawingBuffer->Size());
		if (source.Size() != target.size) {
			// zoomed game window: nearest neighbour into the whole target
			FBBuffer& dst = Current();
			Stretch(source.View(), dst.View());
			dst.Touch(target);
			return;
		}
		BlitBuffer(source, Region(Point(), source.Size()), target, flags, tint);
	}

	Holder<Sprite2D> GetScreenshot(Region r, const VideoBufferPtr& buf) override
	{
		Surface from;
		if (buf) {
			from = static_cast<FBBuffer&>(*buf).View();
		} else {
			from = Surface { framePixels, screenSize.w, screenSize.h, screenSize.w };
		}
		if (r.w <= 0 || r.h <= 0) r = Region(0, 0, from.w, from.h);
		r = r.Intersect(Region(0, 0, from.w, from.h));
		if (!from.pixels || r.size.IsInvalid()) return nullptr;
		uint32_t* copy = static_cast<uint32_t*>(malloc(size_t(r.w) * size_t(r.h) * 4));
		for (int y = 0; y < r.h; ++y) {
			for (int x = 0; x < r.w; ++x) {
				copy[size_t(y) * size_t(r.w) + size_t(x)] = from.pixels[size_t(r.y + y) * size_t(from.pitch) + size_t(r.x + x)] | 0xFF000000;
			}
		}
		return MakeHolder<FBSprite>(Region(0, 0, r.w, r.h), copy, DisplayFormat(), uint16_t(r.w * 4));
	}

	void SetGamma(int, int) override { /* brightness and contrast are not applied (as SDL 2 without OpenGL) */ }

private:
	void Wait(uint32_t) override { /* the host paces frames */ }

	VideoBuffer* NewVideoBuffer(const Region& r, BufferFormat fmt) override
	{
		if (r.w < 0 || r.h < 0 || r.w > 16384 || r.h > 16384) return nullptr;
		return new FBBuffer(r, fmt);
	}

	void SwapBuffers(VideoBuffers& toDraw) override
	{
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

	int PollEvents() override
	{
		FramebufferHost* host = FramebufferHost::Get();
		if (host && EvntManager) {
			host->PollInput([this](Event&& e) {
				if (EvntManager) EvntManager->DispatchEvent(std::move(e));
			});
		}
		return GEM_OK;
	}

	int CreateDriverDisplay(const char*, bool) override
	{
		if (screenSize.w <= 0 || screenSize.h <= 0 || screenSize.w > 8192 || screenSize.h > 8192) return GEM_ERROR;
		scratch = CreateBuffer(Region(Point(), screenSize), BufferFormat::DISPLAY_ALPHA);
		return scratch ? GEM_OK : GEM_ERROR;
	}

	bool ResizeDriverDisplay() override
	{
		if (screenSize.w <= 0 || screenSize.h <= 0 || screenSize.w > 8192 || screenSize.h > 8192) return false;
		scratch = CreateBuffer(Region(Point(), screenSize), BufferFormat::DISPLAY_ALPHA);
		return scratch != nullptr;
	}

	FBBuffer& Current() const
	{
		assert(drawingBuffer);
		return static_cast<FBBuffer&>(*drawingBuffer);
	}

	Region RenderClip() const
	{
		return screenClip.Intersect(Region(Point(), drawingBuffer->Size()));
	}

	BlitState MakeState(BlitFlags flags, const Region& dst) const
	{
		BlitState st;
		st.flags = flags;
		if ((flags & BlitFlags::STENCIL_MASK) && stencilBuffer) {
			auto& stencil = static_cast<FBBuffer&>(*stencilBuffer);
			st.stencil = stencil.View();
			st.stencilOrigin = stencil.Origin();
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
		} else {
			st.flags &= ~BlitFlags::STENCIL_MASK;
		}
		(void) dst;
		return st;
	}

	void BlitSpriteClipped(const Holder<Sprite2D>& spr, const Region& src, const Region& dst, BlitFlags flags, const Color& tint)
	{
		const Region clip = RenderClip();
		const Region target = dst.Intersect(clip);
		if (target.size.IsInvalid() || src.size.IsInvalid()) return;

		if (spr->renderFlags & BlitFlags::MIRRORX) flags ^= BlitFlags::MIRRORX;
		if (spr->renderFlags & BlitFlags::MIRRORY) flags ^= BlitFlags::MIRRORY;
		flags |= spr->renderFlags & BlitFlags::BLEND_MASK;
		if (!spr->HasTransparency()) flags &= ~BlitFlags::BLENDED;

		const PixelFormat& fmt = spr->Format();
		SpriteSource source;
		source.w = spr->Frame.w;
		source.h = spr->Frame.h;
		// the sprite's src rectangle, limited to the sprite
		source.rect = src.Intersect(Region(Point(), spr->Frame.size));
		if (source.rect != src) return; // callers pass rectangles within the sprite
		BlitState st = MakeState(flags, target);
		const FBSprite* fbs = dynamic_cast<const FBSprite*>(spr.get());
		if (fmt.Bpp == 1 && !fmt.palette) return; // nothing to draw it with
		if (fmt.Bpp == 1 && fbs) {
			// shading goes into the colour table (as SDL drivers shade the palette)
			BlitFlags shade = flags & (BlitFlags::GREY | BlitFlags::SEPIA | BlitFlags::COLOR_MOD | BlitFlags::ALPHA_MOD);
			if (shade & BlitFlags::GREY) shade &= ~BlitFlags::SEPIA;
			if (flags & (BlitFlags::ONE_MINUS_DST | BlitFlags::DST | BlitFlags::SRC)) shade |= BlitFlags(0x40000000); // entry 0 black
			source.pixels8 = static_cast<const uint8_t*>(spr->LockSprite());
			source.pitch = spr->GetPitch();
			source.lut = fbs->Colors(shade, tint);
			source.lutOpaque = fbs->ColorsOpaque();
			st.flags &= ~(BlitFlags::GREY | BlitFlags::SEPIA | BlitFlags::COLOR_MOD | BlitFlags::ALPHA_MOD);
			Blit(Current().View(), target, dst, source, st, tint);
		} else if (fmt.Bpp == 4 && IsDisplayFormat(fmt)) {
			source.pixels32 = static_cast<const uint32_t*>(spr->LockSprite());
			source.pitch = spr->GetPitch() / 4;
			source.opaque = fbs && fbs->opaque;
			Blit(Current().View(), target, dst, source, st, tint);
		} else if (fbs) {
			source.pixels32 = fbs->Converted();
			if (!source.pixels32) return;
			source.pitch = spr->Frame.w;
			source.opaque = fbs->opaque;
			Blit(Current().View(), target, dst, source, st, tint);
		} else {
			return; // every sprite comes from CreateSprite
		}
		Current().Touch(target);
	}

	void BlitBuffer(FBBuffer& from, const Region& src, const Region& dst, BlitFlags flags, const Color& tint)
	{
		const Region target = dst.Intersect(RenderClip());
		if (target.size.IsInvalid()) return;
		SpriteSource source;
		source.w = from.Size().w;
		source.h = from.Size().h;
		source.rect = src;
		source.pixels32 = from.pixels.data();
		source.pitch = source.w;
		source.opaque = from.opaque;
		BlitState st = MakeState(flags, target);
		Blit(Current().View(), target, dst, source, st, tint);
		Current().Touch(target);
	}

	void DrawRectImp(const Region& rgn, const Color& color, bool fill, BlitFlags flags) override
	{
		const Region clip = RenderClip();
		FBBuffer& buf = Current();
		const Shade mode = PrimitiveShade(color, flags);
		if (fill) {
			const Region r = rgn.Intersect(clip);
			FillShaded(buf.View(), r, color, mode);
			buf.Touch(r);
		} else {
			HLine(buf.View(), rgn.x, rgn.x + rgn.w - 1, rgn.y, clip, color, mode);
			HLine(buf.View(), rgn.x, rgn.x + rgn.w - 1, rgn.y + rgn.h - 1, clip, color, mode);
			VLine(buf.View(), rgn.x, rgn.y, rgn.y + rgn.h - 1, clip, color, mode);
			VLine(buf.View(), rgn.x + rgn.w - 1, rgn.y, rgn.y + rgn.h - 1, clip, color, mode);
			buf.Touch(rgn.Intersect(clip));
		}
	}

	void DrawPointImp(const BasePoint& p, const Color& color, BlitFlags flags) override
	{
		const Region clip = RenderClip();
		if (!clip.PointInside(Point(p.x, p.y))) return;
		FBBuffer& buf = Current();
		PlotShaded(buf.View(), p.x, p.y, color, PrimitiveShade(color, flags));
		buf.Touch(Region(p.x, p.y, 1, 1));
	}

	void DrawPointsImp(const std::vector<BasePoint>& points, const Color& color, BlitFlags flags) override
	{
		const Region clip = RenderClip();
		FBBuffer& buf = Current();
		const Shade mode = PrimitiveShade(color, flags);
		Surface s = buf.View();
		for (const BasePoint& p : points) {
			if (clip.PointInside(Point(p.x, p.y))) PlotShaded(s, p.x, p.y, color, mode);
		}
		buf.Touch(clip);
	}

	void DrawCircleImp(const Point& origin, uint16_t r, const Color& color, BlitFlags flags) override
	{
		DrawPoints(PlotCircle(origin, r, 0xff), color, flags);
	}

	void DrawEllipseImp(const Region& rect, const Color& color, BlitFlags flags) override
	{
		DrawPoints(PlotEllipse(rect), color, flags);
	}

	void DrawPolygonImp(const Gem_Polygon* poly, const Point& origin, const Color& color, bool fill, BlitFlags flags) override
	{
		if (!poly || poly->Count() == 0) return;
		const Region clip = RenderClip();
		FBBuffer& buf = Current();
		const Shade mode = PrimitiveShade(color, flags);
		if (fill) {
			for (const auto& lineSegments : poly->rasterData) {
				for (const auto& segment : lineSegments) {
					const Point a = segment.first + origin;
					const Point b = segment.second + origin;
					HLine(buf.View(), a.x, b.x, a.y, clip, color, mode);
				}
			}
		} else {
			const Point first = poly->vertices[0] - poly->BBox.origin + origin;
			Point prev = first;
			for (size_t i = 1; i < poly->Count(); ++i) {
				const Point v = poly->vertices[i] - poly->BBox.origin + origin;
				Line(buf.View(), prev, v, clip, color, mode);
				prev = v;
			}
			Line(buf.View(), prev, first, clip, color, mode);
		}
		buf.Touch(Region(poly->BBox.origin - poly->BBox.origin + origin, poly->BBox.size).Intersect(clip));
	}

	void DrawLineImp(const BasePoint& start, const BasePoint& end, const Color& color, BlitFlags flags) override
	{
		const Region clip = RenderClip();
		FBBuffer& buf = Current();
		Line(buf.View(), Point(start.x, start.y), Point(end.x, end.y), clip, color, PrimitiveShade(color, flags));
		Region touched = Region::RegionFromPoints(Point(start.x, start.y), Point(end.x, end.y));
		touched.w += 1;
		touched.h += 1;
		buf.Touch(touched.Intersect(clip));
	}

	void DrawLinesImp(const std::vector<Point>& points, const Color& color, BlitFlags flags) override
	{
		for (size_t i = 0; i + 1 < points.size(); i += 2) {
			DrawLineImp(BasePoint(points[i].x, points[i].y), BasePoint(points[i + 1].x, points[i + 1].y), color, flags);
		}
	}

	static Shade PrimitiveShade(const Color& color, BlitFlags flags)
	{
		if ((flags & BlitFlags::BLENDED) && color.a < 0xff) return Shade::Blend;
		if (flags & BlitFlags::HALFTRANS) return Shade::Half;
		if (flags & BlitFlags::MOD) return Shade::Tint;
		return Shade::None;
	}

	VideoBufferPtr scratch;
	std::vector<uint32_t> ownFrame;
	uint32_t* framePixels = nullptr;
	bool textInput = false;
};

}

#include "plugindef.h"

GEMRB_PLUGIN(0x5E1D0F2, "Framebuffer Video Driver")
PLUGIN_DRIVER(FBVideoDriver, "fb")
END_PLUGIN()
