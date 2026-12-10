// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Player commands (fork/ARCHITECTURE.md, stage S3): serialisation, queue order, and that the
// GUI changes the game only through commands applied at their tick.

#include "../../core/Command.h"

#include <gtest/gtest.h>

namespace GemRB {

static Command FullCommand()
{
	Command cmd = Command::Action(7, "MoveToPoint([1200.950])", CommandFlag::Append | CommandFlag::Point, 42);
	cmd.tick = 123456;
	cmd.seat = 3;
	cmd.sequence = 999;
	cmd.actors.push_back(0xFFFFFFFFu);
	cmd.point = Point(-5, 70000);
	cmd.ints = { -1, 0, INT32_MAX, INT32_MIN };
	cmd.resref = ResRef("SPWI112");
	return cmd;
}

TEST(Command, RoundTrips)
{
	std::vector<Command> cmds;
	cmds.push_back(FullCommand());
	cmds.emplace_back(CommandVerb::Pause); // everything optional left out
	Command dialog(CommandVerb::DialogChoose);
	dialog.ints[0] = -1;
	dialog.tick = 1;
	cmds.push_back(dialog);

	for (const Command& cmd : cmds) {
		std::vector<uint8_t> bytes;
		SerializeCommand(cmd, bytes);
		size_t offset = 0;
		Command back;
		ASSERT_TRUE(DeserializeCommand(bytes, offset, back)) << cmd.dump();
		EXPECT_EQ(offset, bytes.size());
		EXPECT_EQ(back, cmd) << back.dump() << " vs " << cmd.dump();
	}

	std::vector<Command> back;
	ASSERT_TRUE(DeserializeCommands(SerializeCommands(cmds), back));
	EXPECT_EQ(back, cmds);

	// compact: an empty command is the verb, seat, tick, sequence and mask
	std::vector<uint8_t> small;
	SerializeCommand(Command(CommandVerb::Pause), small);
	EXPECT_EQ(small.size(), 5u);
}

TEST(Command, RejectsMalformedInput)
{
	std::vector<uint8_t> bytes;
	SerializeCommand(FullCommand(), bytes);
	// every truncation fails and leaves the offset alone
	for (size_t length = 0; length < bytes.size(); ++length) {
		std::vector<uint8_t> cut(bytes.begin(), bytes.begin() + length);
		size_t offset = 0;
		Command cmd;
		EXPECT_FALSE(DeserializeCommand(cut, offset, cmd)) << length;
		EXPECT_EQ(offset, 0u);
	}

	auto rejects = [](std::vector<uint8_t> in) {
		size_t offset = 0;
		Command cmd;
		return !DeserializeCommand(in, offset, cmd);
	};
	EXPECT_TRUE(rejects({ 0, 0, 0, 0, 0 })); // verb None
	EXPECT_TRUE(rejects({ uint8_t(CommandVerb::Count), 0, 0, 0, 0 })); // unknown verb
	EXPECT_TRUE(rejects({ 1, 0, 0, 0, 0x80, 0x08 })); // unknown field in the mask
	EXPECT_TRUE(rejects({ 1, 0, 0, 0, 1, 0 })); // no actors in an actor list
	EXPECT_TRUE(rejects({ 1, 0, 0, 0, 1, 0x81, 0x04 })); // 513 actors
	EXPECT_TRUE(rejects({ 1, 0, 0, 0, 4, 0xFF, 0xFF, 0x03 })); // a text longer than the input
	EXPECT_TRUE(rejects({ 1, 0, 0x80, 0x80, 0x80, 0x80, 0x10, 0, 0 })); // tick beyond 32 bits
	EXPECT_TRUE(rejects({ 1, 0, 0, 0, 0x10, 0x80, 0x80, 0x80, 0x80, 0x10 })); // int beyond 32 bits

	std::vector<uint8_t> list = SerializeCommands({ FullCommand() });
	std::vector<Command> cmds;
	list.push_back(0); // trailing garbage
	EXPECT_FALSE(DeserializeCommands(list, cmds));
	EXPECT_FALSE(DeserializeCommands({ 0xFF, 0xFF, 0xFF, 0xFF, 0x0F }, cmds)); // absurd count
	EXPECT_TRUE(cmds.empty());
}

TEST(CommandQueue, OrdersByTickSeatAndSequence)
{
	CommandQueue queue;
	queue.inputDelay = 2;
	const Command& first = queue.Submit(Command(CommandVerb::Pause), 10);
	EXPECT_EQ(first.tick, 12u);
	EXPECT_EQ(first.seat, 0);
	EXPECT_EQ(first.sequence, 0u);
	EXPECT_EQ(queue.Submit(Command(CommandVerb::Pause), 10).sequence, 1u);

	auto stamped = [](uint32_t tick, uint8_t seat, uint32_t sequence) {
		Command cmd(CommandVerb::Stop);
		cmd.tick = tick;
		cmd.seat = seat;
		cmd.sequence = sequence;
		return cmd;
	};
	queue.Insert(stamped(12, 1, 0)); // a peer's, same tick: after seat 0
	queue.Insert(stamped(11, 5, 7)); // an earlier tick first, whatever the seat
	queue.Insert(stamped(12, 0, 5));
	queue.Insert(stamped(12, 0, 2));

	std::vector<std::tuple<uint32_t, uint8_t, uint32_t>> order;
	for (const Command& cmd : queue.PendingCommands()) {
		order.emplace_back(cmd.tick, cmd.seat, cmd.sequence);
	}
	using T = std::tuple<uint32_t, uint8_t, uint32_t>;
	EXPECT_EQ(order, (std::vector<T> { T(11, 5, 7), T(12, 0, 0), T(12, 0, 1), T(12, 0, 2), T(12, 0, 5), T(12, 1, 0) }));
	// the local sequence continues after what was inserted for the seat
	EXPECT_EQ(queue.Submit(Command(CommandVerb::Pause), 10).sequence, 6u);
}

}

// FIXME: remove once fixed, this is excluding non-linux build bots (as the other live tests)
#if defined(USE_OPENGL_BACKEND) || (!defined(__APPLE__) && !defined(WIN32))

	#include "DeterminismHarness.h"

	#include "../../core/Determinism.h"
	#include "../../core/GUI/GameControl.h"
	#include "../../includes/ie_stats.h"

namespace GemRB {

class CommandTest : public LiveGameTest {
public:
	static void SetUpTestSuite()
	{
		LiveGameTest::SetUpTestSuite();
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
	}

	static void TearDownTestSuite()
	{
		SimulationWriteGuard::Arm(false);
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		LiveGameTest::TearDownTestSuite();
	}

	void TearDown() override
	{
		SimulationWriteGuard::Arm(false);
		SimulationWriteGuard::ResetViolations();
	}

	static Actor* FirstNonParty(const Game* game)
	{
		for (Actor* actor : game->GetCurrentArea()->GetAllActors()) {
			if (!actor->InParty) return actor;
		}
		return nullptr;
	}

	/**
	 * The player clicks between ticks, through the GameControl paths: moves (one with a
	 * formation of both), an attack, a stop, pausing and unpausing.
	 */
	static DeterminismHarness::Scenario ClickScenario()
	{
		DeterminismHarness::Scenario scenario;
		scenario.ticks = 120;
		scenario.checkpointEvery = 1;
		scenario.verifyBetweenTicks = true;
		scenario.setup = [](Game*) {
			SimulationWriteGuard::ResetViolations();
			SimulationWriteGuard::Arm(true);
		};
		scenario.input = [](Game* game, unsigned int tick) {
			GameControl* gc = core->GetGameControl();
			Actor* pc0 = game->GetPC(0, false);
			Actor* pc1 = game->GetPC(1, false);
			switch (tick) {
				case 3:
					gc->CreateMovement(pc0, Point(1200, 950), false);
					break;
				case 10:
					gc->CreateMovement(pc1, Point(700, 800), false);
					gc->CreateMovement(pc1, Point(760, 860), true); // a waypoint
					break;
				case 30:
					if (Actor* victim = FirstNonParty(game)) {
						gc->TryToAttack(pc0, victim);
					}
					break;
				case 50:
					core->TogglePause();
					break;
				case 60:
					core->TogglePause();
					break;
				case 70:
					{
						Command stop(CommandVerb::Stop);
						stop.actors.push_back(pc0->GetGlobalID());
						game->SubmitCommand(std::move(stop));
						break;
					}
				case 80:
					gc->CreateMovement(pc0, Point(900, 760), false);
					break;
				default:
					break;
			}
		};
		return scenario;
	}
};

// a click changes nothing until the tick it is stamped with, then it is in effect
TEST_F(CommandTest, ClicksApplyAtTheirTick)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	GameControl* gc = core->GetGameControl();
	ASSERT_NE(gc, nullptr);
	Actor* pc = game->GetPC(0, false);
	DeterminismHarness::Tick(game);

	SimulationWriteGuard::ResetViolations();
	SimulationWriteGuard::Arm(true);
	const uint64_t before = ComputeStateHash(*game);
	const Point goal(1200, 950);
	gc->CreateMovement(pc, goal, false);
	ASSERT_EQ(game->GetCommandQueue().Pending(), 1u);
	const Command& cmd = game->GetCommandQueue().PendingCommands().front();
	EXPECT_EQ(cmd.verb, CommandVerb::Action);
	EXPECT_EQ(cmd.tick, game->RealTime);
	EXPECT_EQ(cmd.actors, std::vector<ieDword> { pc->GetGlobalID() });
	EXPECT_EQ(cmd.text, "MoveToPoint([1200.950])");

	// any number of frames: still nothing
	for (int frame = 0; frame < 5; ++frame) {
		DeterminismHarness::PresentFrame(game);
	}
	EXPECT_EQ(ComputeStateHash(*game), before);
	EXPECT_NE(pc->Destination, goal);

	DeterminismHarness::Tick(game);
	EXPECT_EQ(game->GetCommandQueue().Pending(), 0u);
	EXPECT_EQ(pc->Destination, goal);
	EXPECT_NE(ComputeStateHash(*game), before);
	EXPECT_EQ(SimulationWriteGuard::Violations(), 0u);

	// with an input delay (netplay), it waits that many more ticks
	game->GetCommandQueue().inputDelay = 3;
	core->TogglePause();
	EXPECT_FALSE(game->IsPaused());
	EXPECT_TRUE(core->IsPauseRequested());
	for (int i = 0; i < 3; ++i) {
		game->SimulationTick();
		EXPECT_FALSE(game->IsPaused()) << i;
	}
	game->SimulationTick();
	EXPECT_TRUE(game->IsPaused());
	game->GetCommandQueue().inputDelay = 0;
	EXPECT_EQ(SimulationWriteGuard::Violations(), 0u);
}

// the guard sees a write made outside a tick
TEST_F(CommandTest, WriteGuardCatchesDirectWrites)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	Actor* pc = game->GetPC(0, false);
	SimulationWriteGuard::ResetViolations();
	SimulationWriteGuard::Arm(true);
	pc->AddAction(GenerateAction("NoAction()"));
	EXPECT_EQ(SimulationWriteGuard::Violations(), 1u);
	{
		SimulationWriteGuard::Scope window;
		pc->ClearActions();
	}
	EXPECT_EQ(SimulationWriteGuard::Violations(), 1u);
}

// GUI input between ticks only queues commands: the state never changes between two ticks, no
// write happens outside one, and the outcome is the same however many frames are drawn
TEST_F(CommandTest, ClicksTakeEffectAtTheirTickAtAnyFrameRate)
{
	auto scenario = ClickScenario();
	const auto headless = DeterminismHarness::Run(scenario);
	ASSERT_FALSE(headless.empty());
	EXPECT_EQ(SimulationWriteGuard::Violations(), 0u);
	EXPECT_NE(headless.front().hash, headless.back().hash);

	for (unsigned int frames : { 1u, 4u }) {
		scenario.framesPerTick = frames;
		const auto drawn = DeterminismHarness::Run(scenario);
		EXPECT_TRUE(DeterminismHarness::SameRuns(headless, drawn)) << frames << " frames per tick";
		EXPECT_EQ(SimulationWriteGuard::Violations(), 0u);
	}
}

// record → replay: the commands applied in a run, sent through their binary form and applied
// to a fresh load, give the same hash at every tick boundary
TEST_F(CommandTest, RecordedCommandsReplay)
{
	auto scenario = ClickScenario();
	std::vector<Command> recorded;
	scenario.record = &recorded;
	scenario.framesPerTick = 1;
	const auto original = DeterminismHarness::Run(scenario);
	ASSERT_FALSE(original.empty());
	// 7 clicks (a formation move is one command per actor) and the stop; the harness' unpause
	// commands come on top
	size_t players = 0;
	for (const Command& cmd : recorded) {
		if (cmd.seat != 255) ++players;
	}
	EXPECT_EQ(players, 8u);

	std::vector<Command> wire;
	ASSERT_TRUE(DeserializeCommands(SerializeCommands(recorded), wire));
	ASSERT_EQ(wire, recorded);

	DeterminismHarness::Scenario replay;
	replay.ticks = scenario.ticks;
	replay.checkpointEvery = 1;
	replay.verifyBetweenTicks = true;
	replay.replay = wire;
	const auto replayed = DeterminismHarness::Run(replay);
	EXPECT_TRUE(DeterminismHarness::SameRuns(original, replayed));

	// not vacuous: without the commands the run differs
	replay.replay.clear();
	const auto idle = DeterminismHarness::Run(replay);
	EXPECT_NE(original.back().hash, idle.back().hash);
}

// which scripts run must not depend on where the local camera looks: neutral creatures used to
// skip their AI while off screen (without the START_ACTIVE feature; the demo has it), now while
// the party does not see them (the demo's riddler diverged at tick 15 before)
TEST_F(CommandTest, ScriptsDoNotDependOnTheCamera)
{
	const bool startActive = core->HasFeature(GFFlags::START_ACTIVE);
	core->ClearFeature(GFFlags::START_ACTIVE);

	auto scenario = ClickScenario();
	scenario.setup = nullptr;
	scenario.verifyBetweenTicks = false;
	scenario.ticks = 300;
	auto onParty = scenario;
	onParty.setup = [](Game* game) {
		// on the demo's neutral riddler, by the party
		core->GetGameControl()->MoveViewportTo(game->GetCurrentArea()->GetActor(ieVariable("riddler"), 0)->Pos, true);
	};
	auto elsewhere = scenario;
	elsewhere.setup = [](Game*) {
		core->GetGameControl()->MoveViewportTo(Point(0, 0), false);
	};
	auto riddlerShown = []() {
		const Actor* riddler = core->GetGame()->GetCurrentArea()->GetActor(ieVariable("riddler"), 0);
		return riddler && core->GetGameControl()->Viewport().PointInside(riddler->Pos);
	};
	const auto a = DeterminismHarness::Run(onParty);
	EXPECT_TRUE(riddlerShown());
	const auto b = DeterminismHarness::Run(elsewhere);
	EXPECT_FALSE(riddlerShown());
	EXPECT_TRUE(DeterminismHarness::SameRuns(a, b));

	if (startActive) core->SetFeature(GFFlags::START_ACTIVE);
}
}

#endif
