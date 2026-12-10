// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Controller mode against the headless demo game: the shipped bindings table, party cycling,
// select all, pause, clicks with the modifier layer, and pad removal.

// FIXME: remove once fixed, this is excluding non-linux build bots (same as Test_Game.cpp)
#if defined(USE_OPENGL_BACKEND) || (!defined(__APPLE__) && !defined(WIN32))

	#include "LiveGameFixture.h"

	#include "../../core/Game.h"
	#include "../../core/GUI/EventMgr.h"
	#include "../../core/GUI/GameControl.h"
	#include "../../core/Input/ControllerMode.h"
	#include "../../core/Map.h"
	#include "../../core/Scriptable/Actor.h"

	#include <cmath>
	#include <gtest/gtest.h>
	#include <vector>

namespace GemRB {

class ControllerModeTest : public LiveGameTest {
protected:
	std::vector<Event> events;
	std::unique_ptr<ControllerMode> pads;

	static void SetUpTestSuite()
	{
		LiveGameTest::SetUpTestSuite();
		// enter the demo's starting area like Test_SaveGame does, so selection has a map to work on
		Game* game = core->GetGame();
		game->ConsolidateParty();
		Actor* leader = core->GetFirstSelectedPC(true);
		if (!leader) leader = game->GetPC(0, false);
		core->GetGameControl()->ChangeMap(leader, true); // no party: the game's current area
		if (!game->GetCurrentArea()) return;
		for (int i = 0; i < game->GetPartySize(false); ++i) {
			Actor* pc = game->GetPC(static_cast<size_t>(i), false);
			if (pc->GetCurrentArea() != game->GetCurrentArea()) {
				game->GetCurrentArea()->AddActor(pc, true);
			}
		}
	}

	void SetUp() override
	{
		ControllerMode::Settings settings;
		pads = std::make_unique<ControllerMode>(settings, [this](Event&& e) { events.push_back(std::move(e)); });
		pads->SetBindings(ControllerBindings::Defaults());
		pads->DeviceAdded(3, "testpad");
	}

	void Press(PadButton btn)
	{
		pads->ButtonEvent(3, btn, true);
		pads->ButtonEvent(3, btn, false);
	}

	/** The party, filled up to `count` members standing in the current area. */
	static std::vector<Actor*> Party(int count)
	{
		Game* game = core->GetGame();
		Map* area = game->GetCurrentArea();
		EXPECT_NE(area, nullptr);
		while (game->GetPartySize(false) < count) {
			Actor* actor = gamedata->GetCreature(ResRef("protagon"));
			EXPECT_NE(actor, nullptr);
			if (!actor) break;
			game->JoinParty(actor, JP_JOIN);
			if (area && actor->GetCurrentArea() != area) {
				area->AddActor(actor, true);
				actor->SetPosition(Point(300 + 40 * game->GetPartySize(false), 300), false);
			}
		}
		std::vector<Actor*> party;
		for (int i = 0; i < game->GetPartySize(false); ++i) {
			party.push_back(game->GetPC(static_cast<size_t>(i), false));
		}
		return party;
	}

	static std::vector<bool> SelectionOf(const std::vector<Actor*>& party)
	{
		std::vector<bool> sel;
		for (const Actor* pc : party) {
			sel.push_back(pc->IsSelected());
		}
		return sel;
	}
};

TEST_F(ControllerModeTest, ShippedTableMatchesDefaults)
{
	ControllerMode fromTable(ControllerMode::Settings(), nullptr);
	ASSERT_TRUE(fromTable.LoadBindingsTable()) << "unhardcoded/shared/ctlbind.2da should be found";
	auto defaults = ControllerBindings::Defaults();
	for (size_t i = 0; i < PadButtonCount; ++i) {
		auto btn = static_cast<PadButton>(i);
		for (auto layer : { ControllerBindings::Layer::Base, ControllerBindings::Layer::Modifier }) {
			EXPECT_EQ(fromTable.Bindings().Get(btn, layer), defaults.Get(btn, layer))
				<< PadButtonName(btn) << (layer == ControllerBindings::Layer::Base ? " base" : " modified");
		}
	}
}

TEST_F(ControllerModeTest, BumpersCycleSelectionAndStickSelectsAll)
{
	ASSERT_NE(core->GetGameControl(), nullptr);
	auto party = Party(3);
	ASSERT_GE(party.size(), 3u);
	EXPECT_EQ(ControllerMode::SelectableParty(), std::vector<bool>(party.size(), true));

	core->GetGameControl()->SelectActor(party[0]->InParty, -1);
	std::vector<bool> expected(party.size(), false);
	expected[0] = true;
	ASSERT_EQ(SelectionOf(party), expected);

	Press(PadButton::RightShoulder);
	expected.assign(party.size(), false);
	expected[1] = true;
	EXPECT_EQ(SelectionOf(party), expected);

	Press(PadButton::LeftShoulder);
	Press(PadButton::LeftShoulder);
	expected.assign(party.size(), false);
	expected.back() = true;
	EXPECT_EQ(SelectionOf(party), expected) << "LB wraps around to the last member";

	Press(PadButton::LeftStick);
	EXPECT_EQ(SelectionOf(party), std::vector<bool>(party.size(), true));

	// with everyone selected, RB narrows down to the first member
	Press(PadButton::RightShoulder);
	expected.assign(party.size(), false);
	expected[0] = true;
	EXPECT_EQ(SelectionOf(party), expected);
}

TEST_F(ControllerModeTest, DPadJumpsBetweenObjectsOnScreen)
{
	GameControl* gc = core->GetGameControl();
	ASSERT_NE(gc, nullptr);
	auto party = Party(3);
	ASSERT_GE(party.size(), 3u);
	for (size_t i = 0; i < party.size(); ++i) {
		party[i]->SetPosition(Point(400 + 60 * static_cast<int>(i), 400), false);
	}
	gc->MoveViewportTo(Point(460, 400), true);
	core->GetGame()->GetCurrentArea()->UpdateFog(); // the party lights up its surroundings, as in a frame

	auto targets = ControllerMode::CollectWorldTargets(*gc);
	ASSERT_GE(targets.size(), party.size()) << "the party stands in view";

	// put the cursor on the leftmost target and walk right through all of them
	size_t leftmost = 0;
	for (size_t i = 1; i < targets.size(); ++i) {
		if (targets[i].pos.x < targets[leftmost].pos.x) leftmost = i;
	}
	pads->SetCursorPosition(0, Point(static_cast<int>(targets[leftmost].pos.x), static_cast<int>(targets[leftmost].pos.y)));
	Point before = pads->CursorPosition(0);
	Press(PadButton::DPadRight);
	Point after = pads->CursorPosition(0);
	EXPECT_GT(after.x, before.x);
	ASSERT_FALSE(events.empty());
	EXPECT_EQ(events.back().type, Event::MouseMove);
	EXPECT_EQ(events.back().mouse.Pos(), after);
	bool onTarget = false;
	for (const auto& t : targets) {
		onTarget = onTarget || (std::abs(t.pos.x - static_cast<float>(after.x)) < 1 && std::abs(t.pos.y - static_cast<float>(after.y)) < 1);
	}
	EXPECT_TRUE(onTarget) << "the D-pad lands exactly on an object";
}

TEST_F(ControllerModeTest, StartTogglesPause)
{
	GameControl* gc = core->GetGameControl();
	ASSERT_NE(gc, nullptr);
	core->SetPause(PauseState::Off, PF_QUIET | PF_FORCED);
	// pausing is a player command, applied at the start of the next tick (fork/ARCHITECTURE.md,
	// S3); apply just the commands, as the rest of a tick can run scripts that pause
	Game* game = core->GetGame();
	ASSERT_NE(game, nullptr);
	Press(PadButton::Start);
	EXPECT_FALSE(gc->GetDialogueFlags() & DF_FREEZE_SCRIPTS);
	EXPECT_TRUE(core->IsPauseRequested());
	game->GetCommandQueue().ApplyDue(*game, game->RealTime);
	EXPECT_TRUE(gc->GetDialogueFlags() & DF_FREEZE_SCRIPTS);
	Press(PadButton::Start);
	game->GetCommandQueue().ApplyDue(*game, game->RealTime);
	EXPECT_FALSE(gc->GetDialogueFlags() & DF_FREEZE_SCRIPTS);
}

TEST_F(ControllerModeTest, FaceButtonsClickAtTheCursor)
{
	pads->SetCursorPosition(0, Point(123, 45));
	Press(PadButton::A);
	ASSERT_EQ(events.size(), 2u);
	EXPECT_EQ(events[0].type, Event::MouseDown);
	EXPECT_EQ(events[0].mouse.button, GEM_MB_ACTION);
	EXPECT_EQ(events[0].mouse.Pos(), Point(123, 45));
	EXPECT_EQ(events[0].mod, 0);
	EXPECT_EQ(events[1].type, Event::MouseUp);

	events.clear();
	Press(PadButton::B);
	ASSERT_EQ(events.size(), 2u);
	EXPECT_EQ(events[0].mouse.button, GEM_MB_MENU);
}

TEST_F(ControllerModeTest, TriggerModifierSelectsTheSecondLayer)
{
	pads->AxisMotion(3, PadAxis::TriggerLeft, 20000);
	EXPECT_TRUE(pads->ModifierHeld(0));
	pads->ButtonEvent(3, PadButton::A, true);
	// letting go of the modifier before A must still release the same (shift-)click
	pads->AxisMotion(3, PadAxis::TriggerLeft, 0);
	EXPECT_FALSE(pads->ModifierHeld(0));
	pads->ButtonEvent(3, PadButton::A, false);

	ASSERT_EQ(events.size(), 2u);
	EXPECT_EQ(events[0].type, Event::MouseDown);
	EXPECT_EQ(events[0].mod, GEM_MOD_SHIFT);
	EXPECT_EQ(events[1].type, Event::MouseUp);
	EXPECT_EQ(events[1].mod, GEM_MOD_SHIFT);

	// trigger hysteresis: between the release and press thresholds nothing changes
	pads->AxisMotion(3, PadAxis::TriggerLeft, 10000);
	EXPECT_FALSE(pads->ModifierHeld(0));
}

TEST_F(ControllerModeTest, UnpluggingReleasesHeldButtons)
{
	pads->ButtonEvent(3, PadButton::A, true);
	pads->ButtonEvent(3, PadButton::A, true); // repeats are ignored
	ASSERT_EQ(events.size(), 1u);
	pads->DeviceRemoved(3);
	ASSERT_EQ(events.size(), 2u);
	EXPECT_EQ(events[1].type, Event::MouseUp);
	EXPECT_EQ(pads->Seats().SeatOf(3), NoSeat);
	pads->ButtonEvent(4, PadButton::B, false); // a stray release from an unknown pad does nothing
	EXPECT_EQ(events.size(), 2u);
}

TEST_F(ControllerModeTest, StickMovesTheCursor)
{
	pads->SetCursorPosition(0, Point(100, 100));
	pads->AxisMotion(3, PadAxis::LeftX, 32767);
	pads->Update(1000, Size(640, 480));
	pads->Update(1050, Size(640, 480));
	Point p = pads->CursorPosition(0);
	EXPECT_GT(p.x, 100);
	EXPECT_EQ(p.y, 100);
	ASSERT_FALSE(events.empty());
	EXPECT_EQ(events.back().type, Event::MouseMove);
	EXPECT_EQ(events.back().mouse.Pos(), p);

	// the real mouse takes the cursor back
	pads->AxisMotion(3, PadAxis::LeftX, 0);
	pads->MouseMoved(Point(10, 20));
	EXPECT_EQ(pads->CursorPosition(0), Point(10, 20));
}


TEST_F(ControllerModeTest, RadialMenuTakesOverThePad)
{
	std::vector<std::pair<RadialEvent, int>> calls;
	ControllerMode* mode = pads.get();
	// stands in for RadialMenu.py: opens a ring of 4 wedges, closes on Close
	pads->SetRadialHandler([&calls, mode](RadialEvent ev, int arg) {
		calls.emplace_back(ev, arg);
		if (ev == RadialEvent::Open) mode->SetRadialWedges(4);
		if (ev == RadialEvent::Close) mode->SetRadialWedges(0);
	});
	pads->SetCursorPosition(0, Point(200, 200));

	pads->ButtonEvent(3, PadButton::X, true);
	ASSERT_EQ(calls.size(), 1u);
	EXPECT_EQ(calls[0].first, RadialEvent::Open);
	ASSERT_TRUE(pads->RadialOpen());

	// the right stick picks a wedge instead of moving the camera, the left one no longer moves the cursor
	pads->Update(1000, Size(640, 480));
	pads->AxisMotion(3, PadAxis::RightX, 32767);
	pads->AxisMotion(3, PadAxis::LeftY, 20000);
	pads->Update(1050, Size(640, 480));
	ASSERT_EQ(calls.size(), 2u);
	EXPECT_EQ(calls[1], std::make_pair(RadialEvent::Highlight, 1)) << "right is wedge 1 of 4";
	EXPECT_EQ(pads->CursorPosition(0), Point(200, 200));
	EXPECT_TRUE(events.empty()) << "no pointer motion or clicks while the menu is open";

	// face buttons, bumpers and D-pad steer the menu and produce no clicks
	pads->AxisMotion(3, PadAxis::RightX, 0);
	pads->AxisMotion(3, PadAxis::LeftY, 0);
	Press(PadButton::DPadRight);
	EXPECT_EQ(calls.back(), std::make_pair(RadialEvent::Highlight, 2));
	Press(PadButton::DPadUp);
	EXPECT_EQ(calls.back(), std::make_pair(RadialEvent::Highlight, 1));
	Press(PadButton::RightShoulder);
	EXPECT_EQ(calls.back(), std::make_pair(RadialEvent::Page, 1));
	Press(PadButton::LeftShoulder);
	EXPECT_EQ(calls.back(), std::make_pair(RadialEvent::Page, -1));
	Press(PadButton::A);
	EXPECT_EQ(calls.back().first, RadialEvent::Activate);
	Press(PadButton::B);
	EXPECT_EQ(calls.back().first, RadialEvent::Back);
	EXPECT_TRUE(events.empty());

	// releasing the menu button hands over the highlighted wedge
	pads->ButtonEvent(3, PadButton::X, false);
	EXPECT_EQ(calls.back(), std::make_pair(RadialEvent::Release, 1));
	ASSERT_TRUE(pads->RadialOpen()) << "the script decides whether a release closes the menu";

	// pressing the menu button again closes it; its release does nothing more
	size_t before = calls.size();
	Press(PadButton::X);
	ASSERT_EQ(calls.size(), before + 1);
	EXPECT_EQ(calls.back().first, RadialEvent::Close);
	EXPECT_FALSE(pads->RadialOpen());

	// back to normal: A clicks again
	Press(PadButton::A);
	ASSERT_EQ(events.size(), 2u);
	EXPECT_EQ(events[0].type, Event::MouseDown);
}

TEST_F(ControllerModeTest, RadialMenuReleasesButtonsHeldBeforeOpening)
{
	pads->SetRadialHandler([this](RadialEvent ev, int) {
		if (ev == RadialEvent::Open) pads->SetRadialWedges(4);
	});
	pads->ButtonEvent(3, PadButton::A, true); // e.g. dragging a selection rectangle
	Press(PadButton::X);
	ASSERT_TRUE(pads->RadialOpen());
	pads->ButtonEvent(3, PadButton::A, false);
	ASSERT_EQ(events.size(), 2u);
	EXPECT_EQ(events[1].type, Event::MouseUp) << "the click is not left stuck";

	// a script that fails to open leaves the pad alone
	pads->SetRadialWedges(0);
	pads->SetRadialHandler([](RadialEvent, int) {});
	Press(PadButton::X);
	EXPECT_FALSE(pads->RadialOpen());
	events.clear();
	Press(PadButton::A);
	EXPECT_EQ(events.size(), 2u);
}
}

#endif
