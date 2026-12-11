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

	#include "../../core/Animation.h"
	#include "../../core/CharAnimations.h"
	#include "../../core/Determinism.h"
	#include "../../core/ScriptedAnimation.h"
	#include "../../includes/ie_stats.h"

	#include <algorithm>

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

	// both protagonists go for a rabbit and keep at it
	static DeterminismHarness::Scenario CombatScenario()
	{
		DeterminismHarness::Scenario scenario;
		scenario.ticks = 450;
		scenario.setup = [](Game* game) {
			// the demo's rabbits have no scripting names, so name them after their area entries
			int n = 0;
			for (Actor* actor : game->GetCurrentArea()->GetAllActors()) {
				if (actor->InParty || !actor->GetScriptName().IsEmpty()) continue;
				actor->SetScriptName(ieVariable(fmt::format("rabbit{}", ++n)));
			}
			// the demo protagonists are unskilled brawlers who only ever land critical hits:
			// give them a fighting chance (THAC0 0), so that attacks land within the run
			for (int i = 0; i < game->GetPartySize(false); ++i) {
				Actor* pc = game->GetPC(i, false);
				pc->SetBase(IE_TOHIT, 0);
			}
		};
		scenario.commands = {
			{ 2, 0, "NIDSpecial3()", "rabbit1" },
			{ 3, 1, "NIDSpecial3()", "rabbit1" },
		};
		return scenario;
	}

	static constexpr Animation::index_t SwingFrames = 12;

	/**
	 * The demo has no attack animations (attacks then land at once, the engine's fallback), so
	 * give the attacker a 12-frame one built from its walking frames: one shared Animation for
	 * every attack stance and orientation, returned for inspection.
	 */
	static Holder<Animation> GiveAttackAnimation(Actor* pc)
	{
		CharAnimations* ca = pc->GetAnims();
		const auto* walk = ca ? ca->GetAnimation(IE_ANI_WALK, S) : nullptr;
		if (!walk || walk->empty() || !walk->at(0)) return nullptr;
		const Animation& walkMain = *walk->at(0);
		std::vector<Animation::frame_t> frames;
		for (Animation::index_t i = 0; i < SwingFrames; ++i) {
			frames.push_back(walkMain.GetFrame(i % walkMain.GetFrameCount()));
		}
		auto swing = MakeHolder<Animation>(std::move(frames), ANI_DEFAULT_FRAMERATE);
		swing->flags |= Animation::Flags::Once;
		swing->gameAnimation = true;
		CharAnimations::PartAnim parts(walk->size());
		parts[0] = swing;
		for (unsigned char stance : { IE_ANI_ATTACK, IE_ANI_ATTACK_JAB, IE_ANI_ATTACK_SLASH, IE_ANI_ATTACK_BACKSLASH }) {
			for (orient_t o = S; o < MAX_ORIENT; o = orient_t(o + 1)) {
				ca->SetStanceAnimation(stance, o, parts);
			}
		}
		return swing;
	}

	static bool IsAttackStance(unsigned char stance)
	{
		return stance == IE_ANI_ATTACK || stance == IE_ANI_ATTACK_JAB || stance == IE_ANI_ATTACK_SLASH || stance == IE_ANI_ATTACK_BACKSLASH;
	}

	static Actor* Rabbit()
	{
		const Game* game = core->GetGame();
		const Map* area = game ? game->GetCurrentArea() : nullptr;
		return area ? area->GetActor(ieVariable("rabbit1"), 0) : nullptr;
	}

	static ieDword RabbitHP()
	{
		const Actor* rabbit = Rabbit();
		return rabbit ? rabbit->GetBase(IE_HITPOINTS) : 0;
	}

	static std::vector<DeterminismHarness::Checkpoint> RunCombat(const DeterminismHarness::Scenario& scenario, ieDword& startHP)
	{
		// the harness loads the game itself, so read the rabbit's health after the first tick
		startHP = 0;
		return DeterminismHarness::Run(scenario, [&startHP](unsigned int tick) {
			if (tick == 1) startHP = RabbitHP();
		});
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

// S2: the simulation advances on ticks only, so how often the presentation updates between two
// ticks (not at all, as on a headless server, once, or several times) and how much real time
// passes must not change the state
TEST_F(DeterminismTest, FramesPerTickDoNotChangeTheState)
{
	auto scenario = PartyScenario();
	const auto headless = DeterminismHarness::Run(scenario);
	scenario.framesPerTick = 1;
	const auto oneFrame = DeterminismHarness::Run(scenario);
	EXPECT_TRUE(DeterminismHarness::SameRuns(headless, oneFrame));
	scenario.framesPerTick = 3;
	const auto threeFrames = DeterminismHarness::Run(scenario);
	EXPECT_TRUE(DeterminismHarness::SameRuns(headless, threeFrames));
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

// S2: attacks land on the simulation's stance clock, so combat resolves the same way with and
// without drawing, at different frame rates and with real time passing between frames
TEST_F(DeterminismTest, CombatResolvesTheSameAtAnyFrameRate)
{
	auto scenario = CombatScenario();
	ieDword startHP = 0;
	const auto headless = RunCombat(scenario, startHP);
	ASSERT_FALSE(headless.empty());
	int endHP = int(RabbitHP());
	EXPECT_GT(int(startHP), 0);
	EXPECT_LT(endHP, int(startHP)) << "the attacks never landed";

	for (unsigned int frames : { 1u, 3u }) {
		scenario.framesPerTick = frames;
		ieDword hp = 0;
		const auto drawn = RunCombat(scenario, hp);
		EXPECT_TRUE(DeterminismHarness::SameRuns(headless, drawn)) << frames << " frames per tick";
		EXPECT_EQ(int(RabbitHP()), endHP);
	}

	// slow frames: wall-clock time between frames must not matter either
	scenario.framesPerTick = 2;
	scenario.msPerFrame = 9;
	scenario.ticks = 150;
	scenario.checkpointEvery = 10;
	auto shortHeadless = scenario;
	shortHeadless.framesPerTick = 0;
	shortHeadless.msPerFrame = 0;
	ieDword hp = 0;
	const auto a = RunCombat(shortHeadless, hp);
	const auto b = RunCombat(scenario, hp);
	EXPECT_TRUE(DeterminismHarness::SameRuns(a, b));
}

// S2: with an attack animation the swing is timed by the stance clock: the attack projectile
// leaves at frame 8 (8 ticks into the swing at the default 15 fps), the swing ends after its 12
// frames, and drawing shows the clock's frame
TEST_F(DeterminismTest, AttackAnimationTimingFollowsTicks)
{
	std::vector<DeterminismHarness::Checkpoint> runs[3];
	int hp[3] = {};
	unsigned int frameRates[3] = { 0, 1, 3 };
	for (int r = 0; r < 3; ++r) {
		auto scenario = CombatScenario();
		scenario.commands.erase(scenario.commands.begin()); // only the second protagonist (the nearer one), with the animation
		scenario.framesPerTick = frameRates[r];
		Holder<Animation> swing;
		auto baseSetup = scenario.setup;
		scenario.setup = [&swing, baseSetup](Game* game) {
			baseSetup(game);
			Actor* pc = game->GetPC(1, false);
			swing = GiveAttackAnimation(pc);
			// start next to the rabbit, so the swings are not cut short by walking
			pc->SetPosition(Rabbit()->Pos + Point(40, 0), true);
		};

		unsigned int swingStart = 0;
		unsigned int swings = 0;
		unsigned int completed = 0;
		unsigned int projectileTicks = 0;
		unsigned char lastStance = IE_ANI_AWAKE;
		ieDword lastTicks = 0;
		bool shownRight = true;
		runs[r] = DeterminismHarness::Run(scenario, [&](unsigned int tick) {
			const Actor* pc = core->GetGame()->GetPC(1, false);
			const unsigned char stance = pc->GetStance();
			if (IsAttackStance(stance) && (!IsAttackStance(lastStance) || pc->GetStanceTicks() <= lastTicks)) {
				// a new swing (the clock ran 1 tick in the swing's own tick)
				swingStart = tick;
				++swings;
			}
			if (IsAttackStance(lastStance) && !IsAttackStance(stance)) {
				// back to the ready stance when the 12 frames are over
				EXPECT_EQ(tick - swingStart, unsigned(SwingFrames)) << "frames per tick " << frameRates[r];
				++completed;
			}
			proIterator it;
			if (swingStart && tick - swingStart == 8 && pc->GetCurrentArea()->GetProjectileCount(it)) {
				++projectileTicks;
			}
			if (frameRates[r] && swing && IsAttackStance(stance)) {
				shownRight &= swing->GetCurrentFrameIndex() == std::min<unsigned int>(pc->GetStanceTicks(), SwingFrames - 1);
			}
			lastStance = stance;
			lastTicks = pc->GetStanceTicks();
		});
		ASSERT_TRUE(swing) << "no walking animation to build the swing from";
		EXPECT_GT(swings, 0u);
		EXPECT_GT(completed, 0u);
		EXPECT_GT(projectileTicks, 0u) << "no attack projectile at frame 8";
		EXPECT_TRUE(shownRight) << "drawing did not show the stance clock's frame";
		hp[r] = int(RabbitHP());
	}
	EXPECT_TRUE(DeterminismHarness::SameRuns(runs[0], runs[1]));
	EXPECT_TRUE(DeterminismHarness::SameRuns(runs[0], runs[2]));
	EXPECT_LT(hp[0], 2) << "the rabbit was not hurt";
	EXPECT_EQ(hp[0], hp[1]);
	EXPECT_EQ(hp[0], hp[2]);
}

// S2: visual effects live on the simulation clock: a one-shot effect on an actor (with a start
// delay) and one on the area expire at the same tick at any frame rate, after the frames their
// animation data gives, and the rules (HasVVCCell) see them until then
TEST_F(DeterminismTest, VisualEffectLifetimesFollowTicks)
{
	static const ResRef vvcRef = "firescis"; // any BAM of the demo will do
	constexpr ieDword delay = 3;
	const unsigned int frameRates[3] = { 0, 1, 3 };
	std::vector<DeterminismHarness::Checkpoint> runs[3];
	unsigned int actorExpiry[3] = {};
	unsigned int mapExpiry[3] = {};
	unsigned int frames = 0;
	for (int r = 0; r < 3; ++r) {
		auto scenario = PartyScenario();
		scenario.ticks = 120;
		scenario.checkpointEvery = 5;
		scenario.framesPerTick = frameRates[r];
		Point cellPos;
		scenario.setup = [&](Game* game) {
			Actor* pc = game->GetPC(0, false);
			auto onActor = gamedata->GetScriptedAnimation(vvcRef, false);
			auto onMap = gamedata->GetScriptedAnimation(vvcRef, false);
			if (!onActor || !onMap) return;
			// the frames of all its phases, at its frame rate (15 fps, one frame per tick)
			frames = 0;
			for (int phase = P_ONSET; phase <= P_RELEASE; ++phase) {
				const auto& anim = onActor->anims[phase * MAX_ORIENT];
				if (anim) frames += anim->GetFrameCount();
			}
			onActor->PlayOnce();
			onActor->SetDelay(delay);
			pc->AddVVCell(std::move(onActor));
			onMap->PlayOnce();
			cellPos = pc->Pos + Point(30, 0);
			onMap->SetPos(cellPos);
			pc->GetCurrentArea()->AddVVCell(std::move(onMap));
		};
		runs[r] = DeterminismHarness::Run(scenario, [&](unsigned int tick) {
			const Actor* pc = core->GetGame()->GetPC(0, false);
			if (!actorExpiry[r] && !pc->HasVVCCell(vvcRef)) actorExpiry[r] = tick;
			if (!mapExpiry[r] && !pc->GetCurrentArea()->HasVVCCell(vvcRef, cellPos)) mapExpiry[r] = tick;
		});
		ASSERT_GT(frames, 0u) << "no animation " << vvcRef.c_str();
	}
	// the first tick waits for the first frame, then every frame takes a tick
	EXPECT_EQ(mapExpiry[0], frames + 1);
	// the delay is in frames: delay + 1 ticks of waiting
	EXPECT_EQ(actorExpiry[0], frames + 1 + delay);
	for (int r = 1; r < 3; ++r) {
		EXPECT_EQ(actorExpiry[r], actorExpiry[0]) << frameRates[r] << " frames per tick";
		EXPECT_EQ(mapExpiry[r], mapExpiry[0]) << frameRates[r] << " frames per tick";
		EXPECT_TRUE(DeterminismHarness::SameRuns(runs[0], runs[r])) << frameRates[r] << " frames per tick";
	}
	// not vacuous: the effects are in the hash while they play
	ASSERT_GE(runs[0].size(), 2u);
	const auto& first = runs[0][1].sections;
	const auto vfx = std::find_if(first.begin(), first.end(), [](const StateHashSection& sec) {
		return sec.name.size() > 4 && sec.name.compare(sec.name.size() - 4, 4, "/vfx") == 0;
	});
	ASSERT_NE(vfx, first.end());
	StateHasher empty;
	empty.Add64(0);
	EXPECT_NE(vfx->hash, empty.Value()) << "the area's effect is not in the hash";
}

// S2: the options the rules read are game state: a local config change reaches the game only
// through the options path (UpdateActorConfig(), as GemRB.SetVar calls it)
TEST_F(DeterminismTest, RuleOptionsAreGameState)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	auto& vars = core->GetDictionary();
	const ieDword before = vars.Get("Difficulty Level", 0);
	EXPECT_EQ(game->ruleOptions.difficultyLevel, before);

	vars.Set("Difficulty Level", before + 1);
	EXPECT_EQ(game->ruleOptions.difficultyLevel, before) << "rules read the live config";
	UpdateActorConfig();
	EXPECT_EQ(game->ruleOptions.difficultyLevel, before + 1);

	vars.Set("Difficulty Level", before);
	UpdateActorConfig();
	EXPECT_EQ(game->ruleOptions.difficultyLevel, before);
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

// S4: golden hashes. The standard scenarios must end in exactly these states on every platform
// and C/C++ runtime (Linux/glibc, Windows/MSVC or MinGW, wasm), compiler (GCC, Clang, MSVC) and
// optimisation level; that is what lets a Linux and a Windows peer play in lockstep. A mismatch
// on a new platform means arithmetic differs there (fast-math, FMA contraction, x87 precision, a
// libm call left in simulation code, see core/DetMath.h) or something else non-deterministic
// (iteration over pointers, uninitialised state). The checkpoints every 25 ticks are compared
// too, so the first differing one brackets where the runs part; the sections of the final state
// are printed on failure to say which part differs.
//
// Regenerating: when the simulation changes on purpose (rules, movement, the state hash's
// coverage, the demo data, the harness), run this test, check that only the intended change
// explains the difference, and paste the hashes it prints into the tables below (the failure
// message lists them all). Never regenerate them to make a platform pass.
TEST_F(DeterminismTest, GoldenHashes)
{
	const auto check = [](const char* name, const std::vector<DeterminismHarness::Checkpoint>& run, const std::vector<uint64_t>& golden) {
		size_t first = 0;
		while (first < run.size() && first < golden.size() && run[first].hash == golden[first]) {
			++first;
		}
		if (first == run.size() && run.size() == golden.size()) return;

		std::string actual;
		for (const auto& cp : run) {
			actual += fmt::format("\t\t0x{:016X}ULL, // tick {}\n", cp.hash, cp.tick);
		}
		std::string sections;
		if (!run.empty()) {
			for (const auto& section : run.back().sections) {
				sections += fmt::format("\t{} 0x{:016X}\n", section.name, section.hash);
			}
		}
		ADD_FAILURE() << name << ": first difference at checkpoint " << first << " of " << run.size()
			      << " (expected " << golden.size() << "); actual hashes:\n"
			      << actual << "final sections:\n"
			      << sections;
	};

	const std::vector<uint64_t> partyGolden = {
		0x2696088A7F0A0F0FULL, // tick 0
		0xDF9DBCD1FF51C145ULL, // tick 25
		0x71F147DF70260F81ULL, // tick 50
		0x7EE26E05BF739450ULL, // tick 75
		0xA4809E766896589BULL, // tick 100
		0xB085B84E26DED11BULL, // tick 125
		0xEFA9E8679C7E83CBULL, // tick 150
		0x062614C2E4906042ULL, // tick 175
		0x0CA6D6C06C089074ULL, // tick 200
		0x890BA13E4C1A8E2BULL, // tick 225
		0xD516496F35298720ULL, // tick 250
		0xCAF4443EC18A414EULL, // tick 275
		0xD053F9A667F9981AULL, // tick 300
		0xE6FFD24E4750AF7DULL, // tick 325
		0x9931AC70182B43C5ULL, // tick 350
		0x99979C149BCC9377ULL, // tick 375
		0x3D4D9EADD20CFD4BULL, // tick 400
		0x5761BEDA6D15B057ULL, // tick 425
		0x1F61FA1C1DA9C27CULL, // tick 450
	};
	check("party", DeterminismHarness::Run(PartyScenario()), partyGolden);

	ieDword startHP = 0;
	const std::vector<uint64_t> combatGolden = {
		0x7A2F70169E998412ULL, // tick 0
		0x617F4E71F3CAC651ULL, // tick 25
		0x323916DC8EE6E515ULL, // tick 50
		0xFC388216F6C3DEF8ULL, // tick 75
		0x6F7CC233AE4608C6ULL, // tick 100
		0x6437EDA58880BDB1ULL, // tick 125
		0xC6F842397459B6B3ULL, // tick 150
		0x7934A5C8F66B216BULL, // tick 175
		0x9E82B6850C61FAC4ULL, // tick 200
		0xDE9A232557E0CA59ULL, // tick 225
		0x2597C2C9C0F50469ULL, // tick 250
		0xCC4132C8CCD2592AULL, // tick 275
		0xF6EF65219262E07EULL, // tick 300
		0x0879209E221B3508ULL, // tick 325
		0x3BE31AFB29D6EEA0ULL, // tick 350
		0xFDFF9B0558BA61C4ULL, // tick 375
		0x684A1C5F39F0C0B4ULL, // tick 400
		0x071282F5DF29C702ULL, // tick 425
		0xD53D58757FF761BEULL, // tick 450
	};
	check("combat", RunCombat(CombatScenario(), startHP), combatGolden);
	// the rabbit died, so the run covered combat
	EXPECT_GT(startHP, 0U);
	EXPECT_LE(static_cast<int>(RabbitHP()), 0);
}
}

#endif
