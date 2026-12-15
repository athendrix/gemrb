// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Made-up portraits and voice clips for the tests of SessionAssets (no game's files).

#ifndef SESSIONASSETSSAMPLES_H
#define SESSIONASSETSSAMPLES_H

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace GemRB {
namespace AssetSamples {

	inline void Put32(std::vector<uint8_t>& out, size_t at, uint32_t value)
	{
		for (int i = 0; i < 4; ++i) {
			out[at + size_t(i)] = uint8_t(value >> (8 * i));
		}
	}

	inline void Put16(std::vector<uint8_t>& out, size_t at, uint16_t value)
	{
		out[at] = uint8_t(value);
		out[at + 1] = uint8_t(value >> 8);
	}

	/** A bottom-up BITMAPINFOHEADER BMP, 8-bit (a grey palette) or 24-bit, a gradient seeded by seed. */
	inline std::vector<uint8_t> Bmp(uint32_t width, uint32_t height, uint16_t bits, uint8_t seed = 0)
	{
		const size_t palette = bits <= 8 ? (size_t(1) << bits) * 4 : 0;
		size_t row = size_t(width) * bits / 8;
		row = (row + 3) & ~size_t(3);
		const size_t offset = 54 + palette;
		std::vector<uint8_t> out(offset + row * height);
		out[0] = 'B';
		out[1] = 'M';
		Put32(out, 2, uint32_t(out.size()));
		Put32(out, 10, uint32_t(offset));
		Put32(out, 14, 40);
		Put32(out, 18, width);
		Put32(out, 22, height);
		Put16(out, 26, 1);
		Put16(out, 28, bits);
		Put32(out, 34, uint32_t(row * height));
		for (size_t i = 0; i < palette / 4; ++i) {
			out[54 + i * 4] = out[55 + i * 4] = out[56 + i * 4] = uint8_t(i);
		}
		for (size_t y = 0; y < height; ++y) {
			for (size_t x = 0; x < row; ++x) {
				out[offset + y * row + x] = uint8_t(x + y + seed);
			}
		}
		return out;
	}

	inline uint32_t OggCrc(const std::vector<uint8_t>& page)
	{
		uint32_t crc = 0;
		for (uint8_t byte : page) {
			crc ^= uint32_t(byte) << 24;
			for (int bit = 0; bit < 8; ++bit) {
				crc = (crc & 0x80000000U) ? (crc << 1) ^ 0x04C11DB7U : crc << 1;
			}
		}
		return crc;
	}

	inline void OggPage(std::vector<uint8_t>& out, uint8_t flags, uint32_t sequence, const std::vector<uint8_t>& body)
	{
		std::vector<uint8_t> page(27);
		std::memcpy(page.data(), "OggS", 4);
		page[5] = flags;
		Put32(page, 14, 0x1234); // serial
		Put32(page, 18, sequence);
		size_t left = body.size();
		std::vector<uint8_t> lacing;
		while (left >= 255) {
			lacing.push_back(255);
			left -= 255;
		}
		lacing.push_back(uint8_t(left));
		page[26] = uint8_t(lacing.size());
		page.insert(page.end(), lacing.begin(), lacing.end());
		page.insert(page.end(), body.begin(), body.end());
		Put32(page, 22, OggCrc(page));
		out.insert(out.end(), page.begin(), page.end());
	}

	/** An Ogg stream shaped as Vorbis (identification header, a header page, sound pages). */
	inline std::vector<uint8_t> Ogg(size_t soundBytes, uint8_t seed = 0)
	{
		std::vector<uint8_t> id(30);
		id[0] = 1;
		std::memcpy(id.data() + 1, "vorbis", 6);
		id[11] = 1; // mono
		Put32(id, 12, 22050);
		id[28] = 0xB8; // block sizes 256 and 2048
		id[29] = 1;
		std::vector<uint8_t> out;
		OggPage(out, 0x02, 0, id);
		std::vector<uint8_t> headers(64, uint8_t(3 + seed));
		OggPage(out, 0, 1, headers);
		uint32_t sequence = 2;
		size_t left = soundBytes;
		do {
			const size_t n = std::min<size_t>(left, 4000);
			std::vector<uint8_t> sound(n);
			for (size_t i = 0; i < n; ++i) {
				sound[i] = uint8_t(i * 7 + seed + sequence);
			}
			left -= n;
			OggPage(out, left == 0 ? 0x04 : 0, sequence++, sound);
		} while (left > 0);
		return out;
	}

	/** A 16-bit mono PCM RIFF WAV. */
	inline std::vector<uint8_t> Wav(size_t samples, uint8_t seed = 0)
	{
		std::vector<uint8_t> out(44 + samples * 2);
		std::memcpy(out.data(), "RIFF", 4);
		Put32(out, 4, uint32_t(out.size() - 8));
		std::memcpy(out.data() + 8, "WAVEfmt ", 8);
		Put32(out, 16, 16);
		Put16(out, 20, 1);
		Put16(out, 22, 1);
		Put32(out, 24, 22050);
		Put32(out, 28, 44100);
		Put16(out, 32, 2);
		Put16(out, 34, 16);
		std::memcpy(out.data() + 36, "data", 4);
		Put32(out, 40, uint32_t(samples * 2));
		for (size_t i = 0; i < samples * 2; ++i) {
			out[44 + i] = uint8_t(i + seed);
		}
		return out;
	}
}
}

#endif
