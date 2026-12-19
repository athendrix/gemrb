// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The 5e turn-based mode (core/TurnBased5e.h, rules-spec 7a.6): initiative, the turn order, the
// EndTurn5e command's checks, the movement budget, world time by rounds, saving a fight and the
// suspension for cutscenes; nothing of it without the host's option.

// FIXME: remove once fixed, this is excluding non-linux build bots
#if defined(USE_OPENGL_BACKEND) || (!defined(__APPLE__) && !defined(WIN32))

	#include "TestGameMap.h"

	#include "../../core/Combat5e.h"
	#include "../../core/Command.h"
	#include "../../core/Determinism.h"
	#include "../../core/Effect.h"
	#include "../../core/EffectQueue.h"
	#include "../../core/Game.h"
	#include "../../core/GUI/GameControl.h"
	#include "../../core/Rules5e.h"
	#include "../../core/SimulationSave.h"
	#include "../../core/StateHash.h"
	#include "../../core/System/VFS.h"
	#include "../../core/TurnBased5e.h"
	#include "../../includes/ie_stats.h"

	#include <gtest/gtest.h>
	#include <unistd.h>

namespace GemRB {

class TurnBased5eTest : public GameMapTest {
public:
	static void SetUpTestSuite()
	{
		GameMapTest::SetUpTestSuite();
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
	}

	static void TearDownTestSuite()
	{
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		GameMapTest::TearDownTestSuite();
	}

protected:
	Game* game = nullptr;
	std::unique_ptr<TestGameMap> live;
	Actor* pc = nullptr;
	Actor* enemy = nullptr;
	Actor* enemy2 = nullptr;

	void SetUp() override
	{
		game = core->GetGame();
		ASSERT_NE(game, nullptr);
		savedRules = game->rules5e;
		savedOptions = game->options5e;
		savedDebug = GameControl::DebugFlags;
		live = std::make_unique<TestGameMap>(test::MapRows {
			"############################################################",
			"#..........................................................#",
			"#..........................................................#",
			"#..........................................................#",
			"#..........................................................#",
			"#..........................................................#",
			"#..........................................................#",
			"#..........................................................#",
			"############################################################" });
		// a name of its own: the sidecar finds area creatures by area, script name and rank (earlier tests' maps stay loaded)
		static int maps = 0;
		live->GetMap()->SetScriptName(ieVariable(fmt::format("TBTEST{}", ++maps)));
		pc = live->SpawnActor(2, PathMapFlags::PC, Point(100, 50));
		enemy = live->SpawnActor(2, PathMapFlags::NPC, Point(160, 50));
		enemy2 = live->SpawnActor(2, PathMapFlags::NPC, Point(200, 70));
		ASSERT_NE(pc, nullptr);
		ASSERT_NE(enemy, nullptr);
		ASSERT_NE(enemy2, nullptr);
		pc->InParty = 0;
		game->JoinParty(pc, JP_JOIN);
		ASSERT_GE(game->InParty(pc), 0);
		pc->SetBase(IE_EA, EA_PC);
		for (Actor* actor : { enemy, enemy2 }) {
			actor->SetBase(IE_EA, EA_ENEMY);
			// going for the party: in the fight without needing the fog
			actor->objects.LastTarget = pc->GetGlobalID();
		}
		for (Actor* actor : { pc, enemy, enemy2 }) {
			actor->SetBase(IE_HITPOINTS, 200);
			actor->SetBase(IE_MAXHITPOINTS, 200);
			actor->inventory.CacheAllWeaponInfo();
			actor->RefreshEffects();
		}
		game->GameTime = 1;
		game->SetCutscene(false);
	}

	void TearDown() override
	{
		game->turnBased5e = TurnBasedState5e();
		game->rules5e = savedRules;
		game->options5e = savedOptions;
		game->SetCutscene(false);
		GameControl::DebugFlags = savedDebug;
		if (pc && game->InParty(pc) >= 0 && game->GetPartySize(false) > 1) {
			game->LeaveParty(pc);
		}
		live.reset();
	}

	void SwitchOn() const
	{
		game->rules5e.loaded = true;
		game->rules5e.actionEconomy = true;
		FifthEditionRules::HostOptions options = game->options5e;
		options.Set("TURN_BASED", 1);
		game->SetHostOptions5e(options);
		game->rules5e.loaded = true;
	}

	// a tick as Game::SimulationTick runs it with the mode (no world time while a fight governs)
	void Tick() const
	{
		++game->Ticks;
		const bool turnBased = TurnBased5e::BeforeTick(*game);
		PathFinderScheduler::DrainCompletedPathsEarly();
		for (Map* map : TestGameLoop::Maps()) {
			map->UpdateScripts();
		}
		PathFinderScheduler::Sync(TestGameLoop::Maps());
		if (turnBased) {
			TurnBased5e::AfterTick(*game);
		} else {
			game->AdvanceTime(1);
		}
	}

	Command EndTurn(const Actor* actor) const
	{
		Command cmd(CommandVerb::EndTurn5e);
		cmd.actors.push_back(actor->GetGlobalID());
		cmd.ints[0] = int32_t(game->turnBased5e.turnSerial);
		cmd.seat = game->SeatOf(actor);
		return cmd;
	}

	// ends turns until it is actor's
	void TurnOf(const Actor* actor) const
	{
		for (int i = 0; i < 10 && game->turnBased5e.Current() != actor->GetGlobalID(); ++i) {
			TurnBased5e::NextTurn(*game);
		}
		ASSERT_EQ(game->turnBased5e.Current(), actor->GetGlobalID());
	}

private:
	FifthEditionRules savedRules;
	FifthEditionRules::HostOptions savedOptions;
	unsigned int savedDebug = 0;
};

TEST_F(TurnBased5eTest, OffChangesNothing)
{
	// the fog hides nothing: hostiles are in sight
	GameControl::DebugFlags |= DEBUG_SHOW_FOG_INVISIBLE;
	game->rules5e.loaded = true;
	const uint64_t before = ComputeStateHash(*game);
	EXPECT_FALSE(TurnBased5e::Enabled(*game)) << "the host's option is off by default";
	for (int i = 0; i < 5; ++i) {
		EXPECT_FALSE(TurnBased5e::BeforeTick(*game));
	}
	EXPECT_FALSE(game->turnBased5e.active);
	EXPECT_EQ(game->turnBased5e, TurnBasedState5e());
	EXPECT_EQ(ComputeStateHash(*game), before);
	EXPECT_FALSE(TurnBased5e::Frozen(*game, *enemy));
	EXPECT_EQ(TurnBased5e::AttackRoundGate(*enemy), -1) << "real-time attack rounds";
	EXPECT_EQ(game->ActionTime(), ieDword(game->GameTime));

	// without the 5e tables the option means nothing either
	game->rules5e.loaded = false;
	FifthEditionRules::HostOptions options = game->options5e;
	options.Set("TURN_BASED", 1);
	game->options5e = options;
	EXPECT_FALSE(TurnBased5e::Enabled(*game));
	EXPECT_FALSE(TurnBased5e::BeforeTick(*game));
}

TEST_F(TurnBased5eTest, HostOptionsAndTimeout)
{
	FifthEditionRules::HostOptions options;
	EXPECT_TRUE(options.Set("TURN_BASED", 1));
	EXPECT_TRUE(options.Set("TURN_TIMEOUT", 60));
	EXPECT_FALSE(options.Set("TURN_TIMEOUT", 45)) << "Off, 30, 60 or 120 seconds";
	EXPECT_FALSE(options.Set("TURN_TIMEOUT", -30));
	FifthEditionRules::HostOptions decoded;
	EXPECT_TRUE(decoded.Decode(options.Encode()));
	EXPECT_EQ(decoded, options);
	game->rules5e.loaded = true;
	game->SetHostOptions5e(options);
	EXPECT_EQ(TurnBased5e::TimeoutTicks(*game), 60u * core->Time.defaultTicksPerSec);
	// the hash leaves the timeout out while it is off (older 5e games keep their hash)
	const uint64_t withTimeout = ComputeStateHash(*game);
	options.Set("TURN_TIMEOUT", 0);
	game->SetHostOptions5e(options);
	EXPECT_NE(ComputeStateHash(*game), withTimeout);
	EXPECT_EQ(TurnBased5e::TimeoutTicks(*game), 0u);
}

// The mode is a whole-run setting (user decision 2026-12-19): chosen with the host's options at the new game, never
// switched during it. SwitchTurnBased5e (64) keeps its number and is refused from every seat, the host's too, with
// the reason; malformed ones and other seats' are refused for that first. Nothing of the game changes.
TEST_F(TurnBased5eTest, TheModeIsChosenForTheWholeGame)
{
	game->rules5e.loaded = true;
	const uint64_t before = ComputeStateHash(*game);
	std::string reason;
	Command on(CommandVerb::SwitchTurnBased5e);
	on.ints[0] = 1;
	on.seat = Game::HostSeat;
	EXPECT_FALSE(CheckPeerCommand(*game, on, &reason));
	EXPECT_EQ(reason, "the turn-based mode is chosen when the game starts, for the whole game");
	EXPECT_FALSE(ApplyCommand(*game, on));
	EXPECT_FALSE(game->options5e.turnBased);
	EXPECT_FALSE(TurnBased5e::Enabled(*game));
	Command bad = on;
	bad.seat = 1;
	EXPECT_FALSE(CheckPeerCommand(*game, bad, &reason));
	EXPECT_EQ(reason, "host only");
	bad = on;
	bad.ints[0] = 2;
	EXPECT_FALSE(CheckPeerCommand(*game, bad, &reason));
	EXPECT_EQ(reason, "on or off");
	bad = on;
	bad.actors.push_back(pc->GetGlobalID());
	EXPECT_FALSE(CheckPeerCommand(*game, bad, &reason));
	EXPECT_EQ(reason, "malformed switch");

	// chosen at the new game (the host options), it stays on: switching it off is refused just the same
	FifthEditionRules::HostOptions options = game->options5e;
	ASSERT_TRUE(options.Set("TURN_BASED", 1));
	game->SetHostOptions5e(options);
	EXPECT_TRUE(TurnBased5e::Enabled(*game));
	const uint64_t chosen = ComputeStateHash(*game);
	Command off = on;
	off.ints[0] = 0;
	EXPECT_FALSE(CheckPeerCommand(*game, off, &reason));
	EXPECT_FALSE(ApplyCommand(*game, off));
	EXPECT_TRUE(game->options5e.turnBased);
	EXPECT_EQ(ComputeStateHash(*game), chosen);

	// without the 5e rules, for that reason
	game->rules5e.loaded = false;
	EXPECT_FALSE(CheckPeerCommand(*game, on, &reason));
	EXPECT_EQ(reason, "not a 5e game");
	EXPECT_FALSE(ApplyCommand(*game, on));
	game->rules5e.loaded = true;
	options.Set("TURN_BASED", 0);
	game->SetHostOptions5e(options);
	EXPECT_EQ(ComputeStateHash(*game), before);
}

TEST_F(TurnBased5eTest, InitiativeIsDeterministicAndOrdered)
{
	SwitchOn();
	const RNG::State seed = game->GetSimRNG().GetState();
	TurnBased5e::StartFight(*game, { enemy2, pc, enemy });
	const TurnBasedState5e first = game->turnBased5e;
	ASSERT_TRUE(first.active);
	ASSERT_EQ(first.order.size(), 3u);
	EXPECT_EQ(first.round, 1u);
	EXPECT_EQ(first.current, 0u);
	// highest first; ties by DEX, then by global ID
	for (size_t i = 1; i < first.order.size(); ++i) {
		const TurnCombatant5e& a = first.order[i - 1];
		const TurnCombatant5e& b = first.order[i];
		EXPECT_TRUE(a.initiative > b.initiative || (a.initiative == b.initiative && (a.dex > b.dex || (a.dex == b.dex && a.id < b.id))));
	}
	for (const TurnCombatant5e& c : first.order) {
		const Actor* actor = game->GetActorByGlobalID(c.id);
		ASSERT_NE(actor, nullptr);
		const int mod = FifthEditionRules::AbilityModifier(int(actor->GetStat(IE_DEX)));
		EXPECT_GE(c.initiative, 1 + mod);
		EXPECT_LE(c.initiative, 20 + mod);
		EXPECT_EQ(c.dex, actor->GetStat(IE_DEX));
	}

	// the same dice give the same order, whatever order the creatures were found in
	game->turnBased5e = TurnBasedState5e();
	game->GetSimRNG().SetState(seed);
	TurnBased5e::StartFight(*game, { enemy, enemy2, pc });
	EXPECT_EQ(game->turnBased5e.order, first.order);
	EXPECT_EQ(game->turnBased5e.Current(), first.Current());

	// newcomers roll when they join (here: the order is the fight's, kept as rolled)
	TurnBased5e::NextTurn(*game);
	EXPECT_EQ(game->turnBased5e.order, first.order) << "the order stays from round to round";
}

TEST_F(TurnBased5eTest, TurnsRoundsAndFreezing)
{
	SwitchOn();
	TurnBased5e::StartFight(*game, { pc, enemy, enemy2 });
	TurnBasedState5e& tb = game->turnBased5e;
	ASSERT_EQ(tb.order.size(), 3u);
	const uint32_t firstSerial = tb.turnSerial;
	std::vector<ieDword> seen;
	for (int turn = 0; turn < 3; ++turn) {
		const ieDword current = tb.Current();
		seen.push_back(current);
		for (Actor* actor : { pc, enemy, enemy2 }) {
			EXPECT_EQ(TurnBased5e::Frozen(*game, *actor), actor->GetGlobalID() != current);
			EXPECT_EQ(TurnBased5e::IsTurnOf(*game, *actor), actor->GetGlobalID() == current);
		}
		EXPECT_EQ(tb.round, 1u);
		EXPECT_EQ((tb.flags & TurnBasedState5e::PlayerTurn) != 0, current == pc->GetGlobalID()) << "the party member's turn is its seat's";
		TurnBased5e::NextTurn(*game);
		ASSERT_TRUE(tb.active);
	}
	EXPECT_EQ(seen[0], tb.order[0].id);
	EXPECT_EQ(seen[1], tb.order[1].id);
	EXPECT_EQ(seen[2], tb.order[2].id);
	EXPECT_EQ(tb.round, 2u) << "a round ends when everyone had a turn";
	EXPECT_EQ(tb.current, 0u);
	EXPECT_EQ(tb.turnSerial, firstSerial + 3);
	EXPECT_EQ(TurnBased5e::Round(*game), tb.roundBase + 2);
	EXPECT_EQ(Combat5e::Round(*game), tb.roundBase + 2) << "the 5e tokens follow the fight's rounds";

	// one round of attacks per turn; a frozen creature begins none
	TurnOf(enemy);
	EXPECT_EQ(TurnBased5e::AttackRoundGate(*pc), 0);
	EXPECT_EQ(TurnBased5e::AttackRoundGate(*enemy), 1);
	EXPECT_EQ(TurnBased5e::AttackRoundGate(*enemy), 0);
	EXPECT_FALSE(TurnBased5e::MayCast(*enemy)) << "the action is spent";
	EXPECT_TRUE(TurnBased5e::MayCast(*pc)) << "not its turn: the gate is the turn's";

	// a dead creature leaves the order; the last hostile gone ends the fight
	enemy2->SetBase(IE_STATE_ID, STATE_DEAD);
	enemy2->SetStat(IE_STATE_ID, STATE_DEAD, 0);
	TurnBased5e::NextTurn(*game);
	for (const TurnCombatant5e& c : tb.order) {
		EXPECT_NE(c.id, enemy2->GetGlobalID());
	}
	enemy->SetBase(IE_STATE_ID, STATE_DEAD);
	enemy->SetStat(IE_STATE_ID, STATE_DEAD, 0);
	TurnBased5e::NextTurn(*game);
	EXPECT_FALSE(tb.active) << "no hostile left: real time";
	EXPECT_EQ(tb, TurnBasedState5e());
}

TEST_F(TurnBased5eTest, EndTurnCommandIsChecked)
{
	SwitchOn();
	TurnBased5e::StartFight(*game, { pc, enemy });
	TurnOf(pc);
	TurnBasedState5e& tb = game->turnBased5e;
	std::string reason;

	// malformed: no actor, two actors, extra fields, text, a negative serial
	Command bad = EndTurn(pc);
	bad.actors.clear();
	EXPECT_FALSE(CheckPeerCommand(*game, bad, &reason));
	bad = EndTurn(pc);
	bad.actors.push_back(enemy->GetGlobalID());
	EXPECT_FALSE(CheckPeerCommand(*game, bad, &reason));
	bad = EndTurn(pc);
	bad.ints[1] = 1;
	EXPECT_FALSE(CheckPeerCommand(*game, bad, &reason));
	bad = EndTurn(pc);
	bad.text = "x";
	EXPECT_FALSE(CheckPeerCommand(*game, bad, &reason));
	bad = EndTurn(pc);
	bad.target = enemy->GetGlobalID();
	EXPECT_FALSE(CheckPeerCommand(*game, bad, &reason));
	bad = EndTurn(pc);
	bad.ints[0] = -1;
	EXPECT_FALSE(TurnBased5e::CheckEndTurn(*game, bad, &reason));
	// a stale press (an earlier turn)
	bad = EndTurn(pc);
	bad.ints[0] = int32_t(tb.turnSerial - 1);
	EXPECT_FALSE(TurnBased5e::CheckEndTurn(*game, bad, &reason));
	EXPECT_EQ(reason, "not the current turn");
	// not its turn: the enemy's, a creature no seat plays
	bad = EndTurn(enemy);
	EXPECT_FALSE(TurnBased5e::CheckEndTurn(*game, bad, &reason));
	// another seat
	game->AssignSeat(pc->GetGlobalID(), 1);
	bad = EndTurn(pc);
	bad.seat = 0;
	EXPECT_FALSE(TurnBased5e::CheckEndTurn(*game, bad, &reason)) << "the host does not end another player's turn";
	EXPECT_EQ(reason, "another seat's turn");
	EXPECT_FALSE(ApplyCommand(*game, bad));
	EXPECT_EQ(tb.Current(), pc->GetGlobalID());

	// the right seat, the right turn
	const uint32_t serial = tb.turnSerial;
	Command good = EndTurn(pc);
	EXPECT_EQ(good.seat, 1);
	EXPECT_TRUE(CheckPeerCommand(*game, good, &reason)) << reason;
	EXPECT_TRUE(ApplyCommand(*game, good));
	EXPECT_EQ(tb.turnSerial, serial + 1);
	EXPECT_NE(tb.Current(), pc->GetGlobalID());
	// pressed twice: the second is late and refused
	EXPECT_FALSE(ApplyCommand(*game, good));
	EXPECT_EQ(tb.turnSerial, serial + 1);
	game->AssignSeat(pc->GetGlobalID(), 0);

	// no fight
	TurnBased5e::EndFight(*game);
	EXPECT_FALSE(TurnBased5e::CheckEndTurn(*game, EndTurn(pc), &reason));
}

TEST_F(TurnBased5eTest, MovementBudget)
{
	EXPECT_EQ(TurnBased5e::StepLength(16, 0), TurnBased5e::MoveUnits) << "16 pixels across: a foot";
	EXPECT_EQ(TurnBased5e::StepLength(0, 12), TurnBased5e::MoveUnits) << "12 pixels up: a foot";
	EXPECT_EQ(TurnBased5e::StepLength(-16, 0), TurnBased5e::MoveUnits);
	EXPECT_EQ(TurnBased5e::StepLength(48, 48), 5 * TurnBased5e::MoveUnits) << "3 ft across, 4 ft up: 5 ft";
	EXPECT_EQ(TurnBased5e::SpeedFeet(*pc), 30 * 166 / pc->CalculateSpeed(false)) << "30 ft at BG's walking rate";

	SwitchOn();
	TurnBased5e::StartFight(*game, { pc, enemy });
	TurnOf(pc);
	TurnBasedState5e& tb = game->turnBased5e;
	const int speed = TurnBased5e::SpeedFeet(*pc);
	ASSERT_GT(speed, 0);
	EXPECT_EQ(tb.moveBudget, uint32_t(speed) * TurnBased5e::MoveUnits);
	EXPECT_EQ(TurnBased5e::MovementLeftFeet(*game), speed);

	// walk far away: the walk stops when the budget is spent
	const Point start = pc->Pos;
	pc->WalkTo(Point(900, 50), 0, 0);
	for (int i = 0; i < 400 && !(tb.flags & TurnBasedState5e::MoveSpent); ++i) {
		Tick();
		ASSERT_TRUE(tb.active);
		ASSERT_EQ(tb.Current(), pc->GetGlobalID()) << "a player's turn waits for End Turn";
		EXPECT_EQ(enemy->Pos, Point(160, 50)) << "the others are frozen";
	}
	EXPECT_TRUE(tb.flags & TurnBasedState5e::MoveSpent);
	EXPECT_EQ(TurnBased5e::MovementLeftFeet(*game), 0);
	Tick();
	EXPECT_FALSE(pc->InMove());
	const int walked = pc->Pos.x - start.x;
	// the budget's feet in pixels, give or take a step
	EXPECT_GE(walked, speed * 16 - 24);
	EXPECT_LE(walked, speed * 16 + 24);
	const Point stopped = pc->Pos;
	pc->WalkTo(Point(900, 50), 0, 0);
	for (int i = 0; i < 20; ++i) {
		Tick();
	}
	EXPECT_LE(std::abs(pc->Pos.x - stopped.x), 24) << "no more movement this turn";

	// the next turn has a fresh budget
	TurnBased5e::NextTurn(*game);
	TurnOf(pc);
	EXPECT_EQ(tb.moved, 0u);
	EXPECT_EQ(TurnBased5e::MovementLeftFeet(*game), speed);
}

TEST_F(TurnBased5eTest, WorldTimeAdvancesByRounds)
{
	SwitchOn();
	const uint32_t roundSize = core->Time.round_size;
	ASSERT_GT(roundSize, 1u);
	TurnBased5e::StartFight(*game, { pc, enemy, enemy2 });
	TurnBasedState5e& tb = game->turnBased5e;
	ASSERT_EQ(tb.worldTicks, 0u);
	// an effect due a round after the round's start
	// (the demo's opcodes are instant: a delayed one with an absolute onset, which waits until its time comes)
	static EffectRef damageRef = { "Damage", -1 };
	std::unique_ptr<Effect> fx = EffectQueue::CreateEffect(damageRef, 0, 0, FX_DURATION_DELAY_LIMITED_PENDING);
	ASSERT_NE(fx, nullptr);
	const ieDword start = game->GameTime;
	fx->Duration = start + roundSize;
	fx->SourceRef = "tsttbfx";
	enemy->fxqueue.AddEffect(std::move(fx));
	auto live = [this]() {
		int count = 0;
		auto it = enemy->fxqueue.GetFirstEffect();
		while (const Effect* e = enemy->fxqueue.GetNextEffect(it)) {
			if (e->SourceRef == ResRef("tsttbfx") && e->TimingMode == FX_DURATION_DELAY_LIMITED_PENDING) ++count;
		}
		return count;
	};

	// the world stands still during a turn (a party member's waits for End Turn; a creature's may end)
	TurnOf(pc);
	ASSERT_EQ(tb.round, 1u) << "the party member's turn is in the first round";
	const ieDword turnTime = game->GameTime;
	for (int i = 0; i < 50; ++i) {
		Tick();
	}
	EXPECT_EQ(ieDword(game->GameTime), turnTime) << "no world time during a turn";
	EXPECT_EQ(live(), 1);
	EXPECT_GT(game->ActionTime(), turnTime) << "the active creature's own clock runs";

	// whatever the order, a round of turns is a round of world time; the effect ends with it
	const uint32_t round = tb.round;
	for (int turns = 0; turns < 40 && tb.round == round; ++turns) {
		TurnBased5e::NextTurn(*game);
		ASSERT_TRUE(tb.active);
		if (tb.round == round) {
			EXPECT_LT(ieDword(game->GameTime), start + roundSize);
			EXPECT_EQ(live(), 1) << "not due before the round's end";
		}
	}
	EXPECT_EQ(tb.round, round + 1);
	EXPECT_EQ(ieDword(game->GameTime), start + roundSize);
	EXPECT_EQ(live(), 0) << "due after a round of turns";
	enemy->fxqueue.RemoveAllEffects(ResRef("tsttbfx"));
}

TEST_F(TurnBased5eTest, SavedMidFight)
{
	SwitchOn();
	TurnBased5e::StartFight(*game, { pc, enemy, enemy2 });
	TurnBased5e::NextTurn(*game);
	TurnBasedState5e& tb = game->turnBased5e;
	tb.moved = 5 * TurnBased5e::MoveUnits;
	tb.flags |= TurnBasedState5e::ActionUsed;
	const TurnBasedState5e saved = tb;
	const uint64_t hash = ComputeStateHash(*game);

	const path_t folder = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-turnbased5e-{}", getpid()));
	DelTree(folder, false);
	ASSERT_TRUE(MakeDirectories(folder));
	ASSERT_TRUE(SimulationSave::Write(folder, *game));

	game->turnBased5e = TurnBasedState5e();
	EXPECT_NE(ComputeStateHash(*game), hash) << "the fight is hashed";
	SimulationSave::ApplyRulesState(folder, *game);
	SimulationSave::Commit(*game);
	EXPECT_EQ(game->turnBased5e, saved) << "the order and the current turn come back";
	for (size_t i = 0; i < std::max(saved.order.size(), game->turnBased5e.order.size()); ++i) {
		const TurnCombatant5e a = i < saved.order.size() ? saved.order[i] : TurnCombatant5e();
		const TurnCombatant5e b = i < game->turnBased5e.order.size() ? game->turnBased5e.order[i] : TurnCombatant5e();
		EXPECT_EQ(a.id, b.id) << i;
		EXPECT_EQ(a.initiative, b.initiative) << i;
		EXPECT_EQ(a.dex, b.dex) << i;
	}
	EXPECT_EQ(ComputeStateHash(*game), hash);

	// a save outside a fight has none
	TurnBased5e::EndFight(*game);
	ASSERT_TRUE(SimulationSave::Write(folder, *game));
	game->turnBased5e = saved;
	SimulationSave::ApplyRulesState(folder, *game);
	SimulationSave::Commit(*game);
	EXPECT_FALSE(game->turnBased5e.active);
	DelTree(folder, false);
	RemoveDirectory(folder);
}

TEST_F(TurnBased5eTest, StartsOnSightAndSuspendsForCutscenes)
{
	SwitchOn();
	GameControl::DebugFlags |= DEBUG_SHOW_FOG_INVISIBLE;
	// a cutscene holds it: no fight starts
	game->SetCutscene(true);
	EXPECT_FALSE(TurnBased5e::BeforeTick(*game));
	EXPECT_FALSE(game->turnBased5e.active);
	game->SetCutscene(false);
	EXPECT_TRUE(TurnBased5e::BeforeTick(*game)) << "hostiles in sight: a fight";
	TurnBasedState5e& tb = game->turnBased5e;
	ASSERT_TRUE(tb.active);
	auto inOrder = [&tb](const Actor* actor) {
		return std::any_of(tb.order.begin(), tb.order.end(), [actor](const TurnCombatant5e& c) { return c.id == actor->GetGlobalID(); });
	};
	EXPECT_TRUE(inOrder(pc));
	EXPECT_TRUE(inOrder(enemy));
	EXPECT_TRUE(inOrder(enemy2));
	TurnOf(pc);
	const TurnBasedState5e before = tb;

	// a cutscene in the fight: real time meanwhile, the turn resumes where it was
	game->SetCutscene(true);
	const ieDword time = game->GameTime;
	for (int i = 0; i < 10; ++i) {
		Tick();
	}
	EXPECT_TRUE(tb.suspended);
	EXPECT_FALSE(TurnBased5e::Governs(*game));
	EXPECT_FALSE(TurnBased5e::Frozen(*game, *enemy));
	EXPECT_EQ(TurnBased5e::AttackRoundGate(*enemy), -1);
	EXPECT_GT(ieDword(game->GameTime), time) << "the world runs in real time during the cutscene";
	game->SetCutscene(false);
	Tick();
	EXPECT_FALSE(tb.suspended);
	EXPECT_EQ(tb.Current(), before.Current());
	EXPECT_EQ(tb.turnSerial, before.turnSerial);
	EXPECT_EQ(tb.round, before.round);

	// the host switches the mode off: the fight ends when the turn does
	FifthEditionRules::HostOptions options = game->options5e;
	options.Set("TURN_BASED", 0);
	game->SetHostOptions5e(options);
	Tick();
	EXPECT_TRUE(tb.active) << "not in the middle of a turn";
	TurnBased5e::NextTurn(*game);
	EXPECT_FALSE(tb.active);
}

}

#endif
