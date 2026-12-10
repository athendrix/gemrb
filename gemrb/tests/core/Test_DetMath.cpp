// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Deterministic math (fork/ARCHITECTURE.md, stage S4). The expected values were computed with
// 300-bit arithmetic (mpmath) and rounded once to the nearest double/float, never from the libm
// the test runs on; the digest test pins the exact bits this implementation gives, which every
// platform (glibc, MSVC, MinGW, wasm) must reproduce.

#include "../../core/DetMath.h"
#include "../../core/Orientation.h"
#include "../../core/Region.h"
#include "../../includes/globals.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>

namespace GemRB {

static uint64_t Bits(double x)
{
	uint64_t u;
	std::memcpy(&u, &x, sizeof(u));
	return u;
}

static double FromBits(uint64_t u)
{
	double x;
	std::memcpy(&x, &u, sizeof(x));
	return x;
}

static uint32_t FloatBits(float x)
{
	uint32_t u;
	std::memcpy(&u, &x, sizeof(u));
	return u;
}

// distance in units in the last place between two finite doubles of the same sign (or zero)
static uint64_t UlpDiff(double a, double b)
{
	if (a == b) return 0;
	const int64_t ia = static_cast<int64_t>(Bits(a));
	const int64_t ib = static_cast<int64_t>(Bits(b));
	if ((ia < 0) != (ib < 0)) return UINT64_MAX;
	return static_cast<uint64_t>(ia > ib ? ia - ib : ib - ia);
}

static uint32_t UlpDiff(float a, float b)
{
	const int32_t ia = static_cast<int32_t>(FloatBits(a));
	const int32_t ib = static_cast<int32_t>(FloatBits(b));
	if ((ia < 0) != (ib < 0)) return UINT32_MAX;
	return static_cast<uint32_t>(ia > ib ? ia - ib : ib - ia);
}

TEST(DetMath, ISqrtIsTheExactFloorRoot)
{
	for (uint64_t n = 0; n < (1u << 20); ++n) {
		const uint64_t s = DetMath::ISqrt(n);
		ASSERT_LE(s * s, n) << n;
		ASSERT_GT((s + 1) * (s + 1), n) << n;
	}
	// around large squares, where double(n) rounds
	for (uint64_t k : { 46340ULL, 65535ULL, 94906265ULL, 1ULL << 26, (1ULL << 26) + 1, 3037000499ULL, 4294967295ULL }) {
		EXPECT_EQ(DetMath::ISqrt(k * k), k);
		EXPECT_EQ(DetMath::ISqrt(k * k - 1), k - 1);
		if (k < 4294967295ULL) {
			EXPECT_EQ(DetMath::ISqrt(k * k + 2 * k), k); // (k+1)² - 1
		}
	}
	EXPECT_EQ(DetMath::ISqrt(UINT64_MAX), 4294967295U);
	EXPECT_EQ(DetMath::ISqrt(2147483647ULL), 46340U);
}

TEST(DetMath, IDistance)
{
	EXPECT_EQ(DetMath::IDistance(0, 0), 0U);
	EXPECT_EQ(DetMath::IDistance(3, 4), 5U);
	EXPECT_EQ(DetMath::IDistance(-3, 4), 5U);
	EXPECT_EQ(DetMath::IDistance(1, 1), 1U);
	EXPECT_EQ(DetMath::IDistance(5120, 3712), 6324U); // the largest IE map's diagonal
	EXPECT_EQ(DetMath::IDistance(-32000, 32000), 45254U);

	// the old code truncated std::hypot; on integers it agrees with the exact floor everywhere
	// (the reference here is integer arithmetic, not libm)
	for (int dy = -300; dy <= 300; dy += 7) {
		for (int dx = -300; dx <= 300; ++dx) {
			const uint64_t n = uint64_t(dx * dx + dy * dy);
			const uint64_t s = DetMath::IDistance(dx, dy);
			ASSERT_TRUE(s * s <= n && (s + 1) * (s + 1) > n) << dx << "," << dy;
		}
	}
	// and the Point overload of Distance() (plain IEEE sqrt) gives the same
	EXPECT_EQ(Distance(Point(10, 10), Point(5130, 3722)), 6324U);
}

TEST(DetMath, FloorLog2)
{
	EXPECT_EQ(DetMath::FloorLog2(0), -1);
	EXPECT_EQ(DetMath::FloorLog2(1), 0);
	EXPECT_EQ(DetMath::FloorLog2(2), 1);
	EXPECT_EQ(DetMath::FloorLog2(3), 1);
	EXPECT_EQ(DetMath::FloorLog2(0x8000), 15);
	EXPECT_EQ(DetMath::FloorLog2(0xFFFF), 15);
	EXPECT_EQ(DetMath::FloorLog2(0x80000000U), 31);
	EXPECT_EQ(DetMath::FloorLog2(0xFFFFFFFFU), 31);
}

TEST(DetMath, HypotfIsCorrectlyRounded)
{
	struct Case {
		float x, y;
		uint32_t expected; // the exact hypot rounded to float
	};
	const Case cases[] = {
		{ 3.0f, 4.0f, 0x40A00000U },
		{ 1.0f, 1.0f, 0x3FB504F3U },
		{ 0.5f, 0.25f, 0x3F0F1BBDU },
		{ 0.0625f, 0.0833333358168602f, 0x3DD55556U },
		{ 2.5f, -7.75f, 0x41024ABFU },
		{ 0.10000000149011612f, 0.20000000298023224f, 0x3E64F92EU },
		{ 100.30000305175781f, 0.0010000000474974513f, 0x42C8999AU },
		{ -1.0f, -2.0f, 0x400F1BBDU },
		{ 0.0010000000474974513f, 0.0010000000474974513f, 0x3AB95D23U },
		{ 320.0f, 309.3333435058594f, 0x43DE88EFU },
	};
	for (const auto& c : cases) {
		EXPECT_EQ(FloatBits(DetMath::Hypotf(c.x, c.y)), c.expected) << c.x << ", " << c.y;
	}
	EXPECT_EQ(DetMath::Hypotf(0, 0), 0.0f);
}

TEST(DetMath, SinCosWithinOneUlp)
{
	struct Case {
		uint64_t x, sin, cos; // input, correctly rounded sin and cos
	};
	const Case cases[] = {
		{ 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3FF0000000000000ULL }, // 0.0
		{ 0x3DDB7CDFD9D7BDBBULL, 0x3DDB7CDFD9D7BDBBULL, 0x3FF0000000000000ULL }, // 1e-10
		{ 0x3E601B2B29A4692BULL, 0x3E601B2B29A4692AULL, 0x3FEFFFFFFFFFFFFCULL }, // 3e-08
		{ 0x3FD0000000000000ULL, 0x3FCFAAEED4F31577ULL, 0x3FEF01549F7DEEA1ULL }, // 0.25
		{ 0x3FE0000000000000ULL, 0x3FDEAEE8744B05F0ULL, 0x3FEC1528065B7D50ULL }, // 0.5
		{ 0x3FE921FB54442D18ULL, 0x3FE6A09E667F3BCCULL, 0x3FE6A09E667F3BCDULL }, // 0.7853981633974483
		{ 0x3FF0000000000000ULL, 0x3FEAED548F090CEEULL, 0x3FE14A280FB5068CULL }, // 1.0
		{ 0x3FF8000000000000ULL, 0x3FEFEB7A9B2C6D8BULL, 0x3FB21BD54FC5F9A7ULL }, // 1.5
		{ 0x3FF921FB54442D18ULL, 0x3FF0000000000000ULL, 0x3C91A62633145C07ULL }, // 1.5707963267948966
		{ 0x4000000000000000ULL, 0x3FED18F6EAD1B446ULL, 0xBFDAA22657537205ULL }, // 2.0
		{ 0x4004000000000000ULL, 0x3FE326AF0DCFCAB1ULL, 0xBFE9A2F7EF858B7DULL }, // 2.5
		{ 0x4008000000000000ULL, 0x3FC210386DB6D55BULL, 0xBFEFAE04BE85E5D2ULL }, // 3.0
		{ 0x400921FB54442D18ULL, 0x3CA1A62633145C07ULL, 0xBFF0000000000000ULL }, // 3.141592653589793
		{ 0x400C000000000000ULL, 0xBFD6733B7EBA621FULL, 0xBFEDF77403C11A5FULL }, // 3.5
		{ 0x4010000000000000ULL, 0xBFE837B9DDDC1EAEULL, 0xBFE4EAA606DB24C1ULL }, // 4.0
		{ 0x4014000000000000ULL, 0xBFEEAF81F5E09933ULL, 0x3FD22785706B4AD9ULL }, // 5.0
		{ 0x4018000000000000ULL, 0xBFD1E1F18AB0A2C0ULL, 0x3FEEB9B7097822F5ULL }, // 6.0
		{ 0x401921FB54442D18ULL, 0xBCB1A62633145C07ULL, 0x3FF0000000000000ULL }, // 6.283185307179586
		{ 0x401C000000000000ULL, 0x3FE50608C26D0A08ULL, 0x3FE81FF79ED92017ULL }, // 7.0
		{ 0x4024000000000000ULL, 0xBFE1689EF5F34F52ULL, 0xBFEAD9AC890C6B1FULL }, // 10.0
		{ 0x4059000000000000ULL, 0xBFE03425B78C4DB8ULL, 0x3FEB981DBF665FDFULL }, // 100.0
		{ 0x408F400000000000ULL, 0x3FEA75CC150A206BULL, 0x3FE1FF026793F1BBULL }, // 1000.0
		{ 0xBFE6666666666666ULL, 0xBFE49D6E694619B8ULL, 0x3FE87996529F9D93ULL }, // -0.7
		{ 0xC004000000000000ULL, 0xBFE326AF0DCFCAB1ULL, 0xBFE9A2F7EF858B7DULL }, // -2.5
		{ 0xBFF921FB54442D18ULL, 0xBFF0000000000000ULL, 0x3C91A62633145C07ULL }, // -1.5707963267948966
		{ 0xC01199999999999AULL, 0x3FEE7386314528EFULL, 0xBFD3AB577C62C2AAULL }, // -4.4
		{ 0x3FB999999999999AULL, 0x3FB98EAECB8BCB2CULL, 0x3FEFD712F9A817C1ULL }, // 0.1
		{ 0x40F86A0000000000ULL, 0x3FA24DAA9C527E96ULL, 0xBFEFFAC3841B3DA7ULL }, // 100000.0
		{ 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3FF0000000000000ULL }, // 0.0
		{ 0x3FD921FB54442D18ULL, 0x3FD87DE2A6AEA963ULL, 0x3FED906BCF328D46ULL }, // 0.39269908169872414
		{ 0x3FE921FB54442D18ULL, 0x3FE6A09E667F3BCCULL, 0x3FE6A09E667F3BCDULL }, // 0.7853981633974483
		{ 0x3FF2D97C7F3321D2ULL, 0x3FED906BCF328D46ULL, 0x3FD87DE2A6AEA964ULL }, // 1.1780972450961724
		{ 0x3FF921FB54442D18ULL, 0x3FF0000000000000ULL, 0x3C91A62633145C07ULL }, // 1.5707963267948966
		{ 0x3FFF6A7A2955385EULL, 0x3FED906BCF328D46ULL, 0xBFD87DE2A6AEA962ULL }, // 1.9634954084936207
		{ 0x4002D97C7F3321D2ULL, 0x3FE6A09E667F3BCDULL, 0xBFE6A09E667F3BCCULL }, // 2.356194490192345
		{ 0x4005FDBBE9BBA775ULL, 0x3FD87DE2A6AEA965ULL, 0xBFED906BCF328D46ULL }, // 2.748893571891069
		{ 0x400921FB54442D18ULL, 0x3CA1A62633145C07ULL, 0xBFF0000000000000ULL }, // 3.141592653589793
		{ 0x400C463ABECCB2BAULL, 0xBFD87DE2A6AEA959ULL, 0xBFED906BCF328D48ULL }, // 3.534291735288517
		{ 0x400F6A7A2955385EULL, 0xBFE6A09E667F3BCCULL, 0xBFE6A09E667F3BCEULL }, // 3.9269908169872414
		{ 0x4011475CC9EEDF01ULL, 0xBFED906BCF328D47ULL, 0xBFD87DE2A6AEA95EULL }, // 4.319689898685966
		{ 0x4012D97C7F3321D2ULL, 0xBFF0000000000000ULL, 0xBCAA79394C9E8A0AULL }, // 4.71238898038469
		{ 0x40146B9C347764A4ULL, 0xBFED906BCF328D45ULL, 0x3FD87DE2A6AEA967ULL }, // 5.105088062083414
		{ 0x4015FDBBE9BBA775ULL, 0xBFE6A09E667F3BCEULL, 0x3FE6A09E667F3BCBULL }, // 5.497787143782138
		{ 0x40178FDB9EFFEA47ULL, 0xBFD87DE2A6AEA95FULL, 0x3FED906BCF328D47ULL }, // 5.8904862254808625
		{ 0x3F91DF46A2529D39ULL, 0x3F91DF0B2B89DD1EULL, 0x3FEFFEC097F5AF8AULL }, // 0.017453292519943295
		{ 0x3FBF46BB9C109324ULL, 0x3FBF32D44C4F62D3ULL, 0x3FEFC2F025A23E8BULL }, // 0.12217304763960307
		{ 0x3FE0C152382D7365ULL, 0x3FDFFFFFFFFFFFFFULL, 0x3FEBB67AE8584CABULL }, // 0.5235987755982988
		{ 0x3FE921FB54442D18ULL, 0x3FE6A09E667F3BCCULL, 0x3FE6A09E667F3BCDULL }, // 0.7853981633974483
		{ 0x3FF0C152382D7365ULL, 0x3FEBB67AE8584CAAULL, 0x3FE0000000000001ULL }, // 1.0471975511965976
		{ 0x3FF8DA7E39BAE2A4ULL, 0x3FEFFEC097F5AF8AULL, 0x3F91DF0B2B89DCF7ULL }, // 1.5533430342749535
		{ 0x3FF969786ECD778DULL, 0x3FEFFEC097F5AF8AULL, 0xBF91DF0B2B89DD14ULL }, // 1.5882496193148399
		{ 0x4002D97C7F3321D2ULL, 0x3FE6A09E667F3BCDULL, 0xBFE6A09E667F3BCCULL }, // 2.356194490192345
		{ 0x4008FE3CC6FF87DEULL, 0x3F91DF0B2B89DD09ULL, 0xBFEFFEC097F5AF8AULL }, // 3.12413936106985
		{ 0x400945B9E188D252ULL, 0xBF91DF0B2B89DCC2ULL, 0xBFEFFEC097F5AF8AULL }, // 3.159045946109736
		{ 0x4012D97C7F3321D2ULL, 0xBFF0000000000000ULL, 0xBCAA79394C9E8A0AULL }, // 4.71238898038469
		{ 0x4019101C0DA1DA7AULL, 0xBF91DF0B2B89DE2CULL, 0x3FEFFEC097F5AF8AULL }, // 6.265732014659642
	};
	int exact = 0;
	for (const auto& c : cases) {
		const double x = FromBits(c.x);
		const double s = DetMath::Sin(x);
		const double co = DetMath::Cos(x);
		EXPECT_LE(UlpDiff(s, FromBits(c.sin)), 1U) << "sin(" << x << ")";
		EXPECT_LE(UlpDiff(co, FromBits(c.cos)), 1U) << "cos(" << x << ")";
		exact += (Bits(s) == c.sin) + (Bits(co) == c.cos);
	}
	// fdlibm is correctly rounded most of the time (101 of 108 here)
	EXPECT_GE(exact * 10, int(2 * sizeof(cases) / sizeof(cases[0])) * 9);

	// symmetries hold exactly
	for (const auto& c : cases) {
		const double x = FromBits(c.x);
		EXPECT_EQ(Bits(DetMath::Sin(-x)), Bits(-DetMath::Sin(x)));
		EXPECT_EQ(Bits(DetMath::Cos(-x)), Bits(DetMath::Cos(x)));
	}
	EXPECT_TRUE(std::isnan(DetMath::Sin(INFINITY)));
	EXPECT_TRUE(std::isnan(DetMath::Cos(NAN)));
}

TEST(DetMath, Atan2WithinOneUlp)
{
	struct Case {
		double y, x;
		uint64_t atan2; // correctly rounded
	};
	const Case cases[] = {
		{ 1.0, 1.0, 0x3FE921FB54442D18ULL },
		{ -1.0, -1.0, 0xC002D97C7F3321D2ULL },
		{ 1.0, -1.0, 0x4002D97C7F3321D2ULL },
		{ -1.0, 1.0, 0xBFE921FB54442D18ULL },
		{ 0.0, 1.0, 0x0000000000000000ULL },
		{ 0.0, -1.0, 0x400921FB54442D18ULL },
		{ 1.0, 0.0, 0x3FF921FB54442D18ULL },
		{ -1.0, 0.0, 0xBFF921FB54442D18ULL },
		{ 3.0, 4.0, 0x3FE4978FA3269EE1ULL },
		{ 4.0, 3.0, 0x3FEDAC670561BB4FULL },
		{ -5.0, 12.0, 0xBFD94441F8F7260BULL },
		{ 12.0, -5.0, 0x3FFF730BD281F69BULL },
		{ -7.0, 100.0, 0xBFB1E40C8B780FDDULL },
		{ 100.0, -7.0, 0x3FFA403C1CFBAE16ULL },
		{ 1.0, 1000.0, 0x3F50624D77516E15ULL },
		{ -1000.0, -1.0, 0xBFF92613E7A20174ULL },
		{ 250.0, -250.0, 0x4002D97C7F3321D2ULL },
		{ 13.0, 17.0, 0x3FE4E41E9E3C3615ULL },
		{ -300.0, 299.0, 0xBFE92FA86A15B171ULL },
		{ 2.0, 1.0, 0x3FF1B6E192EBBE44ULL },
		{ 1.0, 2.0, 0x3FDDAC670561BB4FULL },
		{ 5.0, 1000000.0, 0x3ED4F8B588E2A8C9ULL },
		{ 37.5, -12.25, 0x3FFE2F3F40149F4AULL },
	};
	for (const auto& c : cases) {
		EXPECT_LE(UlpDiff(DetMath::Atan2(c.y, c.x), FromBits(c.atan2)), 1U) << "atan2(" << c.y << ", " << c.x << ")";
	}
	// multiples of 45° (the only whole-degree angles integer coordinates reach exactly) are
	// correctly rounded, so whole-degree truncation (Projectile::InCone) agrees with any good libm
	EXPECT_EQ(Bits(DetMath::Atan2(5, 5)), 0x3FE921FB54442D18ULL); // pi/4
	EXPECT_EQ(Bits(DetMath::Atan2(7, -7)), 0x4002D97C7F3321D2ULL); // 3pi/4
	EXPECT_EQ(Bits(DetMath::Atan2(-3, -3)), 0xC002D97C7F3321D2ULL); // -3pi/4
	EXPECT_EQ(Bits(DetMath::Atan2(9, 0)), 0x3FF921FB54442D18ULL); // pi/2
	EXPECT_EQ(Bits(DetMath::Atan2(0, -4)), 0x400921FB54442D18ULL); // pi
	EXPECT_EQ(int(DetMath::Atan2(5, 5) * 180 / M_PI), 45);
	EXPECT_EQ(int(DetMath::Atan2(7, -7) * 180 / M_PI), 135);
	EXPECT_EQ(int(DetMath::Atan2(-7, -7) * 180 / M_PI), -135);
	EXPECT_EQ(int(DetMath::Atan2(0, -7) * 180 / M_PI), 180);
}

TEST(DetMath, Feet2Pixels)
{
	// 16 px per foot horizontally, 12 vertically, the ellipse in between (exact values, rounded)
	EXPECT_EQ(Feet2Pixels(1, 0), 16.0f);
	EXPECT_EQ(Feet2Pixels(10, 0), 160.0f);
	EXPECT_LE(UlpDiff(Feet2Pixels(1, float_t(M_PI / 2)), 12.0f), 2U);
	EXPECT_LE(UlpDiff(Feet2Pixels(1, float_t(M_PI / 4)), 13.576450115699341f), 2U);
	EXPECT_LE(UlpDiff(Feet2Pixels(1, 1.0f), 12.848509818037556f), 2U);
	EXPECT_LE(UlpDiff(Feet2Pixels(1, -2.0f), 12.482171583123096f), 2U);
}

// FNV-1a over the exact bits of a sweep of results: a Windows, macOS or wasm build must give the
// same number. If it does not, the platform's compiler or flags change basic floating-point
// arithmetic (FMA contraction, x87 excess precision, fast-math), which the simulation forbids.
// Regenerate only when DetMath's algorithms change on purpose.
TEST(DetMath, DigestIsTheSameEverywhere)
{
	uint64_t hash = 0xcbf29ce484222325ULL;
	const auto mix = [&hash](uint64_t v) {
		for (int i = 0; i < 8; ++i) {
			hash ^= (v >> (8 * i)) & 0xff;
			hash *= 0x100000001b3ULL;
		}
	};
	for (int i = -2000; i <= 2000; ++i) {
		const double x = i * 0.00731 + i * i * 1e-7;
		mix(Bits(DetMath::Sin(x)));
		mix(Bits(DetMath::Cos(x)));
		mix(Bits(DetMath::Atan2(x, 0.5 - x * 0.25)));
		mix(FloatBits(DetMath::Hypotf(float(x), float(i % 37))));
		mix(DetMath::ISqrt(uint64_t(i + 2000) * 1000003ULL));
	}
	for (int dy = -40; dy <= 40; dy += 3) {
		for (int dx = -40; dx <= 40; dx += 3) {
			mix(uint64_t(GetOrient(Point(0, 0), Point(dx, dy))));
			mix(FloatBits(Feet2Pixels(7, AngleFromPoints(Point(dx, dy), Point(0, 0)))));
		}
	}
	EXPECT_EQ(hash, 0x4FABA033090E3A8FULL) << std::hex << "0x" << hash;
}

TEST(DetMath, GetOrientMatchesTheSectors)
{
	// every direction on a circle of radius 1000, checked against the exact sector boundaries
	// (integer arithmetic: the angle to the sector boundary is never within the 0.16°
	// approximation error of pseudoAtan2 here, so the exact answer is the expected one)
	const Point start(2000, 2000);
	for (int deg10 = 0; deg10 < 3600; ++deg10) {
		const int toBoundary = (2 * deg10 + 225) % 450; // in 0.05°
		if (toBoundary < 6 || toBoundary > 444) continue; // within 0.3° of a boundary
		const double a = deg10 * M_PI / 1800;
		const int dx = int(std::lround(1000 * DetMath::Cos(a)));
		const int dy = int(std::lround(1000 * DetMath::Sin(a)));
		// mathematical angle a (y up) -> orientation counted clockwise from E in 22.5° steps
		const int sector = ((deg10 + 112) / 225) % 16;
		const int expected = GetMathyOrientation(static_cast<orient_t>(sector));
		EXPECT_EQ(int(GetOrient(start, Point(start.x + dx, start.y - dy))), expected) << deg10 / 10.0 << "°";
	}
}

}
