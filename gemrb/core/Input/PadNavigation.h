// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Controller mode math: stick normalisation, the virtual cursor (acceleration, slowdown and settling near
// interactive objects), directional picking (D-pad target cycling / GUI focus) and party cycling.
// Presentation-side only: floats are fine here, none of this feeds the simulation. Pure logic, unit tested.

#ifndef PADNAVIGATION_H
#define PADNAVIGATION_H

#include "exports.h"

#include <cstdint>
#include <vector>

namespace GemRB {

struct GEM_EXPORT Vec2f {
	float x = 0;
	float y = 0;

	Vec2f() = default;
	Vec2f(float x_, float y_)
		: x(x_), y(y_) {}

	float Length() const;
	Vec2f operator+(const Vec2f& o) const { return { x + o.x, y + o.y }; }
	Vec2f operator-(const Vec2f& o) const { return { x - o.x, y - o.y }; }
	Vec2f operator*(float f) const { return { x * f, y * f }; }
};

/**
 * Converts raw SDL axis values (-32768..32767) to a vector of length <= 1 with a radial dead zone
 * (deadZone is a fraction of full deflection); the remaining range is rescaled to start at 0.
 */
GEM_EXPORT Vec2f NormalizeStick(int16_t rawX, int16_t rawY, float deadZone);

struct GEM_EXPORT CursorParams {
	float maxSpeed = 900.0f; // px per second at full deflection, before acceleration
	float curve = 2.0f; // response exponent: small deflections move slowly for precision
	float accelMax = 2.0f; // speed multiplier reached after holding (nearly) full deflection
	float accelTime = 0.6f; // seconds to reach accelMax
	float accelThreshold = 0.9f; // deflection counted as "full"
	float snapRadius = 36.0f; // px: inside this distance of a target the cursor slows down and settles
	float slowdown = 0.4f; // speed multiplier while inside a snap radius
	float settleRate = 14.0f; // 1/s: how fast a released cursor is pulled to the target centre
};

struct GEM_EXPORT SnapTarget {
	Vec2f pos; // screen position of the object's centre
	float radius = 0; // object half-size; the effective snap radius is max(this, CursorParams::snapRadius)
};

class GEM_EXPORT VirtualCursor {
public:
	CursorParams params;

	void SetPosition(Vec2f p) { pos = p; }
	Vec2f Position() const { return pos; }

	/**
	 * Advances the cursor by dt seconds with the (normalised) stick vector, keeping it inside
	 * [0, bounds.x) x [0, bounds.y). Returns true if the position changed.
	 */
	bool Update(Vec2f stick, float dt, const std::vector<SnapTarget>& targets, Vec2f bounds);
	/** Index of the target whose snap radius contains the cursor (the nearest one), or -1. */
	int TargetUnderCursor(const std::vector<SnapTarget>& targets) const;

private:
	Vec2f pos;
	float fullDeflectionTime = 0;
};

enum class NavDirection : uint8_t { Up,
				    Down,
				    Left,
				    Right };

/**
 * Picks the candidate the D-pad should move to from `from` in direction `dir`: the one with the lowest
 * distance-along-direction + 2 * perpendicular-distance among those at least minStep ahead.
 * If none is ahead and wrap is set, wraps around to the farthest candidate behind (same scoring).
 * Returns the index or -1.
 */
GEM_EXPORT int PickInDirection(Vec2f from, NavDirection dir, const std::vector<Vec2f>& candidates, bool wrap = true, float minStep = 4.0f);

/**
 * Which party slot RB/LB (dir +1/-1) should select alone next.
 * With exactly one member selected, steps from it, wrapping and skipping unselectable slots.
 * Otherwise picks the first (dir > 0) or last (dir < 0) selected member, or the first/last selectable one.
 * Returns -1 if nothing is selectable.
 */
GEM_EXPORT int CycleParty(const std::vector<bool>& selectable, const std::vector<bool>& selected, int dir);

}

#endif
