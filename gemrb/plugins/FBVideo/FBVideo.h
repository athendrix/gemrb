// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The framebuffer video driver ("fb", fork/CLIENT.md M5): GemRB's Video interface without SDL, for
// the Valhalla client module and headless runs. It has two ways to make a frame:
//
// - software: every drawing buffer is an RGBA8 array, sprites are drawn into them by the blitters
//   (Blitter.h) and the buffers are composed into one framebuffer, which the host presents
//   (fb_present);
// - gfx2d (Gfx2dRenderer.h): when the host has Valhalla's 2D drawing service (SPEC §6.3) the
//   draws are recorded and handed to the host as batches: sprites become textures (8-bit ones
//   indexed, drawn with a palette), buffers render targets, and the host draws on its GPU or its
//   own CPU renderer. Only what the service cannot express (wall stencils, a few blend modes of
//   true-colour sprites, the greyscale and sepia of those, oversized sprites, movie frames) is
//   shaded here and drawn as an image.
//
// The way is chosen once, when the display is made (FramebufferHost::Gfx2d()).

#ifndef FBVIDEO_FBVIDEO_H
#define FBVIDEO_FBVIDEO_H

#include "Blitter.h"

#include "Video/Video.h"

#include <memory>
#include <vector>

namespace GemRB {

class Gfx2dRenderer;
class Gfx2dHost;

/** RGBA8 in memory: R at the lowest address, so on little-endian targets 0xAABBGGRR. */
const PixelFormat& FBDisplayFormat();
/** fmt with the shifts and losses its masks give (importers often pass only the masks). */
PixelFormat FBWithShifts(const PixelFormat& fmt);
bool FBIsDisplayFormat(const PixelFormat& fmt);

class FBBuffer : public VideoBuffer {
public:
	/** withPixels: the buffer is an RGBA8 array (software frames, and stencils); otherwise the
	 * gfx2d renderer keeps it as a render target and the array is made only if asked for. */
	FBBuffer(const Region& r, Video::BufferFormat fmt, bool withPixels);
	~FBBuffer() override;

	Surface View() { return Surface { pixels.data(), rect.w, rect.h, rect.w }; }
	/** The buffer as an RGBA8 array from now on (a stencil in gfx2d mode): zeroed. */
	void MakeCpu();

	void Clear(const Region& rgn) override;
	void CopyPixels(const Region& bufDest, const void* pixelBuf, const int* pitch = nullptr, ...) override;
	bool RenderOnDisplay(void*) const override { return true; }

	/** Something may have been drawn in r (buffer coordinates). */
	void Touch(const Region& r)
	{
		if (r.size.IsInvalid()) return;
		dirty = dirty.size.IsInvalid() ? r : Region::RegionEnclosingRegions(dirty, r);
		++version;
	}

	Video::BufferFormat format;
	std::vector<uint32_t> pixels;
	// what was drawn since the buffer was last cleared (composition reads only this)
	Region dirty;
	bool opaque = false;
	bool cpu = true; // pixels holds the buffer (false: a gfx2d render target)
	const uint32_t id; // the gfx2d renderer's name for it
	uint64_t version = 0; // counts the changes to its pixels (draws, clears): a stencil's masks follow it
};

class FBSprite : public Sprite2D {
public:
	FBSprite(const Region& rgn, void* px, const PixelFormat& fmt, uint16_t pitch) noexcept;
	FBSprite(const FBSprite& other) noexcept;
	~FBSprite() noexcept override;

	Holder<Sprite2D> copy() const override { return MakeHolder<FBSprite>(*this); }

	void UnlockSprite() override;

	/** The colours of the palette after the shading the flags ask for (cached). */
	const uint32_t* Colors(BlitFlags shade, const Color& tint) const;
	/** Every colour of the table Colors last returned has alpha 255. */
	bool ColorsOpaque() const { return lutOpaque; }
	/** The sprite in RGBA8, for formats other than 8-bit paletted and RGBA8: converted on the
	 * first draw and again after the pixels change (UnlockSprite), never per blit. */
	const uint32_t* Converted() const;
	/** The pixels a texture of this sprite is made from: the sprite's own (8-bit, RGBA8) or the
	 * converted copy; nullptr if there are none. */
	const void* TexturePixels() const;

	/** No pixel with alpha below 255 (32-bit sprites only; for others once Converted). */
	mutable bool opaque = false;
	/** The gfx2d renderer's memo of this sprite's texture and palette (Gfx2dRenderer.cpp). */
	mutable uint32_t gfxTexture = 0;
	mutable uint32_t gfxTextureGen = 0;
	mutable uint32_t gfxPalette = 0;
	mutable uint32_t gfxPaletteGen = 0;

protected:
	void UpdatePalette() noexcept override { lutValid = false; }
	void UpdateColorKey() noexcept override { lutValid = false; }

private:
	void Analyse() noexcept;
	bool OpaqueRows(const uint32_t* px, int pitchPx) const noexcept;
	void Convert() const;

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

/** What a sprite draw shades on the CPU (paletted through its colour table, RGBA8 directly):
 * the source of the software blitters and of the gfx2d renderer's images. false: nothing to draw
 * it with. */
bool FBSpriteSource(const Holder<Sprite2D>& spr, const Region& src, BlitFlags& flags, const Color& tint, SpriteSource& source);

class FBVideoDriver : public Video {
public:
	FBVideoDriver() noexcept;
	~FBVideoDriver() noexcept override;

	int Init() override { return GEM_OK; }
	void SetWindowTitle(const char*) override { /* no window */ }
	bool SetFullscreenMode(bool) override { return false; }
	bool ToggleGrabInput() override { return false; }
	void CaptureMouse(bool) override { /* the host owns the pointer */ }
	int GetDisplayRefreshRate() const override;
	int GetVirtualRefreshCap() const override { return 0; }
	void StartTextInput() override;
	void StopTextInput() override;
	bool InTextInput() override { return textInput; }
	bool TouchInputEnabled() override { return false; }
	void ConfigurePointer(int, int, int, int) override { /* controller mode has its own settings */ }

	Holder<Sprite2D> CreateSprite(const Region& rgn, void* pixels, const PixelFormat& fmt) override;
	void BlitSprite(const Holder<Sprite2D>& spr, const Region& src, Region dst, BlitFlags flags, Color tint) override;
	void BlitGameSprite(const Holder<Sprite2D>& spr, const Point& p, BlitFlags flags, Color tint) override;
	void BlitVideoBuffer(const VideoBufferPtr& buf, const Point& p, BlitFlags flags, Color tint) override;
	void BlitVideoBufferFully(const VideoBufferPtr& buf, BlitFlags flags, Color tint) override;
	Holder<Sprite2D> GetScreenshot(Region r, const VideoBufferPtr& buf) override;
	VideoBufferPtr CreateStencilBuffer(const Region& r) override;
	void SetGamma(int, int) override { /* brightness and contrast are not applied (as SDL 2 without OpenGL) */ }

	/** The gfx2d renderer, when frames go through it (tests, measurements). */
	Gfx2dRenderer* Renderer() const { return renderer.get(); }

private:
	void Wait(uint32_t) override { /* the host paces frames */ }
	VideoBuffer* NewVideoBuffer(const Region& r, BufferFormat fmt) override;
	void SwapBuffers(VideoBuffers& toDraw) override;
	int PollEvents() override;
	int CreateDriverDisplay(const char*, bool) override;
	bool ResizeDriverDisplay() override;

	FBBuffer& Current() const;
	Region RenderClip() const { return screenClip.Intersect(Region(Point(), drawingBuffer->Size())); }
	BlitState MakeState(BlitFlags flags) const;
	void BlitSpriteClipped(const Holder<Sprite2D>& spr, const Region& src, const Region& dst, BlitFlags flags, const Color& tint);
	void BlitBuffer(FBBuffer& from, const Region& src, const Region& dst, BlitFlags flags, const Color& tint);
	/** Primitives as pixel rectangles: drawn here into a buffer with pixels, else recorded. */
	void FillRects(const std::vector<Region>& rects, const Color& color, Shade mode);

	void DrawRectImp(const Region& rgn, const Color& color, bool fill, BlitFlags flags) override;
	void DrawPointImp(const BasePoint& p, const Color& color, BlitFlags flags) override;
	void DrawPointsImp(const std::vector<BasePoint>& points, const Color& color, BlitFlags flags) override;
	void DrawCircleImp(const Point& origin, uint16_t r, const Color& color, BlitFlags flags) override;
	void DrawEllipseImp(const Region& rect, const Color& color, BlitFlags flags) override;
	void DrawPolygonImp(const Gem_Polygon* poly, const Point& origin, const Color& color, bool fill, BlitFlags flags) override;
	void DrawLineImp(const BasePoint& start, const BasePoint& end, const Color& color, BlitFlags flags) override;
	void DrawLinesImp(const std::vector<Point>& points, const Color& color, BlitFlags flags) override;

	static Shade PrimitiveShade(const Color& color, BlitFlags flags);

	VideoBufferPtr scratch;
	std::vector<uint32_t> ownFrame;
	uint32_t* framePixels = nullptr;
	bool textInput = false;
	std::unique_ptr<Gfx2dRenderer> renderer;
	std::vector<Region> rectScratch;
};

}

#endif
