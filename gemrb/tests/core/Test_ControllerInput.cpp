// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Pure controller-mode logic: bindings, seat mapping, stick and cursor math, directional picking, party cycling.

#include "../../core/Input/ControllerBindings.h"
#include "../../core/Input/PadNavigation.h"
#include "../../core/Input/SeatMap.h"

#include <cmath>
#include <gtest/gtest.h>

namespace GemRB {

// ---- bindings ----

TEST(ControllerBindings, ButtonNamesRoundTrip)
{
	for (size_t i = 0; i < PadButtonCount; ++i) {
		auto btn = static_cast<PadButton>(i);
		EXPECT_EQ(PadButtonFromName(PadButtonName(btn)), btn) << PadButtonName(btn);
	}
	EXPECT_EQ(PadButtonFromName(" DPUP "), PadButton::DPadUp);
	EXPECT_EQ(PadButtonFromName("Cross"), PadButton::A);
	EXPECT_EQ(PadButtonFromName("triangle"), PadButton::Y);
	EXPECT_EQ(PadButtonFromName("R1"), PadButton::RightShoulder);
	EXPECT_EQ(PadButtonFromName("l2"), PadButton::LeftTrigger);
	EXPECT_EQ(PadButtonFromName("paddle1"), PadButton::count);
	EXPECT_EQ(PadButtonFromName(""), PadButton::count);
}

TEST(ControllerBindings, ParseActions)
{
	PadBinding b;
	ASSERT_TRUE(ParsePadBinding("click", b));
	EXPECT_EQ(b.action, PadAction::Click);
	ASSERT_TRUE(ParsePadBinding("  Party_Next ", b));
	EXPECT_EQ(b.action, PadAction::PartyNext);
	ASSERT_TRUE(ParsePadBinding("keymap:Inventory", b));
	EXPECT_EQ(b.action, PadAction::KeyMap);
	EXPECT_EQ(b.arg, "Inventory");
	ASSERT_TRUE(ParsePadBinding("*", b));
	EXPECT_EQ(b.action, PadAction::None);
	ASSERT_TRUE(ParsePadBinding("", b));
	EXPECT_EQ(b.action, PadAction::None);

	PadBinding untouched;
	untouched.action = PadAction::Pause;
	PadBinding copy = untouched;
	EXPECT_FALSE(ParsePadBinding("fireball", copy));
	EXPECT_FALSE(ParsePadBinding("keymap:", copy));
	EXPECT_FALSE(ParsePadBinding("click:extra", copy));
	EXPECT_EQ(copy, untouched);

	for (size_t i = 0; i < static_cast<size_t>(PadAction::count); ++i) {
		auto action = static_cast<PadAction>(i);
		if (action == PadAction::KeyMap) continue;
		ASSERT_TRUE(ParsePadBinding(PadActionName(action), b)) << PadActionName(action);
		EXPECT_EQ(b.action, action);
	}
}

TEST(ControllerBindings, DefaultsCoverTheEssentials)
{
	auto b = ControllerBindings::Defaults();
	EXPECT_EQ(b.Lookup(PadButton::A, false).action, PadAction::Click);
	EXPECT_EQ(b.Lookup(PadButton::B, false).action, PadAction::Cancel);
	EXPECT_EQ(b.Lookup(PadButton::Start, false).action, PadAction::Pause);
	EXPECT_EQ(b.Lookup(PadButton::LeftShoulder, false).action, PadAction::PartyPrev);
	EXPECT_EQ(b.Lookup(PadButton::RightShoulder, false).action, PadAction::PartyNext);
	EXPECT_EQ(b.Lookup(PadButton::LeftStick, false).action, PadAction::SelectAll);
	EXPECT_EQ(b.Lookup(PadButton::LeftTrigger, false).action, PadAction::Modifier);
	EXPECT_EQ(b.Lookup(PadButton::DPadLeft, false).action, PadAction::NavLeft);
	EXPECT_EQ(b.Lookup(PadButton::Y, false), (PadBinding { PadAction::KeyMap, "Inventory" }));
}

TEST(ControllerBindings, ModifierLayerFallsBackToBase)
{
	auto b = ControllerBindings::Defaults();
	EXPECT_EQ(b.Lookup(PadButton::A, true).action, PadAction::ClickAdd);
	// no modifier binding for the left stick: the base action applies
	EXPECT_EQ(b.Lookup(PadButton::LeftStick, true).action, PadAction::SelectAll);
	// the modifier stays the modifier while held
	EXPECT_EQ(b.Lookup(PadButton::LeftTrigger, true).action, PadAction::Modifier);
}

TEST(ControllerBindings, SetFromRow)
{
	ControllerBindings b;
	EXPECT_TRUE(b.SetFromRow("x", "keymap:Quick_Save", "pause"));
	EXPECT_EQ(b.Get(PadButton::X, ControllerBindings::Layer::Base), (PadBinding { PadAction::KeyMap, "Quick_Save" }));
	EXPECT_EQ(b.Get(PadButton::X, ControllerBindings::Layer::Modifier).action, PadAction::Pause);

	// invalid rows change nothing
	EXPECT_FALSE(b.SetFromRow("x", "bogus", "*"));
	EXPECT_FALSE(b.SetFromRow("x", "click", "bogus"));
	EXPECT_FALSE(b.SetFromRow("nosuchbutton", "click", "*"));
	EXPECT_EQ(b.Get(PadButton::X, ControllerBindings::Layer::Base).action, PadAction::KeyMap);

	// a modifier button can't have a modifier-layer action
	EXPECT_TRUE(b.SetFromRow("rt", "modifier", "click"));
	EXPECT_EQ(b.Lookup(PadButton::RightTrigger, true).action, PadAction::Modifier);

	b.Clear();
	EXPECT_EQ(b.Lookup(PadButton::X, false).action, PadAction::None);
}

// ---- seats ----

TEST(SeatMap, SingleSeatIsShared)
{
	SeatMap seats(1);
	EXPECT_EQ(seats.Attach(7, "guidA"), 0);
	EXPECT_EQ(seats.Attach(9, "guidB"), 0); // second pad shares the only seat
	EXPECT_EQ(seats.SeatOf(7), 0);
	EXPECT_EQ(seats.SeatOf(9), 0);
	EXPECT_EQ(seats.DevicesOf(0), (std::vector<InputDeviceId> { 7, 9 }));
	EXPECT_EQ(seats.SeatOf(42), NoSeat);
	EXPECT_EQ(seats.Attach(7, "guidA"), 0); // re-attaching is idempotent
	EXPECT_EQ(seats.DevicesOf(0).size(), 2u);
}

TEST(SeatMap, SeveralSeatsTakeTheLowestFree)
{
	SeatMap seats(3, false);
	EXPECT_EQ(seats.Attach(10), 0);
	EXPECT_EQ(seats.Attach(11), 1);
	EXPECT_EQ(seats.Attach(12), 2);
	EXPECT_EQ(seats.Attach(13), NoSeat); // full, no sharing
	seats.Detach(11);
	EXPECT_FALSE(seats.SeatHasDevice(1));
	EXPECT_EQ(seats.Attach(14), 1);
	EXPECT_TRUE(seats.SeatHasDevice(1));
}

TEST(SeatMap, ReconnectKeepsSeat)
{
	SeatMap seats(2);
	EXPECT_EQ(seats.Attach(1, "padA"), 0);
	EXPECT_EQ(seats.Attach(2, "padB"), 1);
	seats.Detach(1);
	seats.Detach(2);
	// padB comes back first, under a new instance id: it gets seat 1 again, not the free seat 0
	EXPECT_EQ(seats.Attach(5, "padB"), 1);
	EXPECT_EQ(seats.Attach(6, "padA"), 0);
}

TEST(SeatMap, ExplicitAssign)
{
	SeatMap seats(2);
	seats.Attach(1, "padA");
	EXPECT_TRUE(seats.Assign(1, 1));
	EXPECT_EQ(seats.SeatOf(1), 1);
	EXPECT_FALSE(seats.Assign(1, 2));
	EXPECT_FALSE(seats.Assign(99, 0));
	seats.Detach(1);
	EXPECT_EQ(seats.Attach(3, "padA"), 1); // remembered
	EXPECT_EQ(SeatMap(0).SeatCount(), 1);
}

// ---- stick and cursor ----

TEST(PadNavigation, NormalizeStickDeadZone)
{
	EXPECT_EQ(NormalizeStick(0, 0, 0.15f).Length(), 0.0f);
	EXPECT_EQ(NormalizeStick(3000, -3000, 0.15f).Length(), 0.0f); // ~0.15 of full range
	Vec2f full = NormalizeStick(32767, 0, 0.15f);
	EXPECT_FLOAT_EQ(full.x, 1.0f);
	EXPECT_FLOAT_EQ(full.y, 0.0f);
	Vec2f min = NormalizeStick(-32768, 0, 0.15f);
	EXPECT_FLOAT_EQ(min.x, -1.0f);
	// diagonal corners are clamped to length 1
	EXPECT_NEAR(NormalizeStick(32767, 32767, 0.1f).Length(), 1.0f, 1e-5);
	// just past the dead zone the output starts near 0, not at the dead zone value
	Vec2f justPast = NormalizeStick(static_cast<int16_t>(0.2f * 32767), 0, 0.15f);
	EXPECT_NEAR(justPast.x, (0.2f - 0.15f) / 0.85f, 1e-3);
}

static constexpr float Eps = 1e-3f;

TEST(VirtualCursor, MovesByCurveAndAccelerates)
{
	VirtualCursor c;
	c.params.maxSpeed = 1000;
	c.params.curve = 2;
	c.params.accelMax = 2;
	c.params.accelTime = 0.5f;
	c.SetPosition(Vec2f(500, 500));
	const Vec2f bounds(100000, 100000);

	// half deflection: speed = 1000 * 0.5^2 = 250 px/s, no acceleration below the threshold
	EXPECT_TRUE(c.Update(Vec2f(0.5f, 0), 0.1f, {}, bounds));
	EXPECT_NEAR(c.Position().x, 525.0f, Eps);
	EXPECT_TRUE(c.Update(Vec2f(0.5f, 0), 0.1f, {}, bounds));
	EXPECT_NEAR(c.Position().x, 550.0f, Eps);

	// full deflection ramps up: 0.1 s in -> factor 1.2, then 1.4 ...
	c.SetPosition(Vec2f(0, 500));
	c.Update(Vec2f(1, 0), 0.1f, {}, bounds);
	EXPECT_NEAR(c.Position().x, 120.0f, Eps);
	c.Update(Vec2f(1, 0), 0.1f, {}, bounds);
	EXPECT_NEAR(c.Position().x, 260.0f, Eps);
	for (int i = 0; i < 10; ++i) {
		c.Update(Vec2f(1, 0), 0.1f, {}, bounds);
	}
	float before = c.Position().x;
	c.Update(Vec2f(1, 0), 0.1f, {}, bounds);
	EXPECT_NEAR(c.Position().x - before, 200.0f, Eps); // capped at accelMax

	// releasing resets the ramp
	c.Update(Vec2f(), 0.1f, {}, bounds);
	before = c.Position().x;
	c.Update(Vec2f(1, 0), 0.1f, {}, bounds);
	EXPECT_NEAR(c.Position().x - before, 120.0f, Eps);
}

TEST(VirtualCursor, ClampsToScreenAndIgnoresBadDt)
{
	VirtualCursor c;
	c.SetPosition(Vec2f(10, 10));
	EXPECT_FALSE(c.Update(Vec2f(1, 1), 0, {}, Vec2f(640, 480)));
	c.Update(Vec2f(-1, -1), 0.1f, {}, Vec2f(640, 480));
	EXPECT_EQ(c.Position().x, 0.0f);
	EXPECT_EQ(c.Position().y, 0.0f);
	c.SetPosition(Vec2f(630, 470));
	c.Update(Vec2f(1, 1), 5.0f, {}, Vec2f(640, 480)); // a long hitch is capped to 0.1 s
	EXPECT_EQ(c.Position().x, 639.0f);
	EXPECT_EQ(c.Position().y, 479.0f);
	EXPECT_FALSE(c.Update(Vec2f(), 0.1f, {}, Vec2f(640, 480)));
}

TEST(VirtualCursor, SlowsDownNearTargets)
{
	VirtualCursor c;
	c.params.maxSpeed = 1000;
	c.params.curve = 1;
	c.params.slowdown = 0.25f;
	c.params.snapRadius = 30;
	std::vector<SnapTarget> targets { { Vec2f(100, 100), 0 } };
	const Vec2f bounds(1000, 1000);

	c.SetPosition(Vec2f(90, 100)); // inside the radius
	c.Update(Vec2f(0.5f, 0), 0.02f, targets, bounds);
	EXPECT_NEAR(c.Position().x, 90 + 500 * 0.25f * 0.02f, Eps);

	c.SetPosition(Vec2f(300, 100)); // far away: full speed
	c.Update(Vec2f(0.5f, 0), 0.02f, targets, bounds);
	EXPECT_NEAR(c.Position().x, 300 + 500 * 0.02f, Eps);

	// a large object's own radius widens its snap area
	std::vector<SnapTarget> big { { Vec2f(100, 100), 80 } };
	c.SetPosition(Vec2f(160, 100));
	EXPECT_EQ(c.TargetUnderCursor(big), 0);
	EXPECT_EQ(c.TargetUnderCursor(targets), -1);
}

TEST(VirtualCursor, SettlesOntoNearestTargetWhenReleased)
{
	VirtualCursor c;
	c.params.snapRadius = 30;
	c.params.settleRate = 10;
	std::vector<SnapTarget> targets { { Vec2f(100, 100), 0 }, { Vec2f(140, 100), 0 } };
	const Vec2f bounds(1000, 1000);

	c.SetPosition(Vec2f(110, 108)); // 12.8 from the first, 30.1 from the second
	EXPECT_EQ(c.TargetUnderCursor(targets), 0);
	c.Update(Vec2f(), 0.05f, targets, bounds);
	float t = 1 - std::exp(-0.5f);
	EXPECT_NEAR(c.Position().x, 110 - 10 * t, Eps);
	EXPECT_NEAR(c.Position().y, 108 - 8 * t, Eps);
	for (int i = 0; i < 30; ++i) {
		c.Update(Vec2f(), 0.05f, targets, bounds);
	}
	EXPECT_EQ(c.Position().x, 100.0f);
	EXPECT_EQ(c.Position().y, 100.0f);
	EXPECT_FALSE(c.Update(Vec2f(), 0.05f, targets, bounds)); // settled: no more motion

	// outside every radius nothing pulls
	c.SetPosition(Vec2f(300, 300));
	EXPECT_FALSE(c.Update(Vec2f(), 0.05f, targets, bounds));
}

// ---- directional picking ----

TEST(PadNavigation, PickInDirection)
{
	//     1
	//  0  F  2   3
	//     4
	std::vector<Vec2f> pts { { 50, 100 }, { 100, 50 }, { 150, 100 }, { 300, 100 }, { 100, 150 } };
	Vec2f from(100, 100);
	EXPECT_EQ(PickInDirection(from, NavDirection::Left, pts), 0);
	EXPECT_EQ(PickInDirection(from, NavDirection::Up, pts), 1);
	EXPECT_EQ(PickInDirection(from, NavDirection::Right, pts), 2);
	EXPECT_EQ(PickInDirection(from, NavDirection::Down, pts), 4);
	// from 2 going right reaches 3; from 3 it wraps to the farthest aligned one behind
	EXPECT_EQ(PickInDirection(pts[2], NavDirection::Right, pts), 3);
	EXPECT_EQ(PickInDirection(pts[3], NavDirection::Right, pts), 0);
	EXPECT_EQ(PickInDirection(pts[3], NavDirection::Right, pts, false), -1);
	EXPECT_EQ(PickInDirection(from, NavDirection::Right, {}), -1);
	// the current position (within minStep) is never picked
	EXPECT_EQ(PickInDirection(from, NavDirection::Right, { { 102, 100 } }), -1);
}

TEST(PadNavigation, PickPrefersAlignedOverCloser)
{
	// a slightly closer but far-off-axis candidate loses to an aligned one
	std::vector<Vec2f> pts { { 140, 180 }, { 200, 105 } };
	EXPECT_EQ(PickInDirection(Vec2f(100, 100), NavDirection::Right, pts), 1);
}

// ---- party cycling ----

TEST(PadNavigation, CyclePartyFromSingleSelection)
{
	std::vector<bool> all(6, true);
	std::vector<bool> sel { false, false, true, false, false, false };
	EXPECT_EQ(CycleParty(all, sel, 1), 3);
	EXPECT_EQ(CycleParty(all, sel, -1), 1);
	std::vector<bool> last { false, false, false, false, false, true };
	EXPECT_EQ(CycleParty(all, last, 1), 0); // wraps
	std::vector<bool> first { true, false, false, false, false, false };
	EXPECT_EQ(CycleParty(all, first, -1), 5);
}

TEST(PadNavigation, CyclePartySkipsUnselectable)
{
	std::vector<bool> selectable { true, false, false, true };
	std::vector<bool> sel { true, false, false, false };
	EXPECT_EQ(CycleParty(selectable, sel, 1), 3);
	EXPECT_EQ(CycleParty(selectable, sel, -1), 3);
	// only one selectable member: stays on it
	std::vector<bool> lone { false, true, false };
	EXPECT_EQ(CycleParty(lone, { false, true, false }, 1), 1);
	EXPECT_EQ(CycleParty({ false, false }, { false, false }, 1), -1);
	EXPECT_EQ(CycleParty({}, {}, 1), -1);
}

TEST(PadNavigation, CyclePartyNarrowsMultipleSelection)
{
	std::vector<bool> all(4, true);
	std::vector<bool> several { false, true, true, true };
	EXPECT_EQ(CycleParty(all, several, 1), 1); // first selected
	EXPECT_EQ(CycleParty(all, several, -1), 3); // last selected
	std::vector<bool> none(4, false);
	EXPECT_EQ(CycleParty(all, none, 1), 0);
	EXPECT_EQ(CycleParty(all, none, -1), 3);
	// a selected but unselectable member (e.g. in another area) is skipped
	std::vector<bool> selectable { true, false, true, true };
	EXPECT_EQ(CycleParty(selectable, { false, true, true, false }, 1), 2);
}

}
