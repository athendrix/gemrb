// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Archive/BIFArchive.h"

#include "Logging/Logging.h"
#include "Streams/MemoryStream.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <list>
#include <map>
#include <mutex>
#include <zlib.h>

namespace GemRB {

namespace {

	uint32_t LE32(const uint8_t* p)
	{
		return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
	}

	uint16_t LE16(const uint8_t* p)
	{
		return uint16_t(p[0] | p[1] << 8);
	}

	void Fail(std::string* error, std::string what)
	{
		if (error) *error = std::move(what);
	}

	// --- the decompressed-unit cache ----------------------------------------------------------------

	using Unit = std::shared_ptr<const std::vector<uint8_t>>;

	// LRU by bytes; keys are (source id, unit index). Source ids count up from 1 in creation order,
	// so under a deterministic engine the cache is deterministic too (no addresses, no clocks).
	class DecompressedCache {
	public:
		static DecompressedCache& Get()
		{
			// never destroyed: archives held by other statics may outlive any static here
			static DecompressedCache* cache = new DecompressedCache();
			return *cache;
		}

		Unit Find(uint64_t source, uint64_t unit)
		{
			std::lock_guard<std::mutex> guard(lock);
			auto it = index.find({ source, unit });
			if (it == index.end()) {
				++stats.misses;
				return nullptr;
			}
			++stats.hits;
			order.splice(order.begin(), order, it->second);
			return it->second->data;
		}

		void Insert(uint64_t source, uint64_t unit, Unit data)
		{
			std::lock_guard<std::mutex> guard(lock);
			const size_t bytes = data->size();
			if (bytes > stats.limit) return;
			auto it = index.find({ source, unit });
			if (it != index.end()) return;
			order.push_front({ source, unit, std::move(data) });
			index[{ source, unit }] = order.begin();
			stats.bytes += bytes;
			Trim();
		}

		void Forget(uint64_t source)
		{
			std::lock_guard<std::mutex> guard(lock);
			for (auto it = order.begin(); it != order.end();) {
				if (it->source == source) {
					stats.bytes -= it->data->size();
					index.erase({ it->source, it->unit });
					it = order.erase(it);
				} else {
					++it;
				}
			}
		}

		void SetLimit(size_t bytes)
		{
			std::lock_guard<std::mutex> guard(lock);
			stats.limit = bytes;
			Trim();
		}

		void CountInflated(uint64_t bytes)
		{
			std::lock_guard<std::mutex> guard(lock);
			stats.inflatedBytes += bytes;
		}

		DecompressedCacheStats Stats()
		{
			std::lock_guard<std::mutex> guard(lock);
			return stats;
		}

	private:
		struct Entry {
			uint64_t source;
			uint64_t unit;
			Unit data;
		};
		using Key = std::pair<uint64_t, uint64_t>;

		void Trim()
		{
			while (stats.bytes > stats.limit && !order.empty()) {
				const Entry& last = order.back();
				stats.bytes -= last.data->size();
				index.erase({ last.source, last.unit });
				order.pop_back();
				++stats.evictions;
			}
		}

		std::mutex lock;
		std::list<Entry> order; // most recently used first
		std::map<Key, std::list<Entry>::iterator> index;
		DecompressedCacheStats stats { 0, size_t(16) << 20 };
	};

	uint64_t NextSourceId()
	{
		static std::atomic<uint64_t> next { 1 };
		return next++;
	}

	// --- compressed views ----------------------------------------------------------------------------

	class CompressedSource : public ByteSource {
	public:
		CompressedSource(std::shared_ptr<ByteSource> file, uint64_t size)
			: file(std::move(file)), size(size), id(NextSourceId())
		{
			path = this->file->path;
		}
		~CompressedSource() noexcept override { DecompressedCache::Get().Forget(id); }

		uint64_t Size() const noexcept override { return size; }

	protected:
		std::shared_ptr<ByteSource> file;
		uint64_t size;
		uint64_t id;
		std::mutex lock;
	};

	// BIFCV1.0: u32 uncompressed size, then blocks of (u32 decompressed size, u32 compressed size,
	// zlib data). The block index is built lazily, as far as reads reach.
	class BIFCSource : public CompressedSource {
	public:
		BIFCSource(std::shared_ptr<ByteSource> file, uint64_t size)
			: CompressedSource(std::move(file), size) {}

		bool ReadAt(uint64_t offset, void* dst, size_t n) override
		{
			if (!Contains(offset, n)) return false;
			if (n == 0) return true;
			std::lock_guard<std::mutex> guard(lock);
			auto out = static_cast<uint8_t*>(dst);
			const uint64_t end = offset + n;
			if (!IndexTo(end)) return false;
			// the first block holding offset
			auto it = std::upper_bound(blocks.begin(), blocks.end(), offset, [](uint64_t o, const Block& b) { return o < b.start; });
			size_t b = size_t(it - blocks.begin()) - 1;
			while (offset < end) {
				const Block& block = blocks[b];
				Unit unit = Load(b);
				if (!unit) return false;
				const uint64_t from = offset - block.start;
				const size_t take = size_t(std::min<uint64_t>(end - offset, block.length - from));
				memcpy(out, unit->data() + from, take);
				out += take;
				offset += take;
				++b;
			}
			return true;
		}

	private:
		struct Block {
			uint64_t start; // in the decompressed archive
			uint32_t length; // decompressed
			uint64_t at; // of the zlib data in the file
			uint32_t packed;
		};

		// Indexes blocks until those read cover [0, end).
		bool IndexTo(uint64_t end)
		{
			while (indexed < end) {
				uint8_t head[8];
				if (!file->ReadAt(next, head, 8)) {
					Log(ERROR, "BIFArchive", "{}: truncated block header at {}", path, next);
					return false;
				}
				Block block { indexed, LE32(head), next + 8, LE32(head + 4) };
				if (block.length == 0 || block.length > BIFArchive::MaxBIFCBlock || block.packed == 0 ||
				    !file->Contains(block.at, block.packed) || block.length > size - indexed) {
					Log(ERROR, "BIFArchive", "{}: bad block at {} ({} bytes from {})", path, next, block.length, block.packed);
					return false;
				}
				blocks.push_back(block);
				indexed += block.length;
				next = block.at + block.packed;
			}
			return true;
		}

		Unit Load(size_t b)
		{
			DecompressedCache& cache = DecompressedCache::Get();
			if (Unit unit = cache.Find(id, b)) return unit;
			const Block& block = blocks[b];
			std::vector<uint8_t> packed(block.packed);
			if (!file->ReadAt(block.at, packed.data(), packed.size())) return nullptr;
			auto unit = std::make_shared<std::vector<uint8_t>>(block.length);
			uLongf length = block.length;
			// uncompress() never writes more than length and fails if the data is longer
			if (uncompress(unit->data(), &length, packed.data(), uLong(packed.size())) != Z_OK || length != block.length) {
				Log(ERROR, "BIFArchive", "{}: block {} does not decompress to its {} bytes", path, b, block.length);
				return nullptr;
			}
			cache.CountInflated(length);
			cache.Insert(id, b, unit);
			return unit;
		}

		std::vector<Block> blocks;
		uint64_t indexed = 0; // decompressed bytes covered by blocks
		uint64_t next = 12; // file offset of the next block header
	};

	// BIF V1.0: one zlib stream of compressedSize bytes at dataStart. Decompressed in 64 KiB pages,
	// each inflated from the nearest checkpoint at or before it (zlib's examples/zran.c).
	class ZlibSource : public CompressedSource {
	public:
		static constexpr uint64_t PageSize = 64 * 1024;
		static constexpr size_t Window = 32 * 1024;
		static constexpr size_t MaxPoints = 64;

		ZlibSource(std::shared_ptr<ByteSource> file, uint64_t size, uint64_t dataStart, uint64_t packedSize)
			: CompressedSource(std::move(file), size), dataStart(dataStart), packedSize(packedSize)
		{
			// checkpoints every 1 MiB or every 64th of the archive, whichever is further apart
			span = std::max<uint64_t>(1 << 20, (size + MaxPoints - 1) / MaxPoints);
			points.push_back(Point { 0, 0, 0, {} });
		}

		bool ReadAt(uint64_t offset, void* dst, size_t n) override
		{
			if (!Contains(offset, n)) return false;
			if (n == 0) return true;
			std::lock_guard<std::mutex> guard(lock);
			auto out = static_cast<uint8_t*>(dst);
			const uint64_t end = offset + n;
			DecompressedCache& cache = DecompressedCache::Get();
			// whatever the cache has, from the front
			while (offset < end) {
				const uint64_t page = offset / PageSize;
				Unit unit = cache.Find(id, page);
				if (!unit) break;
				const uint64_t from = offset - page * PageSize;
				if (from >= unit->size()) return false;
				const size_t take = size_t(std::min<uint64_t>(end - offset, unit->size() - from));
				memcpy(out, unit->data() + from, take);
				out += take;
				offset += take;
			}
			if (offset == end) return true;
			return Inflate(offset, out, end);
		}

	private:
		struct Point {
			uint64_t out; // decompressed offset
			uint64_t in; // compressed offset (from dataStart) of the first byte not fully used
			int bits; // bits of the byte before `in` still to be used
			std::vector<uint8_t> window;
		};

		// Inflates [offset, end) into out from the best checkpoint, caching every whole page on the
		// way and adding checkpoints.
		bool Inflate(uint64_t offset, uint8_t* out, uint64_t end)
		{
			const uint64_t firstPage = offset / PageSize;
			const Point* start = &points.front();
			for (const Point& p : points) {
				if (p.out <= firstPage * PageSize) start = &p;
			}

			z_stream strm {};
			int ret;
			uint64_t in = start->in;
			if (start->out == 0) {
				ret = inflateInit(&strm); // with the zlib header
			} else {
				ret = inflateInit2(&strm, -15); // raw deflate from a block boundary
			}
			if (ret != Z_OK) return false;
			struct Guard {
				z_stream* s;
				~Guard() { inflateEnd(s); }
			} guard { &strm };
			if (start->out != 0) {
				if (start->bits) {
					uint8_t byte;
					if (!file->ReadAt(dataStart + in - 1, &byte, 1)) return false;
					inflatePrime(&strm, start->bits, byte >> (8 - start->bits));
				}
				inflateSetDictionary(&strm, start->window.data(), uInt(start->window.size()));
			}

			uint64_t pos = start->out; // decompressed offset of the next output byte
			uint8_t inbuf[16384];
			uint8_t outbuf[Window];
			std::vector<uint8_t> page; // the page being assembled (pos is inside it)
			uint64_t pageIndex = pos / PageSize;
			bool assembling = pos == pageIndex * PageSize;
			DecompressedCache& cache = DecompressedCache::Get();
			uint64_t inflated = 0;

			// on to the end of the last page touched, so that it is cached whole too (a page cut
			// short would be inflated again by the next read of the same resource)
			const uint64_t fillEnd = std::min(size, (end + PageSize - 1) / PageSize * PageSize);
			while (pos < fillEnd) {
				if (strm.avail_in == 0) {
					if (in >= packedSize) {
						if (pos >= end) break; // what was asked for is there; the rest is not cached
						Log(ERROR, "BIFArchive", "{}: the compressed data ends before {} bytes", path, size);
						return false;
					}
					const size_t take = size_t(std::min<uint64_t>(sizeof(inbuf), packedSize - in));
					if (!file->ReadAt(dataStart + in, inbuf, take)) return false;
					strm.next_in = inbuf;
					strm.avail_in = uInt(take);
					in += take;
				}
				// never more than the declared size (a stream inflating to more is cut there)
				const uInt room = uInt(std::min<uint64_t>(sizeof(outbuf), size - pos));
				strm.next_out = outbuf;
				strm.avail_out = room;
				ret = inflate(&strm, Z_BLOCK);
				const size_t produced = room - strm.avail_out;
				if (ret == Z_NEED_DICT || ret == Z_DATA_ERROR || ret == Z_MEM_ERROR || (ret == Z_BUF_ERROR && strm.avail_in && strm.avail_out)) {
					if (pos >= end) break;
					Log(ERROR, "BIFArchive", "{}: corrupt compressed data near {}", path, pos);
					return false;
				}
				if (produced > size - pos) {
					Log(ERROR, "BIFArchive", "{}: decompresses to more than its {} bytes", path, size);
					return false;
				}
				inflated += produced;
				// hand the output to the read and to the page cache
				size_t used = 0;
				while (used < produced) {
					const uint64_t at = pos + used;
					const uint64_t pageEnd = std::min(size, (at / PageSize + 1) * PageSize);
					const size_t take = size_t(std::min<uint64_t>(produced - used, pageEnd - at));
					if (at + take > offset && at < end) {
						const uint64_t from = std::max(at, offset);
						const uint64_t to = std::min(at + take, end);
						memcpy(out + (from - offset), outbuf + used + (from - at), size_t(to - from));
					}
					if (assembling) {
						page.insert(page.end(), outbuf + used, outbuf + used + take);
						if (at + take == pageEnd) {
							if (pageIndex >= firstPage) {
								cache.Insert(id, pageIndex, std::make_shared<std::vector<uint8_t>>(std::move(page)));
							}
							page.clear();
						}
					}
					used += take;
					if ((pos + used) % PageSize == 0) {
						pageIndex = (pos + used) / PageSize;
						assembling = true;
					}
				}
				pos += produced;

				if (ret == Z_STREAM_END) {
					if (pos < end) {
						Log(ERROR, "BIFArchive", "{}: the compressed data ends before {} bytes", path, size);
						return false;
					}
					break;
				}
				// at a block boundary (not the last block): a checkpoint, if far enough from the last
				const uint64_t consumed = in - strm.avail_in;
				if ((strm.data_type & 128) && !(strm.data_type & 64) && points.size() < MaxPoints && pos >= points.back().out + span) {
					Point p { pos, consumed, strm.data_type & 7, std::vector<uint8_t>(Window) };
					uInt have = Window;
					if (inflateGetDictionary(&strm, p.window.data(), &have) == Z_OK) {
						p.window.resize(have);
						points.push_back(std::move(p));
					}
				}
			}
			cache.CountInflated(inflated);
			return true;
		}

		uint64_t dataStart;
		uint64_t packedSize;
		uint64_t span;
		std::vector<Point> points; // ordered by out
	};

}

void SetDecompressedCacheLimit(size_t bytes)
{
	DecompressedCache::Get().SetLimit(bytes);
}

DecompressedCacheStats GetDecompressedCacheStats()
{
	return DecompressedCache::Get().Stats();
}

// --- BIF -----------------------------------------------------------------------------------------

std::unique_ptr<BIFArchive> BIFArchive::Open(std::shared_ptr<ByteSource> file, std::string* error)
{
	if (!file) {
		Fail(error, "no file");
		return nullptr;
	}
	uint8_t head[12];
	if (!file->ReadAt(0, head, sizeof(head))) {
		Fail(error, "too short for a BIF");
		return nullptr;
	}
	auto archive = std::unique_ptr<BIFArchive>(new BIFArchive());
	if (memcmp(head, "BIFFV1  ", 8) == 0) {
		archive->format = Format::BIFF;
		archive->data = std::move(file);
	} else if (memcmp(head, "BIFCV1.0", 8) == 0) {
		archive->format = Format::BIFC;
		archive->data = std::make_shared<BIFCSource>(std::move(file), LE32(head + 8));
	} else if (memcmp(head, "BIF V1.0", 8) == 0) {
		archive->format = Format::Zlib;
		const uint32_t nameLength = LE32(head + 8);
		uint8_t sizes[8];
		if (nameLength > MaxNameLength || !file->ReadAt(12 + uint64_t(nameLength), sizes, sizeof(sizes))) {
			Fail(error, "bad BIF V1.0 header");
			return nullptr;
		}
		const uint64_t dataStart = 12 + uint64_t(nameLength) + 8;
		const uint32_t size = LE32(sizes);
		const uint32_t packed = LE32(sizes + 4);
		if (!file->Contains(dataStart, packed)) {
			Fail(error, "the compressed data of a BIF V1.0 lies outside the file");
			return nullptr;
		}
		archive->data = std::make_shared<ZlibSource>(std::move(file), size, dataStart, packed);
	} else {
		Fail(error, "not a BIF (unknown signature)");
		return nullptr;
	}
	if (!archive->ReadTables(error)) return nullptr;
	return archive;
}

bool BIFArchive::ReadTables(std::string* error)
{
	uint8_t head[20];
	if (!data->ReadAt(0, head, sizeof(head)) || memcmp(head, "BIFFV1  ", 8) != 0) {
		Fail(error, "no BIFF header (in the decompressed data)");
		return false;
	}
	const uint32_t fileCount = LE32(head + 8);
	const uint32_t tileCount = LE32(head + 12);
	const uint64_t tableAt = LE32(head + 16);
	const uint64_t tableSize = uint64_t(fileCount) * 16 + uint64_t(tileCount) * 20;
	if (fileCount > MaxFileEntries || tileCount > MaxTileEntries || !data->Contains(tableAt, tableSize)) {
		Fail(error, "the entry tables lie outside the BIF or are too large");
		return false;
	}
	if (fileCount == 0 && tileCount == 0) {
		Fail(error, "an empty BIF");
		return false;
	}
	std::vector<uint8_t> table(static_cast<size_t>(tableSize));
	if (!data->ReadAt(tableAt, table.data(), table.size())) {
		Fail(error, "cannot read the entry tables");
		return false;
	}
	files.reserve(fileCount);
	tiles.reserve(tileCount);
	size_t bad = 0;
	const uint8_t* p = table.data();
	for (uint32_t i = 0; i < fileCount; ++i, p += 16) {
		const uint32_t locator = LE32(p) & 0x3FFF;
		const Range range { LE32(p + 4), LE32(p + 8) };
		if (!data->Contains(range.offset, range.size)) {
			++bad;
			continue;
		}
		files.emplace(locator, range); // the first of duplicates wins, as before
	}
	for (uint32_t i = 0; i < tileCount; ++i, p += 20) {
		const uint32_t locator = (LE32(p) & 0xFC000) >> 14;
		// tile count × tile size in 64 bits: two u32 never overflow it
		const Range range { LE32(p + 4), uint64_t(LE32(p + 8)) * LE32(p + 12) };
		if (!data->Contains(range.offset, range.size)) {
			++bad;
			continue;
		}
		tiles.emplace(locator, range);
	}
	if (bad) {
		Log(WARNING, "BIFArchive", "{}: {} entries lie outside the archive and are skipped", data->path, bad);
	}
	return true;
}

DataStream* BIFArchive::GetStream(uint32_t locator, bool tileset) const
{
	const auto& table = tileset ? tiles : files;
	const auto it = table.find(tileset ? (locator & 0xFC000) >> 14 : locator & 0x3FFF);
	if (it == table.end()) return nullptr;
	return SliceSource(data, it->second.offset, it->second.size);
}

// --- KEY -----------------------------------------------------------------------------------------

static bool SafeRelativePath(const path_t& name)
{
	if (name.empty() || name[0] == '/' || (name.size() > 1 && name[1] == ':')) return false;
	size_t start = 0;
	while (start <= name.size()) {
		size_t end = name.find('/', start);
		if (end == path_t::npos) end = name.size();
		if (name.compare(start, end - start, "..") == 0) return false;
		start = end + 1;
	}
	return true;
}

bool KEYFile::Parse(DataStream& stream, std::string* error)
{
	bifs.clear();
	resources.clear();
	const strpos_t size = stream.Size();
	if (size < 24 || size > (strpos_t(256) << 20)) {
		Fail(error, "not a KEY (size)");
		return false;
	}
	std::vector<uint8_t> bytes(size);
	if (stream.Seek(0, GEM_STREAM_START) != 0 || stream.Read(bytes.data(), size) != strret_t(size)) {
		Fail(error, "cannot read the KEY");
		return false;
	}
	if (memcmp(bytes.data(), "KEY V1  ", 8) != 0) {
		Fail(error, "not a KEY (signature)");
		return false;
	}
	const auto inside = [size](uint64_t offset, uint64_t length) { return offset <= size && length <= size - offset; };
	const uint32_t bifCount = LE32(&bytes[8]);
	const uint32_t resCount = LE32(&bytes[12]);
	const uint32_t bifAt = LE32(&bytes[16]);
	const uint32_t resAt = LE32(&bytes[20]);
	if (bifCount > MaxBifs || resCount > MaxResources || !inside(bifAt, uint64_t(bifCount) * 12) || !inside(resAt, uint64_t(resCount) * 14)) {
		Fail(error, "the KEY's tables lie outside it or are too large");
		return false;
	}

	bifs.resize(bifCount);
	for (uint32_t i = 0; i < bifCount; ++i) {
		const uint8_t* p = &bytes[bifAt + 12 * i];
		KEYBif& bif = bifs[i];
		bif.length = LE32(p);
		const uint32_t nameAt = LE32(p + 4);
		const uint16_t nameLength = LE16(p + 8);
		bif.location = LE16(p + 10);
		if (nameLength > MaxBifName || !inside(nameAt, nameLength)) {
			Log(ERROR, "KEYFile", "BIF {}: its name lies outside the KEY", i);
			continue;
		}
		path_t name(reinterpret_cast<const char*>(&bytes[nameAt]), nameLength);
		name.resize(strnlen(name.c_str(), name.size())); // up to the NUL
		// a drive ("C:\x.bif"), before ':' becomes a separator below
		const bool drive = name.size() > 1 && name[1] == ':' && isalpha(static_cast<unsigned char>(name[0])) &&
			(name.size() == 2 || name[2] == '\\' || name[2] == '/');
		// IWD ToTL: \data\zcHMar.bif
		if (!name.empty() && name[0] == '\\') name.erase(0, 1);
		// some Mac versions use ':'
		std::replace(name.begin(), name.end(), '\\', '/');
		std::replace(name.begin(), name.end(), ':', '/');
		if (drive || !SafeRelativePath(name)) {
			Log(ERROR, "KEYFile", "BIF {}: refusing the name {}", i, name);
			continue;
		}
		bif.name = std::move(name);
	}

	void* tableBytes = malloc(size_t(resCount) * 14 + 1);
	if (!tableBytes) {
		Fail(error, "out of memory");
		return false;
	}
	memcpy(tableBytes, &bytes[resAt], size_t(resCount) * 14);
	MemoryStream table("chitin.key", tableBytes, strpos_t(resCount) * 14);
	resources.reserve(resCount);
	for (uint32_t i = 0; i < resCount; ++i) {
		KEYResource res;
		table.ReadResRef(res.ref);
		table.ReadWord(res.type);
		table.ReadDword(res.locator);
		if (!res.ref.IsEmpty()) resources.push_back(res); // the last is often empty
	}
	return true;
}

}
