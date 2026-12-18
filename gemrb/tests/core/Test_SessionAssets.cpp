// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// A player's own portrait and voice set sent through the session (SessionAssets, fork/VALHALLA.md
// "Portraits and voice sets"): the checks of the peer's bytes, the content names, the uploads'
// parts, and fuzzing of all of them. On the real BG2:EE data (GEMRB_TEST_BG2EE) every sound of the
// game's voice sets passes the check a player's own must pass.

#include "SessionAssetsSamples.h"

#include "../../core/Command.h"
#include "../../core/CommandVerbs.h"
#include "../../core/SessionAssets.h"
#include "../../core/Streams/FileStream.h"
#include "../../core/System/VFS.h"

#include <cstdlib>
#include <gtest/gtest.h>
#include <random>
#include <zlib.h>

namespace GemRB {

using namespace SessionAssets;

namespace {

	bool Portrait(const std::vector<uint8_t>& bytes, bool large)
	{
		return CheckPortrait(bytes.data(), bytes.size(), large, nullptr);
	}

	bool Clip(const std::vector<uint8_t>& bytes)
	{
		return CheckClip(bytes.data(), bytes.size(), nullptr);
	}

	// sends a file's parts; the name it completed
	std::string Upload(Staging& staging, Kind kind, const std::vector<uint8_t>& bytes, char suffix = 0, size_t count = 0)
	{
		std::string done;
		for (const Chunk& chunk : Chunks(kind, bytes, suffix, count)) {
			std::string why;
			EXPECT_TRUE(TakeChunk(staging, chunk.kind, chunk.offset, chunk.total, chunk.clip, chunk.bytes, &done, &why)) << why;
		}
		return done;
	}

	std::vector<uint8_t> Mutate(std::vector<uint8_t> bytes, std::mt19937& rng)
	{
		const int edits = 1 + int(rng() % 4);
		for (int e = 0; e < edits && !bytes.empty(); ++e) {
			const size_t at = rng() % bytes.size();
			switch (rng() % 5) {
				case 0:
				case 1:
					bytes[at] = uint8_t(rng());
					break;
				case 2: // a header field
					bytes[rng() % std::min<size_t>(bytes.size(), 64)] = uint8_t(rng());
					break;
				case 3:
					bytes.erase(bytes.begin() + std::ptrdiff_t(at), bytes.begin() + std::ptrdiff_t(std::min(bytes.size(), at + 1 + rng() % 16)));
					break;
				default:
					bytes.resize(at);
			}
		}
		return bytes;
	}

}

TEST(SessionAssets, PortraitsArePlainBmpsOfAPortraitsSize)
{
	const std::vector<uint8_t> large = AssetSamples::Bmp(210, 330, 24);
	const std::vector<uint8_t> small = AssetSamples::Bmp(54, 84, 8);
	std::string why;
	EXPECT_TRUE(CheckPortrait(large.data(), large.size(), true, &why)) << why;
	EXPECT_TRUE(CheckPortrait(small.data(), small.size(), false, &why)) << why;
	EXPECT_TRUE(Portrait(AssetSamples::Bmp(54, 84, 4), false));
	EXPECT_TRUE(Portrait(AssetSamples::Bmp(100, 120, 32), true));
	// the wrong size for its place, too large a file, a cut one
	EXPECT_FALSE(Portrait(small, true));
	EXPECT_FALSE(Portrait(large, false));
	EXPECT_FALSE(Portrait(AssetSamples::Bmp(512, 512, 24), true)); // 768 KiB
	EXPECT_FALSE(Portrait(AssetSamples::Bmp(55, 84, 4), false)); // an odd 4-bit width
	std::vector<uint8_t> bad = large;
	bad.pop_back();
	EXPECT_FALSE(Portrait(bad, true));
	bad = large;
	AssetSamples::Put32(bad, 22, uint32_t(-330)); // top-down
	EXPECT_FALSE(Portrait(bad, true));
	bad = large;
	AssetSamples::Put32(bad, 30, 1); // RLE
	EXPECT_FALSE(Portrait(bad, true));
	bad = large;
	AssetSamples::Put32(bad, 14, 124); // a V5 header
	EXPECT_FALSE(Portrait(bad, true));
	bad = small;
	AssetSamples::Put32(bad, 10, 60); // the pixels over the palette
	EXPECT_FALSE(Portrait(bad, false));
	EXPECT_FALSE(CheckPortrait(nullptr, 0, true, &why));
}

TEST(SessionAssets, ClipsAreOggVorbisOrPcm)
{
	std::string why;
	const std::vector<uint8_t> ogg = AssetSamples::Ogg(20000);
	EXPECT_TRUE(CheckClip(ogg.data(), ogg.size(), &why)) << why;
	const std::vector<uint8_t> wav = AssetSamples::Wav(8000);
	EXPECT_TRUE(CheckClip(wav.data(), wav.size(), &why)) << why;
	EXPECT_FALSE(Clip(AssetSamples::Ogg(MaxClip))); // over 192 KiB
	std::vector<uint8_t> bad = ogg;
	bad[100] ^= 1; // a checksum
	EXPECT_FALSE(Clip(bad));
	bad = ogg;
	bad.resize(bad.size() - 10);
	EXPECT_FALSE(Clip(bad));
	bad = ogg;
	bad.push_back(0);
	EXPECT_FALSE(Clip(bad));
	bad = wav;
	AssetSamples::Put16(bad, 20, 2); // ADPCM
	EXPECT_FALSE(Clip(bad));
	bad = wav;
	AssetSamples::Put32(bad, 40, 1u << 30);
	EXPECT_FALSE(Clip(bad));
	EXPECT_FALSE(Clip(std::vector<uint8_t>(100, 0)));
}

TEST(SessionAssets, NamesComeFromTheContent)
{
	const std::vector<uint8_t> large = AssetSamples::Bmp(210, 330, 24);
	const std::string name = PortraitName(large, true);
	EXPECT_TRUE(IsPortraitName(name)) << name;
	EXPECT_EQ(name.size(), 8u);
	EXPECT_EQ(name.back(), 'l');
	EXPECT_EQ(name, PortraitName(large, true));
	EXPECT_NE(name.substr(0, 7), PortraitName(AssetSamples::Bmp(210, 330, 24, 1), true).substr(0, 7));
	EXPECT_EQ(PortraitName(AssetSamples::Bmp(54, 84, 8), false).back(), 's');
	std::map<char, std::vector<uint8_t>> clips { { 'a', AssetSamples::Ogg(3000) }, { '0', AssetSamples::Wav(100) } };
	const std::string set = VoiceSetName(clips);
	EXPECT_TRUE(IsVoiceSetName(set)) << set;
	clips['b'] = AssetSamples::Ogg(100);
	EXPECT_NE(set, VoiceSetName(clips));

	EXPECT_TRUE(IsAssetFile(name + ".bmp"));
	EXPECT_TRUE(IsAssetFile(set + "a.wav"));
	EXPECT_TRUE(IsAssetFile(set + "_.WAV"));
	for (const char* file : { "#12345l.bmp", "#1234567.bmp", "#123456x.bmp", "#123456l.ogg", "#123456!.wav", "#12345gl.bmp", "a123456l.bmp", "#123456l.bmp.x", "../#12345.bmp", "#123456l.are" }) {
		EXPECT_FALSE(IsAssetFile(file)) << file;
	}
	std::string why;
	EXPECT_TRUE(CheckAssetFile(name + ".bmp", large, &why)) << why;
	EXPECT_FALSE(CheckAssetFile(name.substr(0, 7) + "s.bmp", large, &why)); // a large portrait as a small one
	EXPECT_FALSE(CheckAssetFile(set + "a.wav", large, &why));
}

TEST(SessionAssets, UploadsArriveInPartsAndInOrder)
{
	Staging staging;
	const std::vector<uint8_t> large = AssetSamples::Bmp(210, 330, 24);
	EXPECT_EQ(Upload(staging, Kind::LargePortrait, large), PortraitName(large, true));
	ASSERT_EQ(staging.portraits.size(), 1u);
	EXPECT_EQ(staging.portraits.begin()->second, large);

	const std::map<char, std::vector<uint8_t>> clips { { '0', AssetSamples::Wav(3000) }, { 'a', AssetSamples::Ogg(9000) }, { 'z', AssetSamples::Ogg(2000, 5) } };
	std::string done;
	for (const auto& clip : clips) {
		done = Upload(staging, Kind::VoiceClip, clip.second, clip.first, clips.size());
	}
	EXPECT_EQ(done, VoiceSetName(clips));
	ASSERT_EQ(staging.voiceSets.count(done), 1u);
	EXPECT_EQ(staging.voiceSets[done], clips);

	// the commands' fields
	EXPECT_TRUE(CheckChunkFields(0, 0, 1000, 0, 896));
	EXPECT_FALSE(CheckChunkFields(0, 0, 1000, 0, 897));
	EXPECT_FALSE(CheckChunkFields(0, 900, 1000, 0, 101));
	EXPECT_FALSE(CheckChunkFields(0, 0, int(MaxPortrait) + 1, 0, 10));
	EXPECT_FALSE(CheckChunkFields(1, 0, 100, 1, 10));
	EXPECT_TRUE(CheckChunkFields(3, 0, 100, 0, 10)); // a character file
	EXPECT_FALSE(CheckChunkFields(3, 0, int(MaxCharacterFile) + 1, 0, 10));
	EXPECT_FALSE(CheckChunkFields(3, 0, 100, 1, 10));
	EXPECT_FALSE(CheckChunkFields(4, 0, 100, 0, 10));
	EXPECT_FALSE(CheckChunkFields(2, 0, 100, 37 | 1 << 8, 10));
	EXPECT_FALSE(CheckChunkFields(2, 0, 100, 0, 10)); // no clip count
	EXPECT_FALSE(CheckChunkFields(2, 0, 100, 1 | 38 << 8, 10));
	EXPECT_FALSE(CheckChunkFields(2, -1, 100, 1 | 1 << 8, 10));
	EXPECT_FALSE(CheckChunkFields(0, 0, 100, 0, 0));

	// out of order, a gap, a different file's part: the file arriving is dropped
	const std::vector<Chunk> parts = Chunks(Kind::SmallPortrait, AssetSamples::Bmp(54, 84, 24));
	ASSERT_GE(parts.size(), 3u);
	std::string why;
	EXPECT_TRUE(TakeChunk(staging, parts[0].kind, parts[0].offset, parts[0].total, parts[0].clip, parts[0].bytes, &done, &why));
	EXPECT_FALSE(TakeChunk(staging, parts[2].kind, parts[2].offset, parts[2].total, parts[2].clip, parts[2].bytes, &done, &why));
	EXPECT_FALSE(TakeChunk(staging, parts[1].kind, parts[1].offset, parts[1].total, parts[1].clip, parts[1].bytes, &done, &why));
	// a complete file that is no portrait: refused, nothing kept
	std::vector<uint8_t> junk(2000, 'x');
	junk[0] = 'B';
	junk[1] = 'M';
	size_t before = staging.portraits.size();
	for (const Chunk& chunk : Chunks(Kind::LargePortrait, junk)) {
		TakeChunk(staging, chunk.kind, chunk.offset, chunk.total, chunk.clip, chunk.bytes, &done, &why);
	}
	EXPECT_EQ(staging.portraits.size(), before);
	// a seat keeps few uploads at once
	for (uint8_t seed = 0; seed < 5; ++seed) {
		Upload(staging, Kind::SmallPortrait, AssetSamples::Bmp(54, 84, 8, seed));
	}
	EXPECT_EQ(staging.portraits.size(), MaxStagedPortraits);
	// the digest follows what was taken
	Staging other;
	Upload(other, Kind::LargePortrait, large);
	Staging again;
	Upload(again, Kind::LargePortrait, large);
	EXPECT_EQ(other.digest, again.digest);
	EXPECT_NE(other.digest, Staging().digest);
}

TEST(SessionAssets, AVoiceSetHasAtMostTwoMegabytes)
{
	Staging staging;
	std::string done;
	std::string why;
	const std::vector<uint8_t> clip = AssetSamples::Ogg(MaxClip - 4096);
	ASSERT_TRUE(Clip(clip));
	bool refused = false;
	for (size_t i = 0; i < MaxClips && !refused; ++i) {
		for (const Chunk& chunk : Chunks(Kind::VoiceClip, clip, ClipSuffixes[i], MaxClips)) {
			if (!TakeChunk(staging, chunk.kind, chunk.offset, chunk.total, chunk.clip, chunk.bytes, &done, &why)) {
				refused = true;
				break;
			}
		}
	}
	EXPECT_TRUE(refused);
	EXPECT_TRUE(staging.voiceSets.empty());
	EXPECT_TRUE(staging.clips.empty());
}

TEST(SessionAssets, FuzzedFilesAndPartsAreRefusedNotTrusted)
{
	std::mt19937 rng(4321);
	const std::vector<std::vector<uint8_t>> portraits = { AssetSamples::Bmp(210, 330, 24), AssetSamples::Bmp(54, 84, 8), AssetSamples::Bmp(54, 84, 4), AssetSamples::Bmp(90, 120, 32) };
	const std::vector<std::vector<uint8_t>> clips = { AssetSamples::Ogg(9000), AssetSamples::Wav(2000) };
	for (int i = 0; i < 20000; ++i) {
		const std::vector<uint8_t>& base = portraits[size_t(i) % portraits.size()];
		const std::vector<uint8_t> bytes = Mutate(base, rng);
		for (bool large : { true, false }) {
			if (!CheckPortrait(bytes.data(), bytes.size(), large, nullptr)) continue;
			// what passes is what GemRB's BMP importer reads safely: its header and rows fit
			ASSERT_GE(bytes.size(), 54u);
			const uint32_t width = uint32_t(bytes[18] | bytes[19] << 8 | bytes[20] << 16 | uint32_t(bytes[21]) << 24);
			const uint32_t height = uint32_t(bytes[22] | bytes[23] << 8 | bytes[24] << 16 | uint32_t(bytes[25]) << 24);
			const uint32_t offset = uint32_t(bytes[10] | bytes[11] << 8 | bytes[12] << 16 | uint32_t(bytes[13]) << 24);
			const uint16_t bits = uint16_t(bytes[28] | bytes[29] << 8);
			EXPECT_LE(width, 512u);
			EXPECT_LE(height, 512u);
			EXPECT_LE(offset + ((size_t(width) * bits / 8 + 3) & ~size_t(3)) * height, bytes.size());
		}
		const std::vector<uint8_t> clip = Mutate(clips[size_t(i) % clips.size()], rng);
		CheckClip(clip.data(), clip.size(), nullptr);
	}
	// parts with random fields, in random order: never more than the caps, never a crash
	Staging staging;
	const std::vector<Chunk> parts = Chunks(Kind::LargePortrait, portraits[0]);
	for (int i = 0; i < 20000; ++i) {
		Chunk chunk = parts[rng() % parts.size()];
		switch (rng() % 4) {
			case 0:
				chunk.kind = int(rng() % 4) - 1;
				break;
			case 1:
				chunk.offset = int(rng() % (MaxPortrait + 2000)) - 1000;
				break;
			case 2:
				chunk.total = int(rng() % (MaxVoiceSet + 10));
				chunk.clip = int(rng() % 0x3000);
				break;
			default:
				chunk.bytes.resize(rng() % 1100, 'x');
		}
		std::string done;
		TakeChunk(staging, chunk.kind, chunk.offset, chunk.total, chunk.clip, chunk.bytes, &done, nullptr);
		ASSERT_LE(staging.bytes.size(), MaxPortrait);
		ASSERT_LE(staging.portraits.size(), MaxStagedPortraits);
		ASSERT_LE(staging.voiceSets.size(), MaxStagedVoiceSets);
		ASSERT_LE(staging.clips.size(), MaxClips);
	}
	// the peer check of the command (CheckSessionCommand) refuses what TakeChunk would
	Command cmd(CommandVerb::CharacterAsset);
	cmd.seat = 2;
	cmd.ints = { 0, 0, 1000, 0 };
	cmd.text.assign(896, 'x');
	EXPECT_TRUE(CheckSessionCommand(cmd, nullptr));
	cmd.text.push_back('x');
	EXPECT_FALSE(CheckSessionCommand(cmd, nullptr));
	cmd.text.resize(10);
	cmd.actors = { 1 };
	EXPECT_FALSE(CheckSessionCommand(cmd, nullptr));
	EXPECT_TRUE(IsSessionVerb(CommandVerb::CharacterAsset));
	// it survives the wire with its bytes (any byte, NUL included)
	Command wire(CommandVerb::CharacterAsset);
	wire.ints = { 2, 896, 2000, 11 | 3 << 8 };
	for (int i = 0; i < 896; ++i) {
		wire.text.push_back(char(i));
	}
	std::vector<Command> back;
	ASSERT_TRUE(DeserializeCommands(SerializeCommands({ wire }), back));
	ASSERT_EQ(back.size(), 1u);
	EXPECT_EQ(back[0].text, wire.text);
	EXPECT_EQ(back[0].ints, wire.ints);
}

namespace {

	struct ZipMember {
		std::string name;
		std::vector<uint8_t> bytes;
		bool deflate = false;
	};

	// a .zip archive as common tools write it: local headers, the central directory, its end
	std::vector<uint8_t> Zip(const std::vector<ZipMember>& members)
	{
		std::vector<uint8_t> out;
		std::vector<uint8_t> dir;
		const auto add16 = [](std::vector<uint8_t>& v, uint32_t x) {
			v.push_back(uint8_t(x));
			v.push_back(uint8_t(x >> 8));
		};
		const auto add32 = [&add16](std::vector<uint8_t>& v, uint32_t x) {
			add16(v, x & 0xFFFF);
			add16(v, x >> 16);
		};
		for (const ZipMember& m : members) {
			std::vector<uint8_t> packed = m.bytes;
			if (m.deflate) {
				packed.assign(compressBound(uLong(m.bytes.size())) + 64, 0);
				z_stream z {};
				deflateInit2(&z, 9, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
				z.next_in = const_cast<Bytef*>(m.bytes.data());
				z.avail_in = uInt(m.bytes.size());
				z.next_out = packed.data();
				z.avail_out = uInt(packed.size());
				deflate(&z, Z_FINISH);
				packed.resize(packed.size() - z.avail_out);
				deflateEnd(&z);
			}
			const uint32_t crc = uint32_t(crc32(0, m.bytes.data(), uInt(m.bytes.size())));
			const uint32_t local = uint32_t(out.size());
			add32(out, 0x04034B50);
			add16(out, 20);
			add16(out, 0);
			add16(out, m.deflate ? 8 : 0);
			add32(out, 0);
			add32(out, crc);
			add32(out, uint32_t(packed.size()));
			add32(out, uint32_t(m.bytes.size()));
			add16(out, uint32_t(m.name.size()));
			add16(out, 0);
			out.insert(out.end(), m.name.begin(), m.name.end());
			out.insert(out.end(), packed.begin(), packed.end());
			add32(dir, 0x02014B50);
			add16(dir, 20);
			add16(dir, 20);
			add16(dir, 0);
			add16(dir, m.deflate ? 8 : 0);
			add32(dir, 0);
			add32(dir, crc);
			add32(dir, uint32_t(packed.size()));
			add32(dir, uint32_t(m.bytes.size()));
			add16(dir, uint32_t(m.name.size()));
			add16(dir, 0);
			add16(dir, 0);
			add16(dir, 0);
			add16(dir, 0);
			add32(dir, 0);
			add32(dir, local);
			dir.insert(dir.end(), m.name.begin(), m.name.end());
		}
		const uint32_t dirAt = uint32_t(out.size());
		out.insert(out.end(), dir.begin(), dir.end());
		add32(out, 0x06054B50);
		add16(out, 0);
		add16(out, 0);
		add16(out, uint32_t(members.size()));
		add16(out, uint32_t(members.size()));
		add32(out, uint32_t(dir.size()));
		add32(out, dirAt);
		add16(out, 0);
		return out;
	}

	// a character file as GemRB writes one: CHR V2.0, a CRE V1.0 with no lists, its item slots
	std::vector<uint8_t> Chr()
	{
		std::vector<uint8_t> out(0x64 + 0x2D4 + 0x50, 0);
		std::memcpy(out.data(), "CHR V2.0", 8);
		std::memcpy(out.data() + 8, "Testy", 5);
		AssetSamples::Put32(out, 0x28, 0x64);
		AssetSamples::Put32(out, 0x2C, 0x2D4 + 0x50);
		std::memcpy(out.data() + 0x64, "CRE V1.0", 8);
		AssetSamples::Put32(out, 0x64 + 0x2B8, 0x2D4);
		return out;
	}

}

TEST(SessionAssets, AVoiceSetComesAsAZip)
{
	const std::vector<uint8_t> a = AssetSamples::Ogg(9000);
	const std::vector<uint8_t> b = AssetSamples::Wav(2000);
	const std::vector<uint8_t> c = AssetSamples::Ogg(5000);
	// a folder in the archive, mixed case, stored and deflated, other files and a smaller set beside
	const std::vector<uint8_t> zip = Zip({ { "MyVoice/MYVOICEa.wav", a, true }, { "MyVoice/myvoiceB.WAV", b, false }, { "MyVoice/MyVoice0.ogg", c, true }, { "readme.txt", { 'h', 'i' }, false }, { "__MACOSX/MyVoice/._MYVOICEa.wav", { 1, 2, 3 }, false }, { "other/OTHERa.wav", a, false } });
	std::map<char, std::vector<uint8_t>> clips;
	std::string set;
	std::string why;
	ASSERT_TRUE(ReadVoiceSetZip(zip, clips, &set, &why)) << why;
	EXPECT_EQ(set, "myvoice");
	ASSERT_EQ(clips.size(), 3u);
	EXPECT_EQ(clips['a'], a);
	EXPECT_EQ(clips['b'], b);
	EXPECT_EQ(clips['0'], c);
	// the uploads it makes are a voice set the server takes
	Staging staging;
	std::string done;
	for (const auto& clip : clips) {
		done = Upload(staging, Kind::VoiceClip, clip.second, clip.first, clips.size());
	}
	EXPECT_EQ(done, VoiceSetName(clips));
	// no set, no sound, not a zip
	EXPECT_FALSE(ReadVoiceSetZip(Zip({ { "readme.txt", { 'h' }, false } }), clips, nullptr, &why));
	EXPECT_FALSE(ReadVoiceSetZip(Zip({ { "MYVOICEa.wav", { 'n', 'o', 't', 'a', 's', 'o', 'u', 'n', 'd' }, false } }), clips, nullptr, &why));
	EXPECT_TRUE(clips.empty());
	EXPECT_FALSE(ReadVoiceSetZip(a, clips, nullptr, &why));
	// fuzzed archives: refused or read within the limits, never more
	std::mt19937 rng(99);
	for (int i = 0; i < 5000; ++i) {
		const std::vector<uint8_t> bad = Mutate(zip, rng);
		if (ReadVoiceSetZip(bad, clips, nullptr, nullptr)) {
			size_t total = 0;
			for (const auto& clip : clips) {
				EXPECT_TRUE(Clip(clip.second));
				total += clip.second.size();
			}
			EXPECT_LE(clips.size(), MaxClips);
			EXPECT_LE(total, MaxVoiceSet);
		}
	}
}

TEST(SessionAssets, APictureBecomesPortraits)
{
	// a wide picture, transparent on the left: the middle of it, scaled down; a small one scaled up
	std::vector<uint32_t> rgba(300 * 200);
	for (int y = 0; y < 200; ++y) {
		for (int x = 0; x < 300; ++x) {
			rgba[size_t(y) * 300 + size_t(x)] = x < 20 ? 0x00FFFFFFu : (0xFF000000u | uint32_t(x & 0xFF) | 0x00400000u);
		}
	}
	const std::vector<uint8_t> large = PortraitBmp(rgba, 300, 200, 169, 266);
	const std::vector<uint8_t> small = PortraitBmp(rgba, 300, 200, 54, 84);
	EXPECT_TRUE(Portrait(large, true));
	EXPECT_TRUE(Portrait(small, false));
	EXPECT_FALSE(Portrait(small, true)); // too small for a large one
	// the middle: no transparent (black) column, blue 0x40 everywhere
	EXPECT_EQ(large[54], 0x40); // bottom-left pixel's blue
	EXPECT_GT(large[56], 0); // its red: x > 20
	const std::vector<uint32_t> tiny(4, 0xFF102030u);
	const std::vector<uint8_t> up = PortraitBmp(tiny, 2, 2, 169, 266);
	ASSERT_TRUE(Portrait(up, true));
	EXPECT_EQ(up[54], 0x10);
	EXPECT_EQ(up[55], 0x20);
	EXPECT_EQ(up[56], 0x30);
	EXPECT_TRUE(PortraitBmp(tiny, 3, 2, 169, 266).empty()); // the wrong pixel count
}

TEST(SessionAssets, ACharacterFileIsChecked)
{
	const std::vector<uint8_t> chr = Chr();
	std::string why;
	ASSERT_TRUE(CheckCharacterFile(chr.data(), chr.size(), &why)) << why;
	const std::string name = CharacterFileName(chr);
	EXPECT_TRUE(IsCharacterFileName(name));
	EXPECT_EQ(name.back(), 'c');
	EXPECT_FALSE(IsCharacterFileName(name.substr(0, 7) + "l"));
	EXPECT_FALSE(IsAssetFile(name + ".chr")); // never in the cache or a save
	// the creature out of the file, a list out of the creature, not a CRE V1.0
	std::vector<uint8_t> bad = chr;
	AssetSamples::Put32(bad, 0x2C, uint32_t(chr.size()));
	EXPECT_FALSE(CheckCharacterFile(bad.data(), bad.size(), &why));
	bad = chr;
	AssetSamples::Put32(bad, 0x64 + 0x2C4, 0x2D4);
	AssetSamples::Put32(bad, 0x64 + 0x2C8, 3);
	EXPECT_FALSE(CheckCharacterFile(bad.data(), bad.size(), &why));
	bad = chr;
	bad[0x64 + 5] = '9';
	EXPECT_FALSE(CheckCharacterFile(bad.data(), bad.size(), &why));
	// it travels in parts as a portrait does
	Staging staging;
	EXPECT_EQ(Upload(staging, Kind::CharacterFile, chr), name);
	ASSERT_EQ(staging.characters.count(name), 1u);
	EXPECT_EQ(staging.characters[name], chr);
	std::vector<uint8_t> big(MaxCharacterFile + 1, 0);
	EXPECT_TRUE(Chunks(Kind::CharacterFile, big).empty());
	EXPECT_FALSE(CheckChunkFields(int(Kind::CharacterFile), 0, int(MaxCharacterFile) + 1, 0, 10));
	EXPECT_FALSE(CheckChunkFields(int(Kind::CharacterFile) + 1, 0, 100, 0, 10));
	// fuzzed: what passes has its lists inside it
	std::mt19937 rng(7);
	for (int i = 0; i < 20000; ++i) {
		const std::vector<uint8_t> mutated = Mutate(chr, rng);
		if (!CheckCharacterFile(mutated.data(), mutated.size(), nullptr)) continue;
		const uint32_t at = uint32_t(mutated[0x28] | mutated[0x29] << 8 | mutated[0x2A] << 16 | uint32_t(mutated[0x2B]) << 24);
		const uint32_t length = uint32_t(mutated[0x2C] | mutated[0x2D] << 8 | mutated[0x2E] << 16 | uint32_t(mutated[0x2F]) << 24);
		EXPECT_LE(size_t(at) + length, mutated.size());
	}
}

TEST(SessionRealDataAssets, TheGamesOwnVoiceSetsPassTheCheck)
{
	const char* game = std::getenv("GEMRB_TEST_BG2EE");
	if (!game || !*game) GTEST_SKIP() << "set GEMRB_TEST_BG2EE to a BG2:EE folder";
	const path_t folder = PathJoin(game, "lang", "en_US", "sounds");
	DirectoryIterator dir(folder);
	ASSERT_TRUE(dir) << folder;
	dir.SetFlags(DirectoryIterator::Files);
	size_t checked = 0;
	do {
		FileStream file;
		ASSERT_TRUE(file.Open(PathJoin(folder, dir.GetName())));
		std::vector<uint8_t> bytes(size_t(file.Size()));
		file.Read(bytes.data(), bytes.size());
		std::string why;
		EXPECT_TRUE(CheckClip(bytes.data(), bytes.size(), &why)) << dir.GetName() << ": " << why;
		++checked;
	} while (++dir);
	EXPECT_GT(checked, 400u);
}

}
