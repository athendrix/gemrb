/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * SHA-256 (FIPS 180-4). */
#include "sha256.h"

#include <string.h>

static const uint32_t K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
	0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
	0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
	0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
	0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
	0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static uint32_t rotate(uint32_t x, int n)
{
	return x >> n | x << (32 - n);
}

static void blocks(uint32_t h[8], const uint8_t* p, size_t count)
{
	for (; count; count--, p += 64) {
		uint32_t w[64], v[8];
		for (int i = 0; i < 16; i++) w[i] = (uint32_t) p[4 * i] << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
		for (int i = 16; i < 64; i++) {
			uint32_t a = w[i - 15], b = w[i - 2];
			w[i] = w[i - 16] + (rotate(a, 7) ^ rotate(a, 18) ^ a >> 3) + w[i - 7] + (rotate(b, 17) ^ rotate(b, 19) ^ b >> 10);
		}
		memcpy(v, h, sizeof(v));
		for (int i = 0; i < 64; i++) {
			uint32_t e = v[4], a = v[0];
			uint32_t t = v[7] + (rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25)) + ((e & v[5]) ^ (~e & v[6])) + K[i] + w[i];
			uint32_t u = (rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22)) + ((a & v[1]) ^ (a & v[2]) ^ (v[1] & v[2]));
			v[7] = v[6];
			v[6] = v[5];
			v[5] = e;
			v[4] = v[3] + t;
			v[3] = v[2];
			v[2] = v[1];
			v[1] = a;
			v[0] = t + u;
		}
		for (int i = 0; i < 8; i++) h[i] += v[i];
	}
}

void sha256Start(Sha256* s)
{
	static const uint32_t first[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
	memcpy(s->h, first, sizeof(first));
	s->size = 0;
}

void sha256Add(Sha256* s, const void* data, size_t size)
{
	const uint8_t* p = data;
	size_t have = s->size % 64;
	s->size += size;
	if (have) {
		size_t more = size < 64 - have ? size : 64 - have;
		memcpy(s->block + have, p, more);
		if (have + more < 64) return;
		blocks(s->h, s->block, 1);
		p += more;
		size -= more;
	}
	blocks(s->h, p, size / 64);
	memcpy(s->block, p + size / 64 * 64, size % 64);
}

void sha256End(Sha256* s, char hex[65])
{
	uint8_t end[72] = { 0x80 };
	size_t have = s->size % 64, pad = (have < 56 ? 56 : 120) - have;
	uint64_t bits = s->size * 8;
	for (int i = 0; i < 8; i++) end[pad + i] = (uint8_t) (bits >> (56 - 8 * i));
	sha256Add(s, end, pad + 8);
	for (int i = 0; i < 64; i++) hex[i] = "0123456789abcdef"[s->h[i / 8] >> (28 - 4 * (i % 8)) & 15];
	hex[64] = 0;
}
