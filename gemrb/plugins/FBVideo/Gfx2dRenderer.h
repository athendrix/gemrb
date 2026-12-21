// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The framebuffer driver's gfx2d mode (FBVideo.h, fork/CLIENT.md "Drawing through gfx2d"): GemRB's
// draws recorded as they come and handed to Valhalla's 2D drawing service (SPEC §6.3) as batches
// at the end of each frame, so the host draws them on its GPU or with its own CPU renderer.
//
// - Sprites become textures, made the first time one is drawn and kept in a cache bounded by
//   bytes and count (least recently used first out; never one the frame being drawn uses): 8-bit
//   sprites as INDEX8, the others as RGBA8. Copies of a sprite share its pixels and its texture;
//   a sprite whose pixels change (UnlockSprite) or go gets a new one.
// - 8-bit sprites draw with a gfx2d palette made from the sprite's palette as the effect, tint
//   and blend mode want it (the software driver's colour table: grey, sepia, tints, the colour
//   key; for the blend modes gfx2d lacks, the colours a pass needs), cached the same way.
// - GemRB's buffers (the game window, each GUI window, the cursor's) are render targets; the frame
//   is their composition on the screen, scaled to fit the host's screen when the engine's screen
//   has another size (nearest neighbour, centred, as the host scales a presented framebuffer).
// - Fills, lines, points and polygons are rectangles (FILL_RECTS), drawn pixel for pixel as the
//   software driver draws them.
// - Sprites behind walls are drawn by the host with a mask (SET_MASK, feature 26): the wall
//   stencil's channel copied into an ALPHA8 texture, made again only when the stencil changes
//   (the viewport moved). A host without masks, and a faded (not dithered) sprite in a blend
//   mode whose colour does not follow its alpha, get the image below instead.
// - What gfx2d cannot express is shaded here and drawn as an image (an RGBA8 texture updated
//   each frame): sprites behind walls where a mask cannot do it (above), true-colour sprites in
//   grey or sepia or with a blend mode other than none, alpha and additive, sprites larger than
//   the host's textures, and movie frames.
// - Nothing is read back. A screenshot (a save's preview) draws the buffer's last frame again
//   with the software blitters (Replay).
//
// Calls to the host are made only where it allows them (Gfx2dHost::CallsAllowed: Valhalla's init
// and render); draws made elsewhere (a loading screen in an update) wait for the next frame.

#ifndef FBVIDEO_GFX2DRENDERER_H
#define FBVIDEO_GFX2DRENDERER_H

#include "Blitter.h"

#include "Video/Video.h"

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <unordered_map>
#include <vector>

namespace GemRB {

class FBBuffer;
class Gfx2dHost;

/** gfx2d's blend modes (SPEC §6.3). */
enum class GfxBlend : uint8_t {
	None = 0,
	Alpha = 1,
	Premultiplied = 2,
	Add = 3,
	Multiply = 4,
	Mod = 5
};

/** How a source colour s (its effect applied) with alpha a becomes a texel for one pass. */
enum class Texel : uint8_t {
	Same, // s with alpha a
	OpaqueKey, // s at full alpha, or nothing (a = 0)
	WhiteKey, // s; white where a = 0 (MOD: no change)
	ZeroKey, // s; transparent black where a = 0 (MULTIPLY, ADD: no change)
	Square, // s * s at full alpha (ADD: the SRC mode)
	ZeroAlpha, // s with alpha 0 (MULTIPLY: d + s * d, the DST mode)
	Invert, // 1 - s (MOD: d * (1 - s)); white where a = 0
	Opaque // s at full alpha; transparent black where a = 0
};

struct Gfx2dPass {
	GfxBlend blend = GfxBlend::Alpha;
	Texel texel = Texel::Same;
};

struct Gfx2dPasses {
	uint8_t count = 1;
	Gfx2dPass pass[2];
};

/** The gfx2d passes that give a BlitFlags blend mode (the software driver's, Blitter.h): one, or
 * two for ONE_MINUS_DST (d * (1 - s), then + s). paletted: an 8-bit sprite (mode none keeps its
 * colour key); opaqueTarget: drawn into a buffer whose alpha is never shown. */
Gfx2dPasses PassesFor(Mode mode, bool paletted, bool opaqueTarget = true);
/** One texel of a pass, from s (0xAABBGGRR; its alpha is ignored) and the effective alpha a. */
uint32_t PassTexel(Texel t, uint32_t s, uint32_t a);

class Gfx2dRenderer {
public:
	explicit Gfx2dRenderer(Gfx2dHost& host);
	~Gfx2dRenderer();
	Gfx2dRenderer(const Gfx2dRenderer&) = delete;
	Gfx2dRenderer& operator=(const Gfx2dRenderer&) = delete;

	/** The renderer of the running driver (buffers and sprites tell it when they change). */
	static Gfx2dRenderer* Active();

	/** Asks the host for its limits; false: no service (the driver draws frames itself). */
	bool Start();

	// ---- recording (any phase); target is never a buffer with pixels
	/** A sprite draw as the driver checked it: src (within the sprite) to dst (same size), the
	 * part clipped of dst, the flags and stencil (BlitState), the tint. */
	void Sprite(FBBuffer& target, const Holder<Sprite2D>& spr, const Region& src, const Region& dst, const Region& clipped, const BlitState& st, const Color& tint);
	void BufferBlit(FBBuffer& target, FBBuffer& from, const Region& src, const Region& dst, const Region& clipped, BlitFlags flags, const Color& tint);
	/** from scaled over the whole of target (the zoomed game window). */
	void Stretch(FBBuffer& target, FBBuffer& from);
	void Fill(FBBuffer& target, const std::vector<Region>& rects, const Color& color, Shade mode);
	void Clear(FBBuffer& target, const Region& r);
	/** RGBA8 pixels replacing r of target (movie frames). */
	void Copy(FBBuffer& target, const Region& r, std::vector<uint32_t>&& rgba);
	/** The frame: these buffers composed in order on the screen. */
	void Compose(const std::deque<VideoBuffer*>& toDraw, const Size& engine);
	/** Hands what was recorded to the host, if it allows calls now. */
	void Flush();

	void BufferGone(uint32_t id);
	void PixelsGone(const void* pixels);

	/** The buffer's draws of the last frame (and any since), drawn into out with the software
	 * blitters; buffer nullptr: the last composed frame at the engine's size. */
	void Replay(const FBBuffer* buffer, const Surface& out);

	struct Stats {
		uint64_t frames = 0;
		uint64_t batches = 0;
		uint64_t commands = 0; // gfx2d commands in the last frame
		uint64_t batchBytes = 0; // in the last frame
		uint64_t textureUploads = 0; // textures made (all frames)
		uint64_t uploadBytes = 0;
		uint64_t paletteUploads = 0;
		uint64_t evictions = 0;
		uint64_t imagePixels = 0; // shaded here and drawn as images (all frames)
		uint64_t errors = 0; // batches or calls the host refused
		uint64_t unchanged = 0; // frames with nothing new, not sent (the screen shows them already)
		uint64_t composedPixels = 0; // screen pixels composed (all frames)
		uint64_t maskedSprites = 0; // sprites behind walls drawn with a mask (all frames)
		uint64_t maskUploads = 0; // mask textures made (all frames)
		uint32_t liveMasks = 0;
		uint32_t liveTextures = 0;
		uint64_t liveTextureBytes = 0;
		uint32_t livePalettes = 0;
		uint32_t targets = 0;
		uint64_t targetBytes = 0;
	};
	const Stats& GetStats() const { return stats; }
	/** Where the engine's screen was drawn on the host's screen in the last frame. */
	Region LastFit() const { return lastFit; }

private:
	enum class Op : uint8_t {
		Sprite,
		BufferBlit,
		Stretch,
		Fill,
		Clear,
		Image,
		Compose
	};

	// a copy of one channel of a wall stencil (a CPU buffer) as it was when a sprite was drawn
	// behind it: the host's mask is made from it, and screenshots (Replay) shade with it
	struct MaskSnap {
		uint32_t id = 0; // the stencil buffer
		uint64_t version = 0; // its FBBuffer::version then
		uint8_t shift = 24; // the channel
		Size size;
		uint64_t serial = 0; // names it for the mask textures
		std::vector<uint8_t> values; // the channel, row by row
	};

	struct Cmd {
		Op op = Op::Sprite;
		Shade shade = Shade::None;
		uint32_t target = 0; // buffer id
		uint32_t aux = 0; // source buffer id, first rectangle, image or composition index
		uint32_t count = 0; // rectangles
		BlitFlags flags = BlitFlags::NONE;
		Color tint;
		Region src; // in the sprite or source buffer
		Region dst; // in the target buffer (already clipped)
		Holder<Sprite2D> sprite;
		Holder<Palette> palette; // the sprite's when it was drawn (BlitGameSpriteWithPalette lends one)
		uint64_t paletteVersion = 0; // its version then
		std::shared_ptr<const MaskSnap> mask; // a sprite behind a wall: the stencil
		Point maskAt; // the stencil's origin in the target
		bool dither = false; // dithered (else faded) where the stencil is set
	};

	struct Image {
		Size size;
		Gfx2dPasses passes;
		std::vector<uint32_t> pixels[2];
	};

	struct ComposeItem {
		uint32_t id = 0;
		Region rect; // the buffer on the engine's screen
		Region dirty; // what to draw of it (buffer coordinates)
		bool opaque = false;
	};

	struct Composition {
		Size engine;
		std::vector<ComposeItem> items;
		bool operator==(const Composition& other) const;
	};

	struct Frame {
		std::vector<Cmd> cmds;
		std::vector<Region> rects;
		std::vector<Image> images;
		std::vector<Composition> compositions;
		std::unordered_map<uint32_t, Region> changed; // by buffer: what its draws covered
		size_t imageBytes = 0;
		void Clear();
	};

	struct Buffer {
		Size size;
		int32_t handle = 0; // the render target (0: not made yet)
		bool gone = false;
		bool failed = false; // the host refused it (logged once)
		bool opaque = false; // its alpha is never shown
	};

	// a texture or a palette in a cache (least recently used first out)
	struct Entry {
		uint64_t key[3] = { 0, 0, 0 };
		const void* pixels = nullptr; // textures: what it was made of
		Holder<Palette> palette; // palettes: kept, so its address names it alone
		int32_t handle = 0;
		size_t bytes = 0;
		uint64_t frame = 0; // last frame that drew with it
		uint32_t gen = 0;
		uint32_t prev = 0; // LRU list, by index + 1
		uint32_t next = 0;
		bool live = false;
	};

	struct KeyHash {
		size_t operator()(const std::array<uint64_t, 3>& k) const noexcept;
	};

	struct Cache {
		std::vector<Entry> entries;
		std::vector<uint32_t> free;
		std::unordered_map<std::array<uint64_t, 3>, uint32_t, KeyHash> index;
		uint32_t head = 0; // most recently used (index + 1)
		uint32_t tail = 0;
		uint32_t live = 0;
		size_t bytes = 0;
		uint32_t gen = 0;

		uint32_t Find(const std::array<uint64_t, 3>& k) const;
		uint32_t Add(const std::array<uint64_t, 3>& k, int32_t handle, size_t bytes, uint64_t frame);
		void Use(uint32_t i, uint64_t frame);
		/** Unlinks entry i; returns its handle. */
		int32_t Remove(uint32_t i);
		void Unlink(uint32_t i);
	};

	// recording helpers
	Buffer& Track(const FBBuffer& buf);
	void Record(Cmd&& cmd);
	bool RecordImage(FBBuffer& target, const Region& dst, Image&& image);
	static bool StencilCovers(const BlitState& st, const Region& r);
	/** Whether the host can draw this stencilled sprite with a mask (SET_MASK). */
	bool Maskable(Mode mode, bool paletted, bool dither, bool opaqueTarget) const;
	/** The stencil's channel as a snapshot (shared while it does not change); nullptr: too many. */
	std::shared_ptr<const MaskSnap> Snapshot(const BlitState& st);
	/** The host's mask texture for snap (made now if need be); 0: none. */
	int32_t MaskFor(const MaskSnap& snap, bool dither, const Point& at);
	bool ShadeImage(const Holder<Sprite2D>& spr, const Region& src, const Region& dst, const Region& clipped, const BlitState& st, const Color& tint, bool opaqueTarget,
			Image& out) const;

	// translation (Flush)
	/** pending draws exactly what the screen shows already: the last frame's draws again, each into
	 * a part of its buffer the frame cleared first (the cursor, or a blinking caret, over a menu). */
	bool RepeatsShown() const;
	void Translate(const Cmd& cmd, Frame& frame, bool lastComposition);
	void DrawSpriteCmd(const Cmd& cmd);
	void DrawBufferCmd(const Cmd& cmd);
	void DrawImage(uint32_t target, const Region& dst, const Image& image);
	/** changed: what the frame drew in each buffer (nullptr: compose all of the screen). */
	void DrawComposition(const Composition& c, const std::unordered_map<uint32_t, Region>* changed);
	int32_t TargetHandle(uint32_t id);
	int32_t TextureFor(const Sprite2D& spr, bool indexed);
	int32_t PaletteFor(const Sprite2D& spr, const Holder<Palette>& pal, BlitFlags flags, const Color& tint, Texel texel);
	bool MakeRoom(size_t bytes);
	void DestroyQueued();
	void LogError(const char* what, int32_t code);
	/** Buffer id's draws in frame f, drawn into to with the software blitters. */
	void ReplayFrame(uint32_t id, const Frame& f, const Surface& to, int depth) const;

	// the batch
	void Begin();
	void Submit();
	void Need(size_t bytes);
	void Put32(uint32_t v);
	void PutF(float v);
	size_t Command(uint16_t op, uint16_t flags, size_t payload);
	void CloseRun();
	void SetTarget(uint32_t handle);
	void SetBlend(GfxBlend blend);
	void SetPalette(uint32_t palette);
	void SetClip();
	/** Room for a draw of drawBytes, then the state it needs (palette ~0u: any). */
	void Prepare(uint32_t target, GfxBlend blend, uint32_t palette, size_t drawBytes, int32_t mask = 0, const Point& maskAt = Point(), bool dither = false);
	/** SET_MASK: tex 0 clears it. */
	void SetMask(int32_t tex, const Point& at, bool dither);
	void DrawQuad(int32_t tex, const Region& src, float dx, float dy, float dw, float dh, uint32_t tint, uint32_t flip);
	void FillRect(const Region& r, uint32_t color);
	void ClearTarget(uint32_t color);
	/** Room in the scratch atlas for an image of size (atlas coordinates); flushes the batch when
	 * the atlas is full. */
	bool AtlasRoom(const Size& size, Point& at);

	Gfx2dHost& host;
	Stats stats;
	Frame pending;
	Frame last; // the frame drawn last (Replay)
	std::unordered_map<uint32_t, Buffer> buffers;
	Cache textures;
	Cache palettes;
	std::unordered_multimap<const void*, uint32_t> byPixels; // texture entries by their pixels
	std::vector<std::pair<uint32_t, int32_t>> doomed; // (kind, handle) to destroy at the next flush
	uint64_t frameNo = 0;
	Region lastFit;
	// what the screen shows (a frame that would draw it again is not sent)
	Composition shown;
	Size shownScreen;
	bool shownValid = false;

	// the host's limits (gfx_caps)
	uint32_t maxSide = 4096;
	size_t textureBudget = 96u << 20; // cached textures, besides the render targets
	uint32_t textureCount = 1500;
	uint32_t paletteCount = 1024;
	size_t targetBytes = 0;
	uint32_t targetCount = 0;
	bool masks = false; // the host has SET_MASK (feature 26)

	// stencil snapshots alive in the frames (found again while the stencil is unchanged)
	std::vector<std::weak_ptr<MaskSnap>> snaps;
	uint64_t snapSerial = 0;
	// the host's mask textures (ALPHA8), least recently used first out
	struct MaskTexture {
		uint64_t serial = 0;
		bool dither = false;
		uint8_t parity = 0; // of the mask's origin (dither keeps every other destination pixel)
		int32_t handle = 0;
		size_t bytes = 0;
		uint64_t frame = 0;
		uint64_t batch = 0; // the batch that last drew with it
	};
	std::vector<MaskTexture> maskTextures;
	size_t maskBytes = 0;
	uint64_t batchNo = 0;

	// the batch in progress
	uint8_t* mem = nullptr;
	size_t cap = 0;
	size_t len = 0;
	uint32_t count = 0;
	uint32_t stateTarget = 0;
	GfxBlend stateBlend = GfxBlend::Alpha;
	uint32_t statePalette = 0;
	bool stateClipOn = false;
	Region stateClip;
	int32_t stateMask = 0;
	Point stateMaskAt;
	bool stateMaskDither = false;
	bool clipOn = false; // the clip the screen's draws want (partial compositions)
	Region clipRect;
	size_t runAt = 0; // the open DRAW_SPRITES or FILL_RECTS (0: none)
	uint16_t runOp = 0;
	int32_t runTex = 0;
	uint32_t runN = 0;
	uint32_t quads = 0;
	bool composed = false;
	bool dead = false; // the host's service stopped (-9)
	bool dropped = false; // draws were dropped while the host allowed no calls (logged once)
	std::vector<int32_t> freshTargets; // opaque render targets made, not yet cleared to opaque black
	uint64_t pixelChanges = 0; // sprites unlocked or freed, buffers gone (since the last flush)

	// the scratch atlas images are drawn from
	int32_t atlas = 0;
	int atlasSide = 0;
	Point atlasPen;
	int atlasRow = 0;
	bool atlasFailed = false;
	std::vector<uint32_t> tileScratch;

	uint32_t errorsLogged = 0;
};

}

#endif
