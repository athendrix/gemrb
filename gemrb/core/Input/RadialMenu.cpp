// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Input/RadialMenu.h"

#include <algorithm>
#include <cmath>

namespace GemRB {

static constexpr float Pi = 3.14159265358979323846f;

// clockwise angle from straight up, in degrees [0, 360), screen coordinates (y down)
static float AngleFromUp(Vec2f v)
{
	float deg = std::atan2(v.x, -v.y) * 180.0f / Pi;
	if (deg < 0) deg += 360.0f;
	if (deg >= 360.0f) deg -= 360.0f;
	return deg;
}

// absolute angular distance in degrees, [0, 180]
static float AngleDistance(float a, float b)
{
	float d = std::fmod(std::fabs(a - b), 360.0f);
	return d > 180.0f ? 360.0f - d : d;
}

Vec2f RadialWedgeDirection(int index, int count)
{
	if (count <= 0) return Vec2f(0, -1);
	float rad = static_cast<float>(index) * 2.0f * Pi / static_cast<float>(count);
	return Vec2f(std::sin(rad), -std::cos(rad));
}

int RadialWedgeAt(Vec2f stick, int count, float minLength, int current, float hysteresis)
{
	if (count <= 0) return -1;
	float len = stick.Length();
	if (len <= 0 || len < minLength) return -1;
	if (count == 1) return 0;

	float width = 360.0f / static_cast<float>(count);
	float angle = AngleFromUp(stick);
	if (current >= 0 && current < count) {
		float centre = width * static_cast<float>(current);
		if (AngleDistance(angle, centre) <= width / 2.0f + std::max(hysteresis, 0.0f)) {
			return current;
		}
	}
	int index = static_cast<int>(std::floor((angle + width / 2.0f) / width));
	return index % count;
}

RadialPage RadialPaginate(int total, int page, int perPage)
{
	RadialPage result;
	perPage = std::max(perPage, 2);
	total = std::max(total, 0);
	if (total <= perPage) {
		result.count = total;
		return result;
	}

	int perPageEntries = perPage - 1;
	result.pages = (total + perPageEntries - 1) / perPageEntries;
	result.page = ((page % result.pages) + result.pages) % result.pages;
	result.first = result.page * perPageEntries;
	result.count = std::min(perPageEntries, total - result.first);
	result.more = true;
	return result;
}

void RadialSelector::SetCount(int n)
{
	count = std::max(n, 0);
	selected = -1;
	armed = false;
}

void RadialSelector::SetSelected(int index)
{
	selected = (index >= 0 && index < count) ? index : -1;
}

bool RadialSelector::Update(Vec2f stick)
{
	if (count <= 0) return false;
	float len = stick.Length();
	if (len < params.releaseLength) {
		armed = true;
		return false;
	}
	if (!armed || len < params.selectLength) return false;

	int pick = RadialWedgeAt(stick, count, params.selectLength, selected, params.hysteresis);
	if (pick < 0 || pick == selected) return false;
	selected = pick;
	return true;
}

bool RadialSelector::Step(int delta)
{
	if (count <= 0 || delta == 0) return false;
	int next;
	if (selected < 0) {
		next = delta > 0 ? 0 : count - 1;
	} else {
		next = ((selected + delta) % count + count) % count;
	}
	if (next == selected) return false;
	selected = next;
	return true;
}

}
