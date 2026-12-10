// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Sin, Cos and Atan2 follow fdlibm (k_sin.c, k_cos.c, e_rem_pio2.c, s_atan.c, e_atan2.c):
// ====================================================
// Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.
//
// Developed at SunSoft, a Sun Microsystems, Inc. business.
// Permission to use, copy, modify, and distribute this
// software is freely granted, provided that this notice
// is preserved.
// ====================================================

#include "DetMath.h"

#include <cstring>

// no fused multiply-add, whatever the command line says (GCC follows -ffp-contract=off only)
#if defined(__clang__)
	#pragma STDC FP_CONTRACT OFF
#elif defined(_MSC_VER)
	#pragma fp_contract(off)
#endif

namespace GemRB {
namespace DetMath {

	uint32_t ISqrt(uint64_t n)
	{
		// IEEE sqrt is correctly rounded, so this is within one of the answer (double(n) may round
		// for n >= 2^53); the integer corrections below make it exact on any platform
		uint64_t s = static_cast<uint64_t>(std::sqrt(static_cast<double>(n)));
		if (s > 0xFFFFFFFFu) s = 0xFFFFFFFFu;
		while (s * s > n) --s;
		while (s < 0xFFFFFFFFu && (s + 1) * (s + 1) <= n) ++s;
		return static_cast<uint32_t>(s);
	}

	int FloorLog2(uint32_t n)
	{
		int bit = -1;
		while (n) {
			n >>= 1;
			++bit;
		}
		return bit;
	}

	namespace {

		uint64_t Bits(double x)
		{
			uint64_t u;
			std::memcpy(&u, &x, sizeof(u));
			return u;
		}

		double FromBits(uint64_t u)
		{
			double x;
			std::memcpy(&x, &u, sizeof(x));
			return x;
		}

		// high word without the sign: the exponent and the top 20 mantissa bits, as fdlibm's `ix`
		uint32_t HighAbs(double x)
		{
			return static_cast<uint32_t>(Bits(x) >> 32) & 0x7fffffffu;
		}

		// sin on [-pi/4, pi/4]; y is the tail of x, iy says whether it is non-zero
		double KernelSin(double x, double y, bool iy)
		{
			constexpr double half = 5.00000000000000000000e-01;
			constexpr double S1 = -1.66666666666666324348e-01; // 0xBFC55555, 0x55555549
			constexpr double S2 = 8.33333333332248946124e-03; // 0x3F811111, 0x1110F8A6
			constexpr double S3 = -1.98412698298579493134e-04; // 0xBF2A01A0, 0x19C161D5
			constexpr double S4 = 2.75573137070700676789e-06; // 0x3EC71DE3, 0x57B1FE7D
			constexpr double S5 = -2.50507602534068634195e-08; // 0xBE5AE5E6, 0x8A2B9CEB
			constexpr double S6 = 1.58969099521155010221e-10; // 0x3DE5D93A, 0x5ACFD57C

			const double z = x * x;
			const double w = z * z;
			const double r = S2 + z * (S3 + z * S4) + z * w * (S5 + z * S6);
			const double v = z * x;
			if (!iy) return x + v * (S1 + z * r);
			return x - ((z * (half * y - v * r) - y) - v * S1);
		}

		// cos on [-pi/4, pi/4]; y is the tail of x
		double KernelCos(double x, double y)
		{
			constexpr double one = 1.0;
			constexpr double C1 = 4.16666666666666019037e-02; // 0x3FA55555, 0x5555554C
			constexpr double C2 = -1.38888888888741095749e-03; // 0xBF56C16C, 0x16C15177
			constexpr double C3 = 2.48015872894767294178e-05; // 0x3EFA01A0, 0x19CB1590
			constexpr double C4 = -2.75573143513906633035e-07; // 0xBE927E4F, 0x809C52AD
			constexpr double C5 = 2.08757232129817482790e-09; // 0x3E21EE9E, 0xBDB4B1C4
			constexpr double C6 = -1.13596475577881948265e-11; // 0xBDA8FAE9, 0xBE8838D4

			const double z = x * x;
			double w = z * z;
			const double r = z * (C1 + z * (C2 + z * C3)) + w * w * (C4 + z * (C5 + z * C6));
			const double hz = 0.5 * z;
			w = one - hz;
			return w + (((one - w) - hz) + (z * r - x * y));
		}

		// x = n * pi/2 + (y0 + y1), |y0 + y1| <= pi/4 (fdlibm's medium-size reduction, three steps of
		// pi/2 split into 33-bit pieces, so each product with n is exact for |n| < 2^20)
		int ReducePio2(double x, double& y0, double& y1)
		{
			constexpr double invpio2 = 6.36619772367581382433e-01; // 0x3FE45F30, 0x6DC9C883
			const double pio2_1 = FromBits(0x3FF921FB54400000ull); // first 33 bits of pi/2
			const double pio2_2 = FromBits(0x3DD0B4611A600000ull); // second 33 bits
			const double pio2_2t = FromBits(0x3BA3198A2E037073ull); // pi/2 - (pio2_1 + pio2_2)
			const double pio2_3 = FromBits(0x3BA3198A2E000000ull); // third 33 bits
			const double pio2_3t = FromBits(0x397B839A252049C1ull); // pi/2 - (pio2_1 + pio2_2 + pio2_3)

			// round to nearest, halves away from zero; no rounding-mode-dependent library call
			const double t0 = x * invpio2;
			const int64_t n = static_cast<int64_t>(t0 < 0 ? t0 - 0.5 : t0 + 0.5);
			const double fn = static_cast<double>(n);

			double r = x - fn * pio2_1;
			// second and third steps unconditionally: fdlibm takes them only when cancellation lost
			// bits, but they never hurt and the code stays branch-free
			double t = r;
			double w = fn * pio2_2;
			r = t - w;
			w = fn * pio2_2t - ((t - r) - w);
			t = r;
			w = fn * pio2_3;
			r = t - w;
			w = fn * pio2_3t - ((t - r) - w);
			y0 = r - w;
			y1 = (r - y0) - w;
			return static_cast<int>(n & 3);
		}

		double AtanImpl(double x)
		{
			constexpr double atanhi[] = {
				4.63647609000806093515e-01, // atan(0.5)hi 0x3FDDAC67, 0x0561BB4F
				7.85398163397448278999e-01, // atan(1.0)hi 0x3FE921FB, 0x54442D18
				9.82793723247329054082e-01, // atan(1.5)hi 0x3FEF730B, 0xD281F69B
				1.57079632679489655800e+00, // atan(inf)hi 0x3FF921FB, 0x54442D18
			};
			constexpr double atanlo[] = {
				2.26987774529616870924e-17, // atan(0.5)lo 0x3C7A2B7F, 0x222F65E2
				3.06161699786838301793e-17, // atan(1.0)lo 0x3C81A626, 0x33145C07
				1.39033110312309984516e-17, // atan(1.5)lo 0x3C700788, 0x7AF0CBBD
				6.12323399573676603587e-17, // atan(inf)lo 0x3C91A626, 0x33145C07
			};
			constexpr double aT[] = {
				3.33333333333329318027e-01, // 0x3FD55555, 0x5555550D
				-1.99999999998764832476e-01, // 0xBFC99999, 0x9998EBC4
				1.42857142725034663711e-01, // 0x3FC24924, 0x920083FF
				-1.11111104054623557880e-01, // 0xBFBC71C6, 0xFE231671
				9.09088713343650656196e-02, // 0x3FB745CD, 0xC54C206E
				-7.69187620504482999495e-02, // 0xBFB3B0F2, 0xAF749A6D
				6.66107313738753120669e-02, // 0x3FB10D66, 0xA0D03D51
				-5.83357013379057348645e-02, // 0xBFADDE2D, 0x52DEFD9A
				4.97687799461593236017e-02, // 0x3FA97B4B, 0x24760DEB
				-3.65315727442169155270e-02, // 0xBFA2B444, 0x2C6A6C2F
				1.62858201153657823623e-02, // 0x3F90AD3A, 0xE322DA11
			};

			const bool negative = std::signbit(x);
			const uint32_t ix = HighAbs(x);
			if (ix >= 0x44100000) { // |x| >= 2^66, inf or NaN
				if (x != x) return x;
				return negative ? -atanhi[3] - atanlo[3] : atanhi[3] + atanlo[3];
			}
			int id;
			if (ix < 0x3fdc0000) { // |x| < 0.4375
				if (ix < 0x3e400000) return x; // |x| < 2^-27
				id = -1;
			} else {
				x = std::fabs(x);
				if (ix < 0x3ff30000) { // |x| < 1.1875
					if (ix < 0x3fe60000) { // 7/16 <= |x| < 11/16
						id = 0;
						x = (2.0 * x - 1.0) / (2.0 + x);
					} else { // 11/16 <= |x| < 19/16
						id = 1;
						x = (x - 1.0) / (x + 1.0);
					}
				} else if (ix < 0x40038000) { // |x| < 2.4375
					id = 2;
					x = (x - 1.5) / (1.0 + 1.5 * x);
				} else { // 2.4375 <= |x| < 2^66
					id = 3;
					x = -1.0 / x;
				}
			}
			const double z = x * x;
			const double w = z * z;
			const double s1 = z * (aT[0] + w * (aT[2] + w * (aT[4] + w * (aT[6] + w * (aT[8] + w * aT[10])))));
			const double s2 = w * (aT[1] + w * (aT[3] + w * (aT[5] + w * (aT[7] + w * aT[9]))));
			if (id < 0) return x - x * (s1 + s2);
			const double result = atanhi[id] - ((x * (s1 + s2) - atanlo[id]) - x);
			return negative ? -result : result;
		}

	}

	double Sin(double x)
	{
		const uint32_t ix = HighAbs(x);
		if (ix <= 0x3fe921fb) { // |x| ~<= pi/4
			if (ix < 0x3e500000) return x; // |x| < 2^-26
			return KernelSin(x, 0.0, false);
		}
		if (ix >= 0x7ff00000) return x - x; // inf or NaN
		double y0;
		double y1;
		switch (ReducePio2(x, y0, y1)) {
			case 0:
				return KernelSin(y0, y1, true);
			case 1:
				return KernelCos(y0, y1);
			case 2:
				return -KernelSin(y0, y1, true);
			default:
				return -KernelCos(y0, y1);
		}
	}

	double Cos(double x)
	{
		const uint32_t ix = HighAbs(x);
		if (ix <= 0x3fe921fb) { // |x| ~<= pi/4
			if (ix < 0x3e46a09e) return 1.0; // |x| < 2^-27 * sqrt(2)
			return KernelCos(x, 0.0);
		}
		if (ix >= 0x7ff00000) return x - x; // inf or NaN
		double y0;
		double y1;
		switch (ReducePio2(x, y0, y1)) {
			case 0:
				return KernelCos(y0, y1);
			case 1:
				return -KernelSin(y0, y1, true);
			case 2:
				return -KernelCos(y0, y1);
			default:
				return KernelSin(y0, y1, true);
		}
	}

	double Atan2(double y, double x)
	{
		constexpr double pi = 3.1415926535897931160E+00; // 0x400921FB, 0x54442D18
		constexpr double pi_o_2 = 1.5707963267948965580E+00; // 0x3FF921FB, 0x54442D18
		constexpr double pi_o_4 = 7.8539816339744827900E-01; // 0x3FE921FB, 0x54442D18
		constexpr double pi_lo = 1.2246467991473531772E-16; // 0x3CA1A626, 0x33145C07

		if (x != x || y != y) return x + y;
		if (x == 1.0) return AtanImpl(y);

		const bool yNegative = std::signbit(y);
		const bool xNegative = std::signbit(x);
		const int m = (yNegative ? 1 : 0) | (xNegative ? 2 : 0);

		if (y == 0) {
			switch (m) {
				case 0:
				case 1:
					return y; // atan(+-0, +anything) = +-0
				case 2:
					return pi; // atan(+0, -anything) = pi
				default:
					return -pi; // atan(-0, -anything) = -pi
			}
		}
		if (x == 0) return yNegative ? -pi_o_2 : pi_o_2;

		const uint32_t ix = HighAbs(x);
		const uint32_t iy = HighAbs(y);
		if (ix == 0x7ff00000) { // x is inf
			if (iy == 0x7ff00000) {
				switch (m) {
					case 0:
						return pi_o_4;
					case 1:
						return -pi_o_4;
					case 2:
						return 3.0 * pi_o_4;
					default:
						return -3.0 * pi_o_4;
				}
			}
			switch (m) {
				case 0:
					return 0.0;
				case 1:
					return -0.0;
				case 2:
					return pi;
				default:
					return -pi;
			}
		}
		if (iy == 0x7ff00000) return yNegative ? -pi_o_2 : pi_o_2;

		// compute y/x
		const int k = (static_cast<int>(iy) - static_cast<int>(ix)) >> 20;
		double z;
		if (k > 60) { // |y/x| > 2^60
			z = pi_o_2 + 0.5 * pi_lo;
		} else if (xNegative && k < -60) { // |y|/x < -2^60
			z = 0.0;
		} else {
			z = AtanImpl(std::fabs(y / x));
		}
		switch (m) {
			case 0:
				return z; // atan(+, +)
			case 1:
				return -z; // atan(-, +)
			case 2:
				return pi - (z - pi_lo); // atan(+, -)
			default:
				return (z - pi_lo) - pi; // atan(-, -)
		}
	}

}
}
