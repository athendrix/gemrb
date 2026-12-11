// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// A video driver without a display, for the headless simulation (fork/ARCHITECTURE.md, S5): sprites
// are plain Sprite2Ds in memory (the simulation reads frame counts, sizes and, rarely, pixels from
// them), and nothing is ever drawn.

#include "Video/Video.h"

#include <algorithm>
#include <cstdlib>

namespace GemRB {

namespace {

	class NullVideoBuffer : public VideoBuffer {
	public:
		using VideoBuffer::VideoBuffer;

		void Clear(const Region&) override { /* nothing to clear */ }
		void CopyPixels(const Region&, const void*, const int* = nullptr, ...) override { /* nowhere to copy to */ }
		bool RenderOnDisplay(void*) const override { return true; }
	};

}

class NullVideoDriver : public Video {
public:
	int Init() override { return GEM_OK; }
	void SetWindowTitle(const char*) override { /* no window */ }
	bool SetFullscreenMode(bool) override { return false; }
	bool ToggleGrabInput() override { return false; }
	void CaptureMouse(bool) override { /* no mouse */ }
	int GetDisplayRefreshRate() const override { return 60; }
	int GetVirtualRefreshCap() const override { return 0; }
	void StartTextInput() override { /* no text input */ }
	void StopTextInput() override { /* no text input */ }
	bool InTextInput() override { return false; }
	bool TouchInputEnabled() override { return false; }
	void ConfigurePointer(int, int, int, int) override { /* no pointer */ }

	Holder<Sprite2D> CreateSprite(const Region& rgn, void* pixels, const PixelFormat& fmt) override
	{
		const uint16_t pitch = uint16_t(rgn.w * fmt.Bpp);
		if (!pixels) {
			// the caller fills it in (tiles, palettes): the sprite owns (and frees) the buffer
			pixels = calloc(std::max(rgn.h, 1), std::max<size_t>(pitch, 1));
		}
		return MakeHolder<Sprite2D>(rgn, pixels, fmt, pitch);
	}

	void BlitSprite(const Holder<Sprite2D>&, const Region&, Region, BlitFlags, Color) override { /* not drawn */ }
	void BlitGameSprite(const Holder<Sprite2D>&, const Point&, BlitFlags, Color) override { /* not drawn */ }
	void BlitVideoBuffer(const VideoBufferPtr&, const Point&, BlitFlags, Color) override { /* not drawn */ }
	void BlitVideoBufferFully(const VideoBufferPtr&, BlitFlags, Color) override { /* not drawn */ }
	Holder<Sprite2D> GetScreenshot(Region, const VideoBufferPtr&) override { return nullptr; }
	void SetGamma(int, int) override { /* no display */ }

private:
	void Wait(uint32_t) override { /* no frame pacing */ }
	VideoBuffer* NewVideoBuffer(const Region& rgn, BufferFormat) override { return new NullVideoBuffer(rgn); }
	void SwapBuffers(VideoBuffers&) override { /* nothing shown */ }
	int PollEvents() override { return GEM_OK; }
	int CreateDriverDisplay(const char*, bool) override { return GEM_OK; }

	void DrawRectImp(const Region&, const Color&, bool, BlitFlags) override { /* not drawn */ }
	void DrawPointImp(const BasePoint&, const Color&, BlitFlags) override { /* not drawn */ }
	void DrawPointsImp(const std::vector<BasePoint>&, const Color&, BlitFlags) override { /* not drawn */ }
	void DrawCircleImp(const Point&, uint16_t, const Color&, BlitFlags) override { /* not drawn */ }
	void DrawEllipseImp(const Region&, const Color&, BlitFlags) override { /* not drawn */ }
	void DrawPolygonImp(const Gem_Polygon*, const Point&, const Color&, bool, BlitFlags) override { /* not drawn */ }
	void DrawLineImp(const BasePoint&, const BasePoint&, const Color&, BlitFlags) override { /* not drawn */ }
	void DrawLinesImp(const std::vector<Point>&, const Color&, BlitFlags) override { /* not drawn */ }
};

}

#include "plugindef.h"

GEMRB_PLUGIN(0x5E1D0F1, "Null Video Driver")
PLUGIN_DRIVER(NullVideoDriver, "none")
END_PLUGIN()
