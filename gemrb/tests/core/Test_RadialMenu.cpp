// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Radial quick menu geometry and pad selection (pure logic): stick angle to wedge, dead zone, hysteresis,
// pagination, re-arming after a ring change, D-pad stepping.

#include "../../core/Input/RadialMenu.h"

#include <cmath>
#include <gtest/gtest.h>

namespace GemRB {

static Vec2f AtDegrees(float deg, float len = 1.0f)
{
	// clockwise from straight up, screen coordinates (y down)
	float rad = deg * 3.14159265f / 180.0f;
	return Vec2f(std::sin(rad) * len, -std::cos(rad) * len);
}

TEST(RadialMenu, WedgeZeroIsUpAndIndicesGrowClockwise)
{
	EXPECT_EQ(RadialWedgeAt(Vec2f(0, -1), 4, 0.1f), 0); // up
	EXPECT_EQ(RadialWedgeAt(Vec2f(1, 0), 4, 0.1f), 1); // right
	EXPECT_EQ(RadialWedgeAt(Vec2f(0, 1), 4, 0.1f), 2); // down
	EXPECT_EQ(RadialWedgeAt(Vec2f(-1, 0), 4, 0.1f), 3); // left

	for (int count = 1; count <= 12; ++count) {
		for (int i = 0; i < count; ++i) {
			Vec2f dir = RadialWedgeDirection(i, count);
			EXPECT_NEAR(dir.Length(), 1.0f, 1e-5f);
			EXPECT_EQ(RadialWedgeAt(dir, count, 0.1f), i) << i << " of " << count;
		}
	}
}

TEST(RadialMenu, WedgeBordersAndWrap)
{
	// 6 wedges of 60 degrees: wedge 0 spans [-30, 30)
	EXPECT_EQ(RadialWedgeAt(AtDegrees(29), 6, 0.1f), 0);
	EXPECT_EQ(RadialWedgeAt(AtDegrees(31), 6, 0.1f), 1);
	EXPECT_EQ(RadialWedgeAt(AtDegrees(-29), 6, 0.1f), 0);
	EXPECT_EQ(RadialWedgeAt(AtDegrees(-31), 6, 0.1f), 5);
	EXPECT_EQ(RadialWedgeAt(AtDegrees(359), 6, 0.1f), 0);
	EXPECT_EQ(RadialWedgeAt(AtDegrees(181), 6, 0.1f), 3);
	// a single wedge takes every direction
	EXPECT_EQ(RadialWedgeAt(AtDegrees(200), 1, 0.1f), 0);
}

TEST(RadialMenu, DeadZoneAndEmptyRing)
{
	EXPECT_EQ(RadialWedgeAt(Vec2f(0, 0), 8, 0.0f), -1);
	EXPECT_EQ(RadialWedgeAt(AtDegrees(90, 0.3f), 8, 0.5f), -1);
	EXPECT_EQ(RadialWedgeAt(AtDegrees(90, 0.6f), 8, 0.5f), 2);
	EXPECT_EQ(RadialWedgeAt(AtDegrees(90), 0, 0.1f), -1);
	// not normalised: pointer offsets in pixels work too
	EXPECT_EQ(RadialWedgeAt(Vec2f(-80, 0), 8, 20.0f), 6);
}

TEST(RadialMenu, HysteresisKeepsTheCurrentWedgeNearItsBorder)
{
	// 8 wedges of 45 degrees, wedge 1 spans [22.5, 67.5)
	EXPECT_EQ(RadialWedgeAt(AtDegrees(70), 8, 0.1f), 2);
	EXPECT_EQ(RadialWedgeAt(AtDegrees(70), 8, 0.1f, 1, 6.0f), 1);
	EXPECT_EQ(RadialWedgeAt(AtDegrees(75), 8, 0.1f, 1, 6.0f), 2);
	EXPECT_EQ(RadialWedgeAt(AtDegrees(18), 8, 0.1f, 1, 6.0f), 1);
	EXPECT_EQ(RadialWedgeAt(AtDegrees(15), 8, 0.1f, 1, 6.0f), 0);
	// across the wrap: wedge 0 kept a little past -22.5
	EXPECT_EQ(RadialWedgeAt(AtDegrees(-25), 8, 0.1f, 0, 6.0f), 0);
	EXPECT_EQ(RadialWedgeAt(AtDegrees(-25), 8, 0.1f, 7, 6.0f), 7);
	// an out-of-range current wedge is ignored
	EXPECT_EQ(RadialWedgeAt(AtDegrees(70), 8, 0.1f, 9, 6.0f), 2);
}

TEST(RadialMenu, PaginationFitsOnOnePage)
{
	RadialPage p = RadialPaginate(8, 0);
	EXPECT_EQ(p.pages, 1);
	EXPECT_EQ(p.first, 0);
	EXPECT_EQ(p.count, 8);
	EXPECT_FALSE(p.more);
	EXPECT_EQ(p.Wedges(), 8);

	p = RadialPaginate(0, 3);
	EXPECT_EQ(p.pages, 1);
	EXPECT_EQ(p.page, 0);
	EXPECT_EQ(p.count, 0);
	EXPECT_EQ(p.Wedges(), 0);
}

TEST(RadialMenu, PaginationAddsAMoreWedge)
{
	// 9 entries in rings of 8: 7 + "more", then 2 + "more"
	RadialPage p = RadialPaginate(9, 0);
	EXPECT_EQ(p.pages, 2);
	EXPECT_EQ(p.first, 0);
	EXPECT_EQ(p.count, 7);
	EXPECT_TRUE(p.more);
	EXPECT_EQ(p.Wedges(), 8);

	p = RadialPaginate(9, 1);
	EXPECT_EQ(p.first, 7);
	EXPECT_EQ(p.count, 2);
	EXPECT_EQ(p.Wedges(), 3);

	// pages wrap both ways
	EXPECT_EQ(RadialPaginate(9, 2).page, 0);
	EXPECT_EQ(RadialPaginate(9, -1).page, 1);

	// every entry appears exactly once over all pages
	for (int total = 0; total < 40; ++total) {
		int seen = 0;
		RadialPage first = RadialPaginate(total, 0, 6);
		for (int page = 0; page < first.pages; ++page) {
			RadialPage q = RadialPaginate(total, page, 6);
			EXPECT_EQ(q.first, seen) << total;
			EXPECT_LE(q.Wedges(), 6);
			EXPECT_GE(q.count, 1 - (total == 0));
			seen += q.count;
		}
		EXPECT_EQ(seen, total);
	}
	// a degenerate page size still makes progress
	EXPECT_EQ(RadialPaginate(5, 0, 0).count, 1);
}

TEST(RadialMenu, SelectorFollowsTheStickAndKeepsTheHighlight)
{
	RadialSelector sel;
	sel.SetCount(6);
	EXPECT_TRUE(sel.IsOpen());
	EXPECT_EQ(sel.Selected(), -1);

	EXPECT_FALSE(sel.Update(Vec2f())); // centred: arms
	EXPECT_FALSE(sel.Update(AtDegrees(60, 0.3f))) << "below the select threshold";
	EXPECT_TRUE(sel.Update(AtDegrees(60)));
	EXPECT_EQ(sel.Selected(), 1);
	EXPECT_FALSE(sel.Update(AtDegrees(62))) << "same wedge";
	EXPECT_TRUE(sel.Update(AtDegrees(180)));
	EXPECT_EQ(sel.Selected(), 3);

	// springing back to the centre keeps the highlight, so releasing the menu button picks it
	EXPECT_FALSE(sel.Update(AtDegrees(180, 0.1f)));
	EXPECT_FALSE(sel.Update(Vec2f()));
	EXPECT_EQ(sel.Selected(), 3);
}

TEST(RadialMenu, SelectorReArmsAfterARingChange)
{
	RadialSelector sel;
	sel.SetCount(4);
	sel.Update(Vec2f());
	ASSERT_TRUE(sel.Update(AtDegrees(90)));
	ASSERT_EQ(sel.Selected(), 1);

	// a new ring while the stick is still held: nothing until it has been centred once
	sel.SetCount(8);
	EXPECT_EQ(sel.Selected(), -1);
	EXPECT_FALSE(sel.Update(AtDegrees(90)));
	EXPECT_EQ(sel.Selected(), -1);
	EXPECT_FALSE(sel.Update(Vec2f(0.1f, 0)));
	EXPECT_TRUE(sel.Update(AtDegrees(90)));
	EXPECT_EQ(sel.Selected(), 2);

	sel.SetCount(0);
	EXPECT_FALSE(sel.IsOpen());
	EXPECT_FALSE(sel.Update(AtDegrees(90)));
	EXPECT_FALSE(sel.Step(1));
}

TEST(RadialMenu, SelectorStepsWithWrap)
{
	RadialSelector sel;
	sel.SetCount(3);
	EXPECT_TRUE(sel.Step(1));
	EXPECT_EQ(sel.Selected(), 0);
	EXPECT_TRUE(sel.Step(1));
	EXPECT_TRUE(sel.Step(1));
	EXPECT_EQ(sel.Selected(), 2);
	EXPECT_TRUE(sel.Step(1));
	EXPECT_EQ(sel.Selected(), 0);
	EXPECT_TRUE(sel.Step(-1));
	EXPECT_EQ(sel.Selected(), 2);

	sel.SetCount(5);
	EXPECT_TRUE(sel.Step(-1));
	EXPECT_EQ(sel.Selected(), 4) << "stepping back from nothing starts at the last wedge";

	sel.SetSelected(1);
	EXPECT_EQ(sel.Selected(), 1);
	sel.SetSelected(7);
	EXPECT_EQ(sel.Selected(), -1);

	RadialSelector single;
	single.SetCount(1);
	EXPECT_TRUE(single.Step(1));
	EXPECT_FALSE(single.Step(1)) << "one wedge: nothing to move to";
}

}
