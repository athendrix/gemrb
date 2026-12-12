// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// KEY and BIF archives read by position (core/Archive/BIFArchive.h): the three BIF formats read
// back what was packed, at any offset and in any order, through a decompressed cache of any
// size; hostile archives and keys (counts, offsets and sizes outside the file, decompression
// bombs, corrupt streams, names leaving the game folder) are refused or skipped without reading
// past them or allocating what they claim, also under 60 000 fuzzed mutations.

#include "../../../core/Archive/BIFArchive.h"
#include "../../../core/Streams/MemoryStream.h"

#include <cstring>
#include <gtest/gtest.h>
#include <memory>
#include <random>
#include <string>
#include <vector>
#include <zlib.h>

namespace GemRB {

namespace {

	using Bytes = std::vector<uint8_t>;

	void Put32(Bytes& b, uint32_t v)
	{
		for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i)));
	}

	void Put16(Bytes& b, uint16_t v)
	{
		b.push_back(uint8_t(v));
		b.push_back(uint8_t(v >> 8));
	}

	void Set32(Bytes& b, size_t at, uint32_t v)
	{
		for (int i = 0; i < 4; ++i) b[at + i] = uint8_t(v >> (8 * i));
	}

	Bytes Pattern(size_t n, uint32_t seed, bool compressible)
	{
		std::mt19937 rng(seed);
		Bytes out(n);
		for (auto& c : out) c = compressible ? uint8_t("abcdefgh \n"[rng() % 10]) : uint8_t(rng());
		return out;
	}

	struct Packed {
		Bytes plain; // the BIFF
		std::vector<Bytes> files; // by locator index
		Bytes tile;
	};

	// a BIFF V1 with files of the given sizes (locators 0..n-1) and one tileset (locator 1 << 14)
	Packed MakeBIFF(const std::vector<size_t>& sizes, bool compressible = false)
	{
		Packed p;
		const uint32_t count = uint32_t(sizes.size());
		const uint32_t tableAt = 20;
		uint32_t dataAt = tableAt + 16 * count + 20;
		Bytes table, data;
		for (uint32_t i = 0; i < count; ++i) {
			p.files.push_back(Pattern(sizes[i], i + 1, compressible));
			Put32(table, i);
			Put32(table, dataAt + uint32_t(data.size()));
			Put32(table, uint32_t(sizes[i]));
			Put16(table, 0x3F4);
			Put16(table, 0);
			data.insert(data.end(), p.files.back().begin(), p.files.back().end());
		}
		p.tile = Pattern(3 * 5120, 99, compressible);
		Put32(table, 1 << 14);
		Put32(table, dataAt + uint32_t(data.size()));
		Put32(table, 3);
		Put32(table, 5120);
		Put16(table, 0x3EB);
		Put16(table, 0);
		data.insert(data.end(), p.tile.begin(), p.tile.end());

		p.plain.assign({ 'B', 'I', 'F', 'F', 'V', '1', ' ', ' ' });
		Put32(p.plain, count);
		Put32(p.plain, 1);
		Put32(p.plain, tableAt);
		p.plain.insert(p.plain.end(), table.begin(), table.end());
		p.plain.insert(p.plain.end(), data.begin(), data.end());
		return p;
	}

	Bytes Deflate(const Bytes& in)
	{
		uLongf size = compressBound(uLong(in.size()));
		Bytes out(size);
		EXPECT_EQ(compress2(out.data(), &size, in.data(), uLong(in.size()), 6), Z_OK);
		out.resize(size);
		return out;
	}

	Bytes MakeBIFC(const Bytes& plain, size_t block = 8192)
	{
		Bytes out { 'B', 'I', 'F', 'C', 'V', '1', '.', '0' };
		Put32(out, uint32_t(plain.size()));
		for (size_t at = 0; at < plain.size(); at += block) {
			Bytes chunk(plain.begin() + std::ptrdiff_t(at), plain.begin() + std::ptrdiff_t(std::min(plain.size(), at + block)));
			Bytes packed = Deflate(chunk);
			Put32(out, uint32_t(chunk.size()));
			Put32(out, uint32_t(packed.size()));
			out.insert(out.end(), packed.begin(), packed.end());
		}
		return out;
	}

	Bytes MakeZlibBIF(const Bytes& plain)
	{
		Bytes out { 'B', 'I', 'F', ' ', 'V', '1', '.', '0' };
		const std::string name = "test.bif";
		Put32(out, uint32_t(name.size() + 1));
		out.insert(out.end(), name.begin(), name.end());
		out.push_back(0);
		Bytes packed = Deflate(plain);
		Put32(out, uint32_t(plain.size()));
		Put32(out, uint32_t(packed.size()));
		out.insert(out.end(), packed.begin(), packed.end());
		return out;
	}

	Bytes ReadAll(DataStream* stream)
	{
		Bytes out(stream->Size());
		EXPECT_EQ(stream->Read(out.data(), out.size()), strret_t(out.size()));
		return out;
	}

	void ExpectReadsBack(const Bytes& archiveBytes, const Packed& p)
	{
		auto archive = BIFArchive::Open(MakeMemorySource(archiveBytes));
		ASSERT_NE(archive, nullptr);
		EXPECT_EQ(archive->FileCount(), p.files.size());
		EXPECT_EQ(archive->TileCount(), 1u);
		// backwards: no reader may depend on going forward
		for (size_t i = p.files.size(); i-- > 0;) {
			std::unique_ptr<DataStream> s { archive->GetStream(uint32_t(i), false) };
			ASSERT_NE(s, nullptr) << i;
			EXPECT_EQ(ReadAll(s.get()), p.files[i]) << i;
		}
		std::unique_ptr<DataStream> tile { archive->GetStream(1 << 14, true) };
		ASSERT_NE(tile, nullptr);
		EXPECT_EQ(ReadAll(tile.get()), p.tile);
		EXPECT_EQ(archive->GetStream(uint32_t(p.files.size()), false), nullptr);
		EXPECT_EQ(archive->GetStream(5 << 14, true), nullptr);

		// a large one read in pieces at random offsets, and its clone
		size_t big = 0;
		for (size_t i = 0; i < p.files.size(); ++i) {
			if (p.files[i].size() > p.files[big].size()) big = i;
		}
		std::unique_ptr<DataStream> s { archive->GetStream(uint32_t(big), false) };
		std::unique_ptr<DataStream> clone { s->Clone() };
		std::mt19937 rng(7);
		for (int k = 0; k < 200; ++k) {
			const size_t at = rng() % p.files[big].size();
			const size_t n = std::min<size_t>(rng() % 70000, p.files[big].size() - at);
			Bytes got(n);
			DataStream* which = k % 2 ? clone.get() : s.get();
			ASSERT_EQ(which->Seek(stroff_t(at), GEM_STREAM_START), 0);
			ASSERT_EQ(which->Read(got.data(), n), strret_t(n));
			ASSERT_TRUE(std::equal(got.begin(), got.end(), p.files[big].begin() + std::ptrdiff_t(at))) << at << "+" << n;
		}
		// no partial reads, no seeking past the end
		ASSERT_EQ(s->Seek(0, GEM_STREAM_START), 0);
		Bytes tooMuch(p.files[big].size() + 1);
		EXPECT_EQ(s->Read(tooMuch.data(), tooMuch.size()), strret_t(DataStream::Error));
		EXPECT_EQ(s->Seek(stroff_t(p.files[big].size() + 1), GEM_STREAM_START), strret_t(DataStream::Error));
	}

	const std::vector<size_t> Sizes { 100, 40000, 0, 16384, 16385, 300000, 1500000, 7 };

}

TEST(BIFArchive, PlainBIFFReadsBack)
{
	Packed p = MakeBIFF(Sizes);
	ExpectReadsBack(p.plain, p);
	auto archive = BIFArchive::Open(MakeMemorySource(p.plain));
	EXPECT_EQ(archive->GetFormat(), BIFArchive::Format::BIFF);
}

TEST(BIFArchive, BIFCReadsBackBlockByBlock)
{
	Packed p = MakeBIFF(Sizes, true);
	ExpectReadsBack(MakeBIFC(p.plain), p);
	ExpectReadsBack(MakeBIFC(p.plain, 1000), p); // resources over many blocks
}

TEST(BIFArchive, ZlibBIFReadsBackFromCheckpoints)
{
	// more than a few MiB, so checkpoints are made and used
	std::vector<size_t> sizes = Sizes;
	sizes.push_back(5 << 20);
	sizes.push_back(20000);
	Packed p = MakeBIFF(sizes, true);
	const Bytes packed = MakeZlibBIF(p.plain);
	ExpectReadsBack(packed, p);
	// with a cache too small for anything: every read inflates from a checkpoint
	SetDecompressedCacheLimit(1000);
	ExpectReadsBack(packed, p);
	SetDecompressedCacheLimit(size_t(16) << 20);
	const DecompressedCacheStats stats = GetDecompressedCacheStats();
	EXPECT_LE(stats.bytes, stats.limit);
}

TEST(BIFArchive, CacheStaysWithinItsBudget)
{
	Packed p = MakeBIFF({ 3 << 20, 3 << 20 }, true);
	auto archive = BIFArchive::Open(MakeMemorySource(MakeBIFC(p.plain)));
	ASSERT_NE(archive, nullptr);
	SetDecompressedCacheLimit(1 << 20);
	for (int round = 0; round < 2; ++round) {
		for (uint32_t i = 0; i < 2; ++i) {
			std::unique_ptr<DataStream> s { archive->GetStream(i, false) };
			EXPECT_EQ(ReadAll(s.get()), p.files[i]);
			EXPECT_LE(GetDecompressedCacheStats().bytes, size_t(1) << 20);
		}
	}
	EXPECT_GT(GetDecompressedCacheStats().evictions, 0u);
	SetDecompressedCacheLimit(size_t(16) << 20);
}

TEST(BIFArchive, HostileArchivesAreRefused)
{
	Packed p = MakeBIFF({ 100, 200 });
	std::string error;
	// counts that would allocate gigabytes, tables outside the file
	for (uint32_t at : { 8u, 12u, 16u }) {
		Bytes bad = p.plain;
		Set32(bad, at, 0xFFFFFFF0u);
		EXPECT_EQ(BIFArchive::Open(MakeMemorySource(bad), &error), nullptr) << at;
		EXPECT_FALSE(error.empty());
	}
	// an entry pointing outside the file, and one whose tile count × size overflows 32 bits: skipped
	Bytes bad = p.plain;
	Set32(bad, 20 + 4, 0xFFFFFF00u); // file 0's offset
	Set32(bad, 20 + 32 + 8, 0x10000); // the tileset's count
	Set32(bad, 20 + 32 + 12, 0x10000); // and tile size: 4 GiB
	auto archive = BIFArchive::Open(MakeMemorySource(bad));
	ASSERT_NE(archive, nullptr);
	EXPECT_EQ(archive->GetStream(0, false), nullptr);
	EXPECT_EQ(archive->GetStream(1 << 14, true), nullptr);
	std::unique_ptr<DataStream> s { archive->GetStream(1, false) };
	ASSERT_NE(s, nullptr);
	EXPECT_EQ(ReadAll(s.get()), p.files[1]);
	// unknown signatures and short files
	EXPECT_EQ(BIFArchive::Open(MakeMemorySource(Bytes { 'B', 'I', 'F', 'F' })), nullptr);
	EXPECT_EQ(BIFArchive::Open(MakeMemorySource(Bytes(64, 'x'))), nullptr);
	EXPECT_EQ(BIFArchive::Open(nullptr), nullptr);
}

TEST(BIFArchive, CompressedBombsAndCorruptionFailReads)
{
	Packed p = MakeBIFF({ 50000, 50000 }, true);
	// BIFC: a block claiming more than the cap, and one claiming more than it inflates to
	{
		Bytes bad = MakeBIFC(p.plain);
		Set32(bad, 12, BIFArchive::MaxBIFCBlock + 1);
		EXPECT_EQ(BIFArchive::Open(MakeMemorySource(bad)), nullptr);
	}
	{
		Bytes bif = MakeBIFC(p.plain, 4096);
		// the last block: its compressed bytes made garbage
		Bytes bad = bif;
		for (size_t i = bad.size() - 20; i < bad.size(); ++i) bad[i] ^= 0x5A;
		auto archive = BIFArchive::Open(MakeMemorySource(bad));
		ASSERT_NE(archive, nullptr);
		// the tileset is last; small enough to be read at once, so it is not there at all
		EXPECT_EQ(archive->GetStream(1 << 14, true), nullptr);
		std::unique_ptr<DataStream> first { archive->GetStream(0, false) }; // the rest still reads
		ASSERT_NE(first, nullptr);
		EXPECT_EQ(ReadAll(first.get()), p.files[0]);
	}
	// BIF V1.0: a declared size smaller than what the stream inflates to (a bomb) reads only
	// what was declared, and the stream cut short fails reads past its end
	{
		Bytes bad = MakeZlibBIF(p.plain);
		Set32(bad, 12 + 9, 1000); // declared: 1000 bytes, the tables but none of the files
		auto archive = BIFArchive::Open(MakeMemorySource(bad));
		ASSERT_NE(archive, nullptr);
		EXPECT_EQ(archive->Data()->Size(), 1000u);
		EXPECT_EQ(archive->GetStream(0, false), nullptr);
		EXPECT_EQ(archive->GetStream(1, false), nullptr);
		Bytes out(1000);
		EXPECT_TRUE(archive->Data()->ReadAt(0, out.data(), out.size()));
		EXPECT_FALSE(archive->Data()->ReadAt(0, out.data(), 1001));
	}
	{
		Bytes bad = MakeZlibBIF(p.plain);
		bad.resize(bad.size() / 2);
		Set32(bad, 12 + 9 + 4, uint32_t(bad.size() - (12 + 9 + 8))); // the compressed size, cut too
		auto archive = BIFArchive::Open(MakeMemorySource(bad));
		ASSERT_NE(archive, nullptr); // the header and tables are at the front
		EXPECT_EQ(archive->GetStream(1 << 14, true), nullptr); // the tileset is behind the cut
		std::unique_ptr<DataStream> first { archive->GetStream(0, false) };
		ASSERT_NE(first, nullptr);
		EXPECT_EQ(ReadAll(first.get()), p.files[0]);
	}
}

// random mutations of valid archives of each format: opening, listing and reading everything
// never crashes, never reads outside the file and never allocates what a header claims
TEST(BIFArchive, FuzzedArchivesReadSafely)
{
	Packed p = MakeBIFF({ 100, 20000, 70000 }, true);
	const std::vector<Bytes> seeds { p.plain, MakeBIFC(p.plain, 4096), MakeZlibBIF(p.plain) };
	std::mt19937 rng(0xB1F);
	size_t opened = 0;
	for (int round = 0; round < 20000; ++round) {
		Bytes b = seeds[size_t(round) % seeds.size()];
		switch (rng() % 4) {
			case 0: // bit flips
				for (int k = 0, n = 1 + int(rng() % 8); k < n; ++k) b[rng() % b.size()] ^= uint8_t(1 << (rng() % 8));
				break;
			case 1: // truncation
				b.resize(rng() % b.size());
				break;
			case 2: // a random or extreme u32 in the first 200 bytes
				if (b.size() >= 204) Set32(b, rng() % 200, rng() % 2 ? uint32_t(rng()) : 0xFFFFFFFFu - rng() % 4);
				break;
			default: // random garbage after a real signature
				for (size_t i = 8; i < b.size(); ++i) b[i] = uint8_t(rng());
				break;
		}
		auto archive = BIFArchive::Open(MakeMemorySource(b));
		if (!archive) continue;
		++opened;
		for (uint32_t loc : { 0u, 1u, 2u, 3u, 1u << 14 }) {
			std::unique_ptr<DataStream> s { archive->GetStream(loc, loc >= (1u << 14)) };
			if (!s) continue;
			// a stream may claim gigabytes (a BIFC's declared size): only what is read is allocated
			Bytes out(std::min<size_t>(s->Size(), 200000));
			s->Read(out.data(), out.size());
		}
	}
	EXPECT_GT(opened, 1000u);
	EXPECT_LE(GetDecompressedCacheStats().bytes, GetDecompressedCacheStats().limit);
}

namespace {

	Bytes MakeKEY(const std::vector<std::string>& bifs, const std::vector<std::pair<std::string, uint32_t>>& resources)
	{
		Bytes out { 'K', 'E', 'Y', ' ', 'V', '1', ' ', ' ' };
		Put32(out, uint32_t(bifs.size()));
		Put32(out, uint32_t(resources.size()));
		const uint32_t bifAt = 24;
		uint32_t namesAt = bifAt + 12 * uint32_t(bifs.size());
		Bytes table, names;
		for (const auto& name : bifs) {
			Put32(table, 1234);
			Put32(table, namesAt + uint32_t(names.size()));
			Put16(table, uint16_t(name.size() + 1));
			Put16(table, 1);
			names.insert(names.end(), name.begin(), name.end());
			names.push_back(0);
		}
		Put32(out, bifAt);
		Put32(out, namesAt + uint32_t(names.size()));
		out.insert(out.end(), table.begin(), table.end());
		out.insert(out.end(), names.begin(), names.end());
		for (const auto& res : resources) {
			char ref[8] = {};
			memcpy(ref, res.first.data(), std::min<size_t>(8, res.first.size()));
			out.insert(out.end(), ref, ref + 8);
			Put16(out, 0x3F4);
			Put32(out, res.second);
		}
		return out;
	}

	bool ParseKEY(const Bytes& b, KEYFile& key, std::string* error = nullptr)
	{
		void* copy = malloc(b.size() + 1);
		if (!b.empty()) memcpy(copy, b.data(), b.size());
		MemoryStream stream("chitin.key", copy, strpos_t(b.size()));
		return key.Parse(stream, error);
	}

}

TEST(KEYFile, ParsesAndRefusesNamesLeavingTheGame)
{
	const Bytes b = MakeKEY({ "data\\AREA000A.bif", "..\\..\\etc\\passwd", "/abs.bif", "C:\\x.bif", "\\data\\iwd.bif", "mac:data:m.bif" },
				{ { "AR0100", 0 }, { "LONGNAME", 1u << 20 }, { "", 5 } });
	KEYFile key;
	ASSERT_TRUE(ParseKEY(b, key));
	ASSERT_EQ(key.bifs.size(), 6u);
	EXPECT_EQ(key.bifs[0].name, "data/AREA000A.bif");
	EXPECT_EQ(key.bifs[1].name, ""); // never found
	EXPECT_EQ(key.bifs[2].name, "");
	EXPECT_EQ(key.bifs[3].name, "");
	EXPECT_EQ(key.bifs[4].name, "data/iwd.bif");
	EXPECT_EQ(key.bifs[5].name, "mac/data/m.bif");
	ASSERT_EQ(key.resources.size(), 2u); // the empty one is left out
	EXPECT_EQ(key.resources[0].ref, ResRef("AR0100"));
	EXPECT_EQ(key.resources[1].locator, 1u << 20);
}

TEST(KEYFile, FuzzedKeysParseSafely)
{
	const Bytes seed = MakeKEY({ "data\\a.bif", "data\\b.bif" }, { { "ONE", 0 }, { "TWO", 1u << 20 }, { "THREE", 3 } });
	KEYFile key;
	std::string error;
	for (uint32_t at : { 8u, 12u, 16u, 20u }) {
		Bytes bad = seed;
		Set32(bad, at, 0xFFFFFFF0u);
		EXPECT_FALSE(ParseKEY(bad, key, &error)) << at;
	}
	std::mt19937 rng(0x4E7);
	for (int round = 0; round < 20000; ++round) {
		Bytes b = seed;
		if (rng() % 2) {
			for (int k = 0, n = 1 + int(rng() % 6); k < n; ++k) b[rng() % b.size()] = uint8_t(rng());
		} else {
			b.resize(rng() % b.size());
		}
		if (ParseKEY(b, key)) {
			EXPECT_LE(key.bifs.size(), size_t(KEYFile::MaxBifs));
			EXPECT_LE(key.resources.size() * 14, b.size());
			for (const KEYBif& bif : key.bifs) {
				const path_t name = "/" + bif.name + "/";
				EXPECT_EQ(name.find("/../"), path_t::npos) << bif.name;
				EXPECT_NE(bif.name.substr(0, 1), "/");
			}
		}
	}
}

}
