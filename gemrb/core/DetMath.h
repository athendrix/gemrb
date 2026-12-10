// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

/**
 * Deterministic math for the simulation.
 *
 * The simulation must give bit-identical results on every platform and C/C++ runtime (glibc,
 * MSVC CRT, MinGW, a WebAssembly libm), so that peers in lockstep agree. IEEE-754 basic operations
 * (+ - * /, sqrt) are correctly rounded, hence identical everywhere for the same operation order,
 * as long as the compiler neither contracts a*b+c into a fused multiply-add nor keeps excess
 * precision (x87): the build passes -ffp-contract=off (GCC/Clang) and /fp:precise (MSVC) and
 * never -ffast-math, and the checks below refuse anything else. The transcendental libm functions
 * (sin, cos, atan2, hypot, pow, exp, log, acos ...) are *not* correctly rounded and differ between
 * libraries in the last bit, so simulation code uses the functions here instead; presentation code
 * (drawing, audio, GUI, input) may keep using libm.
 *
 * Sin, Cos and Atan2 are fdlibm's algorithms (Sun Microsystems, freely redistributable, the base
 * of FreeBSD's and musl's libm), written with basic operations only. They are accurate to < 1 ulp
 * over the whole double range; the argument reduction is the "medium" Cody-Waite one, exact for
 * |x| < 2^20 * pi/2 (the simulation only passes angles within a few turns), still deterministic
 * but less accurate beyond.
 */

#ifndef DETMATH_H
#define DETMATH_H

#include "exports.h"

#include <cfloat>
#include <cmath>
#include <cstdint>

#if defined(__FAST_MATH__) && !defined(VITA)
	#error "-ffast-math breaks the simulation's determinism; build the simulation without it"
#endif
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0 && !defined(VITA)
	#error "the simulation needs float/double evaluated in their own precision (SSE2, not x87)"
#endif

namespace GemRB {
namespace DetMath {

	/** floor(sqrt(n)), exact for every n (no floating point in the result). */
	GEM_EXPORT uint32_t ISqrt(uint64_t n);

	/** floor(sqrt(dx² + dy²)): the integer Euclidean distance, equal to (unsigned) std::hypot(dx, dy). */
	inline uint32_t IDistance(int64_t dx, int64_t dy)
	{
		return ISqrt(uint64_t(dx * dx) + uint64_t(dy * dy));
	}

	/** floor(log2(n)) for n > 0, -1 for 0 (std::log2(0) is -inf, whose int conversion is undefined). */
	GEM_EXPORT int FloorLog2(uint32_t n);

	/**
 * hypotf(x, y) for floats as sqrt(x² + y²) in double: the products are exact in double, the sum
 * and the sqrt are rounded once each, then the result once to float. This is what glibc's hypotf
 * does for finite arguments; other libms may differ in the last bit, this does not.
 */
	inline float Hypotf(float x, float y)
	{
		const double dx = x;
		const double dy = y;
		return static_cast<float>(std::sqrt(dx * dx + dy * dy));
	}

	/** sin(x), cos(x) and atan2(y, x) in double, < 1 ulp from the exact value, identical everywhere. */
	GEM_EXPORT double Sin(double x);
	GEM_EXPORT double Cos(double x);
	GEM_EXPORT double Atan2(double y, double x);

	/** Float overloads, rounding the double result (what std::sin(float) & co. return, up to the last bit). */
	inline float Sin(float x)
	{
		return static_cast<float>(Sin(static_cast<double>(x)));
	}
	inline float Cos(float x)
	{
		return static_cast<float>(Cos(static_cast<double>(x)));
	}

}
}

#endif
