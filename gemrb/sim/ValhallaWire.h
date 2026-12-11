// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The little-endian writer the Valhalla server encodes views, events and details with.

#ifndef SIM_VALHALLAWIRE_H
#define SIM_VALHALLAWIRE_H

#include "ie_types.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace GemRB {
namespace Valhalla {

	// little-endian, fixed widths
	class Writer {
	public:
		explicit Writer(std::vector<uint8_t>& out)
			: out(out) {}

		void U8(uint8_t v) { out.push_back(v); }
		void U16(uint16_t v)
		{
			U8(uint8_t(v));
			U8(uint8_t(v >> 8));
		}
		void U32(uint32_t v)
		{
			U16(uint16_t(v));
			U16(uint16_t(v >> 16));
		}
		void U64(uint64_t v)
		{
			U32(uint32_t(v));
			U32(uint32_t(v >> 32));
		}
		void I32(int32_t v) { U32(uint32_t(v)); }
		void I16(int16_t v) { U16(uint16_t(v)); }
		void Bytes(const void* data, size_t length)
		{
			const auto* bytes = static_cast<const uint8_t*>(data);
			out.insert(out.end(), bytes, bytes + length);
		}
		/** A resource name in a fixed 8-byte field, zero padded. */
		void Name8(const char* name, size_t length)
		{
			for (size_t i = 0; i < 8; ++i) {
				U8(i < length ? uint8_t(name[i]) : 0);
			}
		}
		void Name8(const ResRef& ref) { Name8(ref.c_str(), ref.length()); }
		/** UTF-8 with a u16 (or u8) length, cut at a character boundary to at most maxBytes. */
		void Text(const std::string& utf8, size_t maxBytes, bool shortLength = false)
		{
			size_t n = std::min(utf8.size(), std::min(maxBytes, size_t(shortLength ? 0xFF : 0xFFFF)));
			if (n < utf8.size()) {
				// back off continuation bytes so a cut character is dropped whole
				while (n > 0 && (uint8_t(utf8[n]) & 0xC0) == 0x80) {
					--n;
				}
			}
			if (shortLength) {
				U8(uint8_t(n));
			} else {
				U16(uint16_t(n));
			}
			out.insert(out.end(), utf8.begin(), utf8.begin() + std::ptrdiff_t(n));
		}
		void PatchU8(size_t at, uint8_t v) { out[at] = v; }
		void PatchU16(size_t at, uint16_t v)
		{
			out[at] = uint8_t(v);
			out[at + 1] = uint8_t(v >> 8);
		}
		void PatchU32(size_t at, uint32_t v)
		{
			PatchU16(at, uint16_t(v));
			PatchU16(at + 2, uint16_t(v >> 16));
		}
		size_t Size() const noexcept { return out.size(); }

	private:
		std::vector<uint8_t>& out;
	};

}
}

#endif
