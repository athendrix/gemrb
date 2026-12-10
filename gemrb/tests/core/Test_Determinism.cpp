// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "../../core/RNG.h"
#include "../../core/StateHash.h"

#include <gtest/gtest.h>

namespace GemRB {

// The simulation RNG must give the same numbers everywhere: pin its raw output and its range
// mapping to values computed independently (a Python model of xoshiro256** + splitmix64).
TEST(SimRNG, KnownAnswers)
{
	RNG rng(12345);
	EXPECT_EQ(rng.Next(), 0xbe6a36374160d49bULL);
	EXPECT_EQ(rng.Next(), 0x214aaa0637a688c6ULL);
	EXPECT_EQ(rng.Next(), 0xf69d16de9954d388ULL);

	RNG d20(12345);
	const int expected[] = { 4, 19, 17, 16, 5, 17, 10, 11, 15, 2 };
	for (int value : expected) {
		EXPECT_EQ(d20.rand(1, 20), value);
	}
}

TEST(SimRNG, RangesAndState)
{
	RNG rng(7);
	for (int i = 0; i < 1000; ++i) {
		const int v = rng.rand(-2, 2);
		EXPECT_GE(v, -2);
		EXPECT_LE(v, 2);
		const int neg = rng.rand(0, -5); // the legacy rand() % -foo form
		EXPECT_GE(neg, -5);
		EXPECT_LE(neg, 0);
		const size_t u = rng.rand<size_t>(3, 9);
		EXPECT_GE(u, 3u);
		EXPECT_LE(u, 9u);
	}

	// restoring the state replays the sequence
	const RNG::State saved = rng.GetState();
	const uint64_t a = rng.Next();
	const uint64_t b = rng.Next();
	rng.SetState(saved);
	EXPECT_EQ(rng.Next(), a);
	EXPECT_EQ(rng.Next(), b);
}

TEST(SimRNG, CosmeticDrawsLeaveSimulationAlone)
{
	const RNG::State before = RNG::Simulation().GetState();
	for (int i = 0; i < 10; ++i) {
		CosmeticRAND(0, 100);
		CosmeticRandomFlip();
		CosmeticRoll(2, 6, 0);
	}
	EXPECT_EQ(RNG::Simulation().GetState(), before);
}

TEST(StateHasher, IsFnv1aLittleEndian)
{
	StateHasher h;
	h.Add8('a');
	EXPECT_EQ(h.Value(), 0xaf63dc4c8601ec8cULL);

	StateHasher wide;
	wide.Add32(0x04030201);
	StateHasher bytes;
	const uint8_t raw[] = { 1, 2, 3, 4 };
	bytes.AddBytes(raw, sizeof(raw));
	EXPECT_EQ(wide.Value(), bytes.Value());
}

}

// FIXME: remove once fixed, this is excluding non-linux build bots (as the other live tests)
#if defined(USE_OPENGL_BACKEND) || (!defined(__APPLE__) && !defined(WIN32))

	#include "DeterminismHarness.h"

	#include "../../core/Determinism.h"

namespace GemRB {

class DeterminismTest : public LiveGameTest {
public:
	static void SetUpTestSuite()
	{
		LiveGameTest::SetUpTestSuite();
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
	}

	static void TearDownTestSuite()
	{
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		LiveGameTest::TearDownTestSuite();
	}

	// both protagonists walk about, one goes for a rabbit, the other wanders off at random
	static DeterminismHarness::Scenario PartyScenario()
	{
		DeterminismHarness::Scenario scenario;
		scenario.ticks = 450;
		scenario.commands = {
			{ 5, 0, "MoveToPoint([1200.950])" },
			{ 10, 1, "MoveToPoint([700.800])" },
			{ 90, 0, "MoveToPoint([900.760])" },
			{ 150, 1, "RandomWalk()" },
			{ 200, 0, "Attack(\"rabbit1\")" },
			{ 320, 1, "MoveToPoint([400.900])" },
			{ 330, 0, "MoveToPoint([1300.1000])" },
		};
		return scenario;
	}
};

TEST_F(DeterminismTest, SameCommandsGiveSameHashes)
{
	const auto scenario = PartyScenario();
	const auto first = DeterminismHarness::Run(scenario);
	const auto second = DeterminismHarness::Run(scenario);
	ASSERT_FALSE(first.empty());
	EXPECT_TRUE(DeterminismHarness::SameRuns(first, second));

	// not vacuous: the state changes along the run
	EXPECT_NE(first.front().hash, first.back().hash);
	const Game* game = core->GetGame();
	ASSERT_NE(game, nullptr);
	EXPECT_FALSE(game->IsPaused());
}

// a run that crosses an hour boundary, which used to call a GUI script from the simulation
TEST_F(DeterminismTest, HourBoundaryRunsHeadless)
{
	DeterminismHarness::Scenario scenario;
	scenario.ticks = 30;
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	const ieDword hour = core->Time.hour_size;
	const ieDword start = game->GameTime;
	game->GameTime = (start / hour + 1) * hour - 10;
	for (unsigned int i = 0; i < scenario.ticks; ++i) {
		DeterminismHarness::Tick(game);
	}
	EXPECT_EQ(game->GameTime / hour, (start / hour) + 1);
}

TEST_F(DeterminismTest, HashingHasNoSideEffects)
{
	auto scenario = PartyScenario();
	const auto plain = DeterminismHarness::Run(scenario);
	scenario.hashEveryTick = true;
	const auto hashedOften = DeterminismHarness::Run(scenario);
	EXPECT_TRUE(DeterminismHarness::SameRuns(plain, hashedOften));
}

TEST_F(DeterminismTest, CommandsChangeTheOutcome)
{
	auto scenario = PartyScenario();
	const auto original = DeterminismHarness::Run(scenario);
	scenario.commands[0].action = "MoveToPoint([1000.1050])";
	const auto changed = DeterminismHarness::Run(scenario);
	ASSERT_EQ(original.size(), changed.size());
	EXPECT_NE(original.back().hash, changed.back().hash);
}

}

#endif
