// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef TISIMPORTER_H
#define TISIMPORTER_H

#include "ImageMgr.h"

#include "Plugins/TileSetMgr.h"

#include <utility>
#include <vector>

namespace GemRB {

struct TISPVRBlock {
	ieDword pvrzPage;
	Point source;
};

class TISImporter : public TileSetMgr {
private:
	DataStream* str = nullptr;
	ieDword headerShift = 0;
	ieDword TilesCount = 0;
	ieDword TilesSectionLen = 0;
	ieDword TileSize = 64;
	bool hasPVRData = false;

	Holder<Sprite2D> badTile; // blank tile to use to fill in bad data
	// the PVRZ pages of this tileset read so far (each is a zlib-compressed texture: a WED's
	// overlays and door tiles jump between pages, and every switch decompressed one again);
	// at most MaxPVRZPages, the least recently used one going first
	static constexpr size_t MaxPVRZPages = 8;
	std::vector<std::pair<ieDword, ResourceHolder<ImageMgr>>> pvrzPages;

	Holder<Sprite2D> GetTilePaletted(int index);
	Holder<Sprite2D> GetTilePVR(int index);
	void Blit(const TISPVRBlock& dataBlock, uint8_t* frameData);

public:
	TISImporter() noexcept = default;
	TISImporter(const TISImporter&) = delete;
	~TISImporter() override;
	TISImporter& operator=(const TISImporter&) = delete;
	bool Open(DataStream* stream) override;
	Tile* GetTile(const std::vector<ieWord>& indexes,
		      unsigned short* secondary = NULL) override;
	Holder<Sprite2D> GetTile(int index);
};

}

#endif
