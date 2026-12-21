// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// A small CPU implementation of Valhalla's gfx2d service (SPEC §6.3) for the native client host
// (ValhallaClientHost.cpp --gfx2d): the imports the framebuffer driver's gfx2d mode uses
// (Gfx2dRenderer.cpp), checked as Valhalla checks them, drawn as Valhalla's CPU reference renderer
// (crates/runtime/src/gfx2d/cpu.rs) draws axis-aligned nearest-neighbour quads. It is for
// screenshots and tests of that mode without Valhalla; its pictures may differ from Valhalla's by
// a step of rounding in the float blend modes, and it has no fonts, lines or ellipses (the driver
// uses none of them).

#ifndef GEMRB_CLIENT_GFX2DREFERENCE_H
#define GEMRB_CLIENT_GFX2DREFERENCE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace GemRB {

class Gfx2dReference {
public:
	static constexpr uint32_t MaxSide = 4096;
	static constexpr uint32_t MaxTextures = 16384;
	static constexpr uint64_t MaxTextureBytes = 256ull << 20;
	static constexpr uint32_t MaxPalettes = 2047;
	static constexpr uint32_t MaxBatchBytes = 8u << 20;
	static constexpr uint32_t MaxBatchCommands = 1u << 18;

	/** The screen (target 0) at the host's render size: recreated opaque black on a change. */
	void SetScreen(uint32_t w, uint32_t h);

	int32_t Caps(void* out, size_t cap) const;
	int32_t TextureCreate(uint32_t w, uint32_t h, uint32_t format, const void* data);
	int32_t TextureUpdate(uint32_t tex, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data, size_t len, uint32_t stride);
	int32_t PaletteCreate(const void* entries, uint32_t count);
	int32_t Destroy(uint32_t kind, uint32_t handle);
	int32_t Batch(const void* data, size_t len);
	int32_t LastError(char* out, size_t cap) const;

	const std::vector<uint32_t>& Screen() const { return screen.data32; }
	uint32_t ScreenW() const { return screen.w; }
	uint32_t ScreenH() const { return screen.h; }
	/** A batch drew to the screen since the last call. */
	bool TakeDrawn();
	uint32_t LiveTextures() const { return liveTextures; }
	uint64_t TextureBytes() const { return textureBytes; }
	uint32_t LivePalettes() const { return livePalettes; }

	uint64_t batches = 0;
	uint64_t quads = 0;
	uint64_t maskedQuads = 0; // drawn with a mask (SET_MASK)
	uint64_t palettesMade = 0;
	double batchMs = 0; // time spent drawing batches

private:
	struct Tex {
		uint32_t w = 0;
		uint32_t h = 0;
		uint32_t format = 0; // 0 RGBA8, 1 INDEX8, 2 ALPHA8
		bool target = false;
		bool live = false;
		uint16_t gen = 0;
		std::vector<uint8_t> data8; // INDEX8, ALPHA8
		std::vector<uint32_t> data32; // RGBA8
	};
	struct Pal {
		std::array<uint32_t, 256> entries {};
		bool live = false;
		uint16_t gen = 0;
	};

	int32_t Fail(int32_t code, const std::string& why);
	Tex* TexOf(uint32_t handle);
	Pal* PalOf(uint32_t handle);
	bool Run(const uint8_t* p, size_t len, uint32_t count, bool execute);
	// SET_MASK's state: the texture (nullptr: none), where it lies in the target, dither
	struct Mask {
		const Tex* tex = nullptr;
		int32_t x = 0;
		int32_t y = 0;
		bool dither = false;
	};
	void Quad(Tex& dst, const int32_t* clip, uint32_t blend, const Tex* src, const Pal* pal, const float* q, uint32_t tint, uint32_t flags, const Mask& mask);
	void FillRect(Tex& dst, const int32_t* clip, uint32_t blend, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color);

	Tex screen;
	std::vector<Tex> textures;
	std::vector<Pal> palettes;
	uint64_t textureBytes = 0;
	uint32_t liveTextures = 0;
	uint32_t livePalettes = 0;
	std::string error;
	int32_t lastCode = 0;
	bool drawn = false;
};

}

#endif
