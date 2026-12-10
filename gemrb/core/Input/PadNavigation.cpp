// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Input/PadNavigation.h"

#include <algorithm>
#include <cmath>

namespace GemRB {

float Vec2f::Length() const
{
	return std::sqrt(x * x + y * y);
}

Vec2f NormalizeStick(int16_t rawX, int16_t rawY, float deadZone)
{
	Vec2f v(std::max(-1.0f, rawX / 32767.0f), std::max(-1.0f, rawY / 32767.0f));
	float mag = v.Length();
	deadZone = std::min(std::max(deadZone, 0.0f), 0.95f);
	if (mag <= deadZone) {
		return {};
	}
	float scaled = std::min(1.0f, (mag - deadZone) / (1.0f - deadZone));
	return v * (scaled / mag);
}

int VirtualCursor::TargetUnderCursor(const std::vector<SnapTarget>& targets) const
{
	int best = -1;
	float bestDist = 0;
	for (size_t i = 0; i < targets.size(); ++i) {
		float dist = (targets[i].pos - pos).Length();
		float radius = std::max(targets[i].radius, params.snapRadius);
		if (dist <= radius && (best < 0 || dist < bestDist)) {
			best = static_cast<int>(i);
			bestDist = dist;
		}
	}
	return best;
}

bool VirtualCursor::Update(Vec2f stick, float dt, const std::vector<SnapTarget>& targets, Vec2f bounds)
{
	if (dt <= 0) return false;
	dt = std::min(dt, 0.1f); // don't jump across the screen after a hitch

	const Vec2f old = pos;
	const int nearIdx = TargetUnderCursor(targets);
	const float mag = stick.Length();

	if (mag > 0) {
		if (mag >= params.accelThreshold) {
			fullDeflectionTime += dt;
		} else {
			fullDeflectionTime = 0;
		}
		float ramp = params.accelTime > 0 ? std::min(1.0f, fullDeflectionTime / params.accelTime) : 1.0f;
		float accel = 1.0f + (params.accelMax - 1.0f) * ramp;
		float speed = params.maxSpeed * std::pow(mag, params.curve) * accel;
		if (nearIdx >= 0) {
			speed *= params.slowdown;
		}
		pos = pos + stick * (speed * dt / mag);
	} else {
		fullDeflectionTime = 0;
		if (nearIdx >= 0) {
			Vec2f delta = targets[nearIdx].pos - pos;
			if (delta.Length() < 0.5f) {
				pos = targets[nearIdx].pos;
			} else {
				float t = 1.0f - std::exp(-params.settleRate * dt);
				pos = pos + delta * t;
			}
		}
	}

	pos.x = std::min(std::max(pos.x, 0.0f), std::max(bounds.x - 1, 0.0f));
	pos.y = std::min(std::max(pos.y, 0.0f), std::max(bounds.y - 1, 0.0f));
	return pos.x != old.x || pos.y != old.y;
}

int PickInDirection(Vec2f from, NavDirection dir, const std::vector<Vec2f>& candidates, bool wrap, float minStep)
{
	Vec2f axis;
	switch (dir) {
		case NavDirection::Up:
			axis = Vec2f(0, -1);
			break;
		case NavDirection::Down:
			axis = Vec2f(0, 1);
			break;
		case NavDirection::Left:
			axis = Vec2f(-1, 0);
			break;
		case NavDirection::Right:
			axis = Vec2f(1, 0);
			break;
	}

	int ahead = -1;
	float aheadScore = 0;
	int behind = -1;
	float behindScore = 0;
	for (size_t i = 0; i < candidates.size(); ++i) {
		Vec2f d = candidates[i] - from;
		float along = d.x * axis.x + d.y * axis.y;
		float perp = std::abs(d.x * axis.y - d.y * axis.x);
		float score = along + 2.0f * perp;
		if (along >= minStep) {
			if (ahead < 0 || score < aheadScore) {
				ahead = static_cast<int>(i);
				aheadScore = score;
			}
		} else if (along <= -minStep) {
			if (behind < 0 || score < behindScore) {
				behind = static_cast<int>(i);
				behindScore = score;
			}
		}
	}
	if (ahead >= 0) return ahead;
	return wrap ? behind : -1;
}

int CycleParty(const std::vector<bool>& selectable, const std::vector<bool>& selected, int dir)
{
	const int n = static_cast<int>(selectable.size());
	auto isSelected = [&](int i) { return i < static_cast<int>(selected.size()) && selected[i]; };

	int count = 0;
	int only = -1;
	for (int i = 0; i < n; ++i) {
		if (isSelected(i)) {
			++count;
			only = i;
		}
	}

	const int step = dir < 0 ? -1 : 1;
	if (count == 1) {
		for (int k = 1; k <= n; ++k) {
			int i = ((only + step * k) % n + n) % n;
			if (selectable[i]) return i;
		}
		return -1;
	}

	// several or none selected: narrow down to the first/last selected, else the first/last selectable
	int start = step > 0 ? 0 : n - 1;
	for (int i = start; i >= 0 && i < n; i += step) {
		if (selectable[i] && isSelected(i)) return i;
	}
	for (int i = start; i >= 0 && i < n; i += step) {
		if (selectable[i]) return i;
	}
	return -1;
}

}
