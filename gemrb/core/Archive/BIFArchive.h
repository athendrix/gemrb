// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// KEY and BIF archives, read by position (fork/VALHALLA.md, "Large installs").
//
// A BIF is never read whole: its header and entry tables are read once when it is opened and
// each resource is a window (SourceStream) of the file. The compressed formats are read the same
// way through a decompressed view that only inflates what is asked for:
//
//   BIFFV1    plain; resources are read straight from the file
//   BIFCV1.0  a sequence of independently zlib-compressed blocks: the blocks covering a read
//   BIF V1.0  one zlib stream: from the nearest checkpoint (the 32 KiB inflate window saved at a
//             deflate block boundary, as zlib's examples/zran.c), checkpoints being made on the
//             way; at most 64 per archive
//
// Decompressed blocks and pages go into one LRU cache with a byte budget for the process
// (SetDecompressedCacheLimit), never into the cache directory: nothing is written anywhere, so
// the game can be a read-only mount (a Valhalla ROM).
//
// Archives are untrusted input: every count, offset and size is checked against the file before
// anything is allocated or read, blocks decompress to at most their declared size, and a bad
// archive or entry is refused with a message instead of being read past its end.

#ifndef BIFARCHIVE_H
#define BIFARCHIVE_H

#include "exports.h"
#include "ie_types.h"

#include "Streams/ByteSource.h"
#include "Streams/DataStream.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace GemRB {

class GEM_EXPORT BIFArchive {
public:
	enum class Format : uint8_t { BIFF,
				      BIFC,
				      Zlib };

	// limits for untrusted archives
	static constexpr uint32_t MaxFileEntries = 1 << 20;
	static constexpr uint32_t MaxTileEntries = 1 << 16;
	static constexpr uint32_t MaxBIFCBlock = 1 << 20; // decompressed bytes of one BIFC block
	static constexpr uint32_t MaxNameLength = 4096; // the file name in a BIF V1.0 header

	/** Opens a BIF in any of the three formats; nullptr (and why, in error) if it is not one. */
	static std::unique_ptr<BIFArchive> Open(std::shared_ptr<ByteSource> file, std::string* error = nullptr);

	/** A resource by its KEY locator (the low 14 bits, or bits 14-19 for tilesets); nullptr if none. */
	DataStream* GetStream(uint32_t locator, bool tileset) const;

	Format GetFormat() const noexcept { return format; }
	/** The archive as a plain BIFF: the file itself, or its decompressed view. */
	const std::shared_ptr<ByteSource>& Data() const noexcept { return data; }
	size_t FileCount() const noexcept { return files.size(); }
	size_t TileCount() const noexcept { return tiles.size(); }

private:
	struct Range {
		uint64_t offset;
		uint64_t size;
	};

	Format format = Format::BIFF;
	std::shared_ptr<ByteSource> data;
	std::unordered_map<uint32_t, Range> files; // by locator & 0x3FFF
	std::unordered_map<uint32_t, Range> tiles; // by (locator & 0xFC000) >> 14

	bool ReadTables(std::string* error);
};

/** The budget of the decompressed-block cache shared by all compressed archives (default 16 MiB). */
GEM_EXPORT void SetDecompressedCacheLimit(size_t bytes);

struct DecompressedCacheStats {
	size_t bytes = 0; // held now
	size_t limit = 0;
	uint64_t hits = 0;
	uint64_t misses = 0;
	uint64_t evictions = 0;
	uint64_t inflatedBytes = 0; // decompressed in total (including skipped output)
};
GEM_EXPORT DecompressedCacheStats GetDecompressedCacheStats();

/** chitin.key */
struct KEYBif {
	path_t name; // relative, '/'-separated, as in the key ("data/area000a.bif")
	uint32_t length = 0;
	uint16_t location = 0;
};

struct KEYResource {
	ResRef ref;
	uint16_t type = 0;
	uint32_t locator = 0;
};

struct KEYFile {
	std::vector<KEYBif> bifs;
	std::vector<KEYResource> resources;

	static constexpr uint32_t MaxBifs = 4096; // the locator has 12 bits for them
	static constexpr uint32_t MaxResources = 1 << 22;
	static constexpr uint16_t MaxBifName = 1024;

	/**
	 * Parses a KEY. False (and why, in error) if it is not one or a table lies outside it. A BIF
	 * name that is absolute or climbs out of the game folder ("..") is kept empty: never found.
	 */
	GEM_EXPORT bool Parse(DataStream& stream, std::string* error = nullptr);
};

}

#endif
