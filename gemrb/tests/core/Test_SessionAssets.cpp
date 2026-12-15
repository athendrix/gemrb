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
	EXPECT_FALSE(CheckChunkFields(3, 0, 100, 0, 10));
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
