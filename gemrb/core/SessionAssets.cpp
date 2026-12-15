// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "SessionAssets.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

namespace GemRB {
namespace SessionAssets {

	namespace {

		bool Fail(std::string* why, const char* text)
		{
			if (why) *why = text;
			return false;
		}

		uint32_t U32(const uint8_t* p)
		{
			return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
		}

		uint16_t U16(const uint8_t* p)
		{
			return uint16_t(p[0] | p[1] << 8);
		}

		void Mix(uint64_t& h, const uint8_t* data, size_t size)
		{
			for (size_t i = 0; i < size; ++i) {
				h ^= data[i];
				h *= 0x100000001B3ULL;
			}
		}

		void MixNumber(uint64_t& h, uint64_t value)
		{
			uint8_t bytes[8];
			for (int i = 0; i < 8; ++i) {
				bytes[i] = uint8_t(value >> (8 * i));
			}
			Mix(h, bytes, 8);
		}

		std::string Hex6(uint64_t h)
		{
			static const char digits[] = "0123456789abcdef";
			std::string out = "#";
			for (int shift = 60; shift >= 40; shift -= 4) {
				out += digits[(h >> shift) & 0xF];
			}
			return out;
		}

		bool IsHex(char c)
		{
			return std::isxdigit(uint8_t(c)) != 0;
		}

		char Lower(char c)
		{
			return char(std::tolower(uint8_t(c)));
		}

		bool IsSuffix(char c)
		{
			return c != 0 && std::strchr(ClipSuffixes, Lower(c)) != nullptr;
		}

		// the Ogg CRC (polynomial 0x04C11DB7, not reflected, no final xor)
		const std::array<uint32_t, 256>& OggCrcTable()
		{
			static const std::array<uint32_t, 256> table = [] {
				std::array<uint32_t, 256> t {};
				for (uint32_t i = 0; i < 256; ++i) {
					uint32_t r = i << 24;
					for (int bit = 0; bit < 8; ++bit) {
						r = (r & 0x80000000U) ? (r << 1) ^ 0x04C11DB7U : r << 1;
					}
					t[i] = r;
				}
				return t;
			}();
			return table;
		}

		uint32_t OggCrc(const uint8_t* data, size_t size, size_t crcAt)
		{
			const auto& table = OggCrcTable();
			uint32_t crc = 0;
			for (size_t i = 0; i < size; ++i) {
				const uint8_t byte = (i >= crcAt && i < crcAt + 4) ? 0 : data[i];
				crc = (crc << 8) ^ table[((crc >> 24) ^ byte) & 0xFF];
			}
			return crc;
		}

		bool CheckOgg(const uint8_t* data, size_t size, std::string* why)
		{
			size_t at = 0;
			uint32_t serial = 0;
			uint32_t sequence = 0;
			bool ended = false;
			while (at < size) {
				if (ended) return Fail(why, "bytes after the Ogg stream's end");
				if (size - at < 27) return Fail(why, "a cut Ogg page");
				const uint8_t* page = data + at;
				if (std::memcmp(page, "OggS", 4) != 0 || page[4] != 0) return Fail(why, "not an Ogg page");
				const uint8_t flags = page[5];
				if (flags & ~0x07) return Fail(why, "bad Ogg page flags");
				const bool first = at == 0;
				if (bool(flags & 0x02) != first) return Fail(why, "the Ogg stream does not begin once");
				if (first && (flags & 0x01)) return Fail(why, "the first Ogg page continues a packet");
				const uint32_t pageSerial = U32(page + 14);
				const uint32_t pageSequence = U32(page + 18);
				if (first) {
					serial = pageSerial;
				} else if (pageSerial != serial || pageSequence != sequence + 1) {
					return Fail(why, "more than one Ogg stream, or pages out of order");
				}
				sequence = pageSequence;
				const size_t segments = page[26];
				if (segments == 0 || size - at - 27 < segments) return Fail(why, "a cut Ogg page");
				size_t body = 0;
				for (size_t i = 0; i < segments; ++i) {
					body += page[27 + i];
				}
				const size_t length = 27 + segments + body;
				if (size - at < length) return Fail(why, "a cut Ogg page");
				if (OggCrc(page, length, 22) != U32(page + 22)) return Fail(why, "an Ogg page's checksum is wrong");
				if (first) {
					// the Vorbis identification header, alone on the first page
					const uint8_t* id = page + 27 + segments;
					if (segments != 1 || body != 30 || id[0] != 1 || std::memcmp(id + 1, "vorbis", 6) != 0) return Fail(why, "not Ogg Vorbis");
					const uint32_t version = U32(id + 7);
					const uint8_t channels = id[11];
					const uint32_t rate = U32(id + 12);
					const uint8_t blocks = id[28];
					const int small = blocks & 0x0F;
					const int large = blocks >> 4;
					if (version != 0 || channels < 1 || channels > 2 || rate < 8000 || rate > 48000) return Fail(why, "the Vorbis stream is not mono or stereo at 8 to 48 kHz");
					if (small < 6 || large > 13 || small > large || (id[29] & 1) == 0) return Fail(why, "a bad Vorbis identification header");
				}
				ended = (flags & 0x04) != 0;
				at += length;
			}
			if (!ended) return Fail(why, "the Ogg stream has no end");
			if (sequence < 2) return Fail(why, "the Ogg stream holds no sound");
			return true;
		}

		bool CheckRiff(const uint8_t* data, size_t size, std::string* why)
		{
			if (size < 44 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) return Fail(why, "not a WAV file");
			if (size_t(U32(data + 4)) + 8 != size) return Fail(why, "the WAV file's size is wrong");
			size_t at = 12;
			bool format = false;
			uint16_t blockAlign = 0;
			while (size - at >= 8) {
				const uint8_t* chunk = data + at;
				const size_t length = U32(chunk + 4);
				if (length > size - at - 8) return Fail(why, "a cut WAV chunk");
				if (std::memcmp(chunk, "fmt ", 4) == 0) {
					if (format || length < 16 || length > 40) return Fail(why, "a bad WAV format chunk");
					const uint16_t tag = U16(chunk + 8);
					const uint16_t channels = U16(chunk + 10);
					const uint32_t rate = U32(chunk + 12);
					const uint32_t byteRate = U32(chunk + 16);
					blockAlign = U16(chunk + 20);
					const uint16_t bits = U16(chunk + 22);
					if (tag != 1 || channels < 1 || channels > 2 || rate < 8000 || rate > 48000 || (bits != 8 && bits != 16)) {
						return Fail(why, "the WAV file is not 8 or 16-bit PCM, mono or stereo, at 8 to 48 kHz");
					}
					if (blockAlign != channels * bits / 8 || byteRate != rate * blockAlign) return Fail(why, "the WAV format's rates disagree");
					format = true;
				} else if (std::memcmp(chunk, "data", 4) == 0) {
					if (!format) return Fail(why, "WAV data before its format");
					if (length == 0 || length % blockAlign) return Fail(why, "the WAV data is not whole samples");
					return true;
				}
				at += 8 + length + (length & 1);
			}
			return Fail(why, "the WAV file has no data");
		}

		size_t CapOf(int kind)
		{
			return kind == int(Kind::VoiceClip) ? MaxClip : MaxPortrait;
		}

	}

	bool CheckPortrait(const uint8_t* data, size_t size, bool large, std::string* why)
	{
		if (!data || size < 54 || size > MaxPortrait) return Fail(why, "the portrait is no BMP of at most 256 KiB");
		if (data[0] != 'B' || data[1] != 'M') return Fail(why, "the portrait is not a BMP");
		if (U32(data + 2) != size) return Fail(why, "the portrait's size is wrong");
		const uint32_t offset = U32(data + 10);
		// BITMAPINFOHEADER only: GemRB's importer reads its palette right after it
		if (U32(data + 14) != 40) return Fail(why, "the portrait's BMP header is not the plain one");
		const uint32_t width = U32(data + 18);
		const uint32_t height = U32(data + 22); // bottom-up only (a negative height is huge)
		const uint16_t planes = U16(data + 26);
		const uint16_t bits = U16(data + 28);
		const uint32_t compression = U32(data + 30);
		const uint32_t minW = large ? 64 : 16;
		const uint32_t maxW = large ? 512 : 128;
		const uint32_t minH = large ? 64 : 16;
		const uint32_t maxH = large ? 512 : 160;
		if (width < minW || width > maxW || height < minH || height > maxH) {
			return Fail(why, large ? "a large portrait is 64x64 to 512x512 pixels" : "a small portrait is 16x16 to 128x160 pixels");
		}
		if (planes != 1 || compression != 0) return Fail(why, "the portrait is compressed");
		if (bits != 4 && bits != 8 && bits != 24 && bits != 32) return Fail(why, "the portrait is not 4, 8, 24 or 32-bit");
		if (bits == 4 && (width & 1)) return Fail(why, "a 4-bit portrait has an even width");
		const size_t palette = bits <= 8 ? (size_t(1) << bits) * 4 : 0;
		if (offset < 54 + palette || offset > size) return Fail(why, "the portrait's pixels overlap its header");
		size_t row = size_t(width) * bits / 8;
		row = (row + 3) & ~size_t(3);
		if (row * height > size - offset) return Fail(why, "the portrait's pixels are cut");
		return true;
	}

	bool CheckClip(const uint8_t* data, size_t size, std::string* why)
	{
		if (!data || size < 44 || size > MaxClip) return Fail(why, "a voice clip is a sound of at most 192 KiB");
		if (std::memcmp(data, "OggS", 4) == 0) return CheckOgg(data, size, why);
		return CheckRiff(data, size, why);
	}

	std::string PortraitName(const std::vector<uint8_t>& bytes, bool large)
	{
		uint64_t h = 0xCBF29CE484222325ULL;
		const uint8_t tag[2] = { 'P', uint8_t(large ? 'l' : 's') };
		Mix(h, tag, 2);
		Mix(h, bytes.data(), bytes.size());
		return Hex6(h) + (large ? "l" : "s");
	}

	std::string VoiceSetName(const std::map<char, std::vector<uint8_t>>& clips)
	{
		uint64_t h = 0xCBF29CE484222325ULL;
		const uint8_t tag = 'V';
		Mix(h, &tag, 1);
		for (const auto& clip : clips) {
			const uint8_t suffix = uint8_t(Lower(clip.first));
			Mix(h, &suffix, 1);
			MixNumber(h, clip.second.size());
			Mix(h, clip.second.data(), clip.second.size());
		}
		return Hex6(h);
	}

	bool IsVoiceSetName(const std::string& name)
	{
		return name.size() == 7 && name[0] == '#' && std::all_of(name.begin() + 1, name.end(), IsHex);
	}

	bool IsPortraitName(const std::string& name)
	{
		return name.size() == 8 && IsVoiceSetName(name.substr(0, 7)) && (Lower(name[7]) == 'l' || Lower(name[7]) == 's');
	}

	bool IsAssetFile(const std::string& file)
	{
		if (file.size() != 12 || file[8] != '.') return false;
		std::string ext = file.substr(9);
		for (char& c : ext) {
			c = Lower(c);
		}
		const std::string stem = file.substr(0, 8);
		if (ext == "bmp") return IsPortraitName(stem);
		return ext == "wav" && IsVoiceSetName(stem.substr(0, 7)) && IsSuffix(stem[7]);
	}

	bool CheckAssetFile(const std::string& file, const std::vector<uint8_t>& bytes, std::string* why)
	{
		if (!IsAssetFile(file)) return Fail(why, "not the name of an uploaded file");
		if (Lower(file[9]) == 'b') return CheckPortrait(bytes.data(), bytes.size(), Lower(file[7]) == 'l', why);
		return CheckClip(bytes.data(), bytes.size(), why);
	}

	bool CheckChunkFields(int kind, int offset, int total, int clip, size_t chunkSize)
	{
		if (kind < 0 || kind > int(Kind::VoiceClip)) return false;
		if (total <= 0 || size_t(total) > CapOf(kind) || offset < 0 || offset >= total) return false;
		if (chunkSize == 0 || chunkSize > ChunkSize || chunkSize > size_t(total - offset)) return false;
		if (kind != int(Kind::VoiceClip)) return clip == 0;
		const int suffix = clip & 0xFF;
		const int count = clip >> 8;
		return clip >= 0 && size_t(suffix) < std::strlen(ClipSuffixes) && count >= 1 && size_t(count) <= MaxClips;
	}

	bool TakeChunk(Staging& s, int kind, int offset, int total, int clip, const std::string& chunk, std::string* done, std::string* why)
	{
		if (done) done->clear();
		const auto drop = [&s](bool set) {
			s.kind = -1;
			s.bytes.clear();
			s.bytes.shrink_to_fit();
			if (set) s.clips.clear();
		};
		if (!CheckChunkFields(kind, offset, total, clip, chunk.size())) {
			drop(true);
			return Fail(why, "bad upload fields");
		}
		const bool isClip = kind == int(Kind::VoiceClip);
		const char suffix = isClip ? ClipSuffixes[clip & 0xFF] : 0;
		const size_t count = isClip ? size_t(clip >> 8) : 0;
		if (offset == 0) {
			if (isClip && (s.clips.count(suffix) || count != s.clipCount)) s.clips.clear();
			size_t set = 0;
			for (const auto& entry : s.clips) {
				set += entry.second.size();
			}
			if (isClip && set + size_t(total) > MaxVoiceSet) {
				drop(true);
				return Fail(why, "the voice set is over 2 MiB");
			}
			s.kind = kind;
			s.suffix = suffix;
			s.clipCount = count;
			s.total = size_t(total);
			s.bytes.clear();
			s.bytes.reserve(s.total);
		} else if (s.kind != kind || s.total != size_t(total) || s.bytes.size() != size_t(offset) || s.suffix != suffix || (isClip && s.clipCount != count)) {
			drop(true);
			return Fail(why, "an upload's parts out of order");
		}
		s.bytes.insert(s.bytes.end(), chunk.begin(), chunk.end());
		MixNumber(s.digest, uint64_t(kind) << 48 ^ uint64_t(uint32_t(offset)) << 16 ^ uint64_t(uint32_t(clip)));
		MixNumber(s.digest, uint64_t(uint32_t(total)));
		Mix(s.digest, reinterpret_cast<const uint8_t*>(chunk.data()), chunk.size());
		if (s.bytes.size() < s.total) return true;

		// the file is complete: checked, then kept
		std::vector<uint8_t> bytes = std::move(s.bytes);
		drop(false);
		if (!isClip) {
			const bool large = kind == int(Kind::LargePortrait);
			if (!CheckPortrait(bytes.data(), bytes.size(), large, why)) return false;
			const std::string name = PortraitName(bytes, large);
			if (!s.portraits.count(name) && s.portraits.size() >= MaxStagedPortraits) s.portraits.erase(s.portraits.begin());
			s.portraits[name] = std::move(bytes);
			if (done) *done = name;
			return true;
		}
		if (!CheckClip(bytes.data(), bytes.size(), why)) {
			s.clips.clear();
			return false;
		}
		s.clips[suffix] = std::move(bytes);
		if (s.clips.size() < s.clipCount) return true;
		const std::string name = VoiceSetName(s.clips);
		if (!s.voiceSets.count(name) && s.voiceSets.size() >= MaxStagedVoiceSets) s.voiceSets.erase(s.voiceSets.begin());
		s.voiceSets[name] = std::move(s.clips);
		s.clips.clear();
		if (done) *done = name;
		return true;
	}

	std::vector<Chunk> Chunks(Kind kind, const std::vector<uint8_t>& bytes, char suffix, size_t clipCount)
	{
		std::vector<Chunk> out;
		int clip = 0;
		if (kind == Kind::VoiceClip) {
			const char* at = std::strchr(ClipSuffixes, Lower(suffix));
			if (!suffix || !at || clipCount < 1 || clipCount > MaxClips) return out;
			clip = int(at - ClipSuffixes) | int(clipCount) << 8;
		}
		if (bytes.empty() || bytes.size() > CapOf(int(kind))) return out;
		for (size_t offset = 0; offset < bytes.size(); offset += ChunkSize) {
			Chunk chunk;
			chunk.kind = int(kind);
			chunk.offset = int(offset);
			chunk.total = int(bytes.size());
			chunk.clip = clip;
			const size_t n = std::min(ChunkSize, bytes.size() - offset);
			chunk.bytes.assign(reinterpret_cast<const char*>(bytes.data() + offset), n);
			out.push_back(std::move(chunk));
		}
		return out;
	}
}
}
