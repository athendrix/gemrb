// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The 5e combat rules (core/Combat5e.h, fork/5e/README.md): the action economy, opportunity
// attacks, spell attacks, concentration, upcasting and the host options, all off without the
// game's tables.

// FIXME: remove once fixed, this is excluding non-linux build bots
#if defined(USE_OPENGL_BACKEND) || (!defined(__APPLE__) && !defined(WIN32))

	#include "TestGameMap.h"

	#include "../../core/Combat5e.h"
	#include "../../core/Command.h"
	#include "../../core/Determinism.h"
	#include "../../core/Effect.h"
	#include "../../core/Features5e.h"
	#include "../../core/EffectQueue.h"
	#include "../../core/Game.h"
	#include "../../core/Projectile.h"
	#include "../../core/Rules5e.h"
	#include "../../core/SimulationSave.h"
	#include "../../core/StateHash.h"
	#include "../../core/System/VFS.h"
	#include "../../includes/ie_stats.h"

	#include <gtest/gtest.h>
	#include <unistd.h>

namespace GemRB {

class Combat5eTest : public GameMapTest {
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

	void SetUp() override
	{
		game = core->GetGame();
		ASSERT_NE(game, nullptr);
		saved = game->rules5e;
		savedOptions = game->options5e;
		live = std::make_unique<TestGameMap>(test::MapRows {
			"##############################",
			"#............................#",
			"#............................#",
			"#............................#",
			"#............................#",
			"#............................#",
			"#............................#",
			"#............................#",
			"##############################" });
		pc = live->SpawnActor(2, PathMapFlags::PC, Point(100, 50));
		enemy = live->SpawnActor(2, PathMapFlags::NPC, Point(120, 50));
		ASSERT_NE(pc, nullptr);
		ASSERT_NE(enemy, nullptr);
		enemy->SetBase(IE_EA, EA_ENEMY);
		pc->SetBase(IE_EA, EA_PC);
		for (Actor* actor : { pc, enemy }) {
			actor->SetBase(IE_HITPOINTS, 200);
			actor->SetBase(IE_MAXHITPOINTS, 200);
			actor->inventory.CacheAllWeaponInfo();
			actor->RefreshEffects();
		}
		game->GameTime = 1;
	}

	void TearDown() override
	{
		game->rules5e = saved;
		game->options5e = savedOptions;
		game->reactionPrompts5e.clear();
		core->SetPause(PauseState::Off, PF_QUIET | PF_FORCED);
		live.reset();
	}

	FifthEditionRules& SwitchOn() const
	{
		FifthEditionRules& rules = game->rules5e;
		rules.loaded = true;
		rules.actionEconomy = true;
		rules.opportunityAttacks = true;
		return rules;
	}

	void NextRound() const
	{
		game->GameTime += core->Time.round_size;
	}

	// a point well out of the enemy's reach
	Point Away() const
	{
		return Point(400, 50);
	}

private:
	FifthEditionRules saved;
	FifthEditionRules::HostOptions savedOptions;
};

TEST_F(Combat5eTest, OffWithoutTheTables)
{
	EXPECT_FALSE(FifthEditionRules::Active().actionEconomy) << "the demo ships no 5erules.2da";
	EXPECT_FALSE(Combat5e::Enabled());
	const Point old = pc->Pos;
	pc->SetPosition(Away(), false);
	Combat5e::AfterStep(*pc, old);
	EXPECT_TRUE(enemy->combat5e.Empty()) << "no opportunity attacks";
	EXPECT_EQ(Combat5e::AvoidProvoking(*enemy, pc), nullptr);
}

TEST_F(Combat5eTest, TokensRefreshEachRound)
{
	SwitchOn();
	EXPECT_TRUE(Combat5e::HasBonusAction(*pc));
	EXPECT_TRUE(Combat5e::HasReaction(*pc));
	Combat5e::UseBonusAction(*pc);
	Combat5e::UseReaction(*pc);
	EXPECT_FALSE(Combat5e::HasBonusAction(*pc));
	EXPECT_FALSE(Combat5e::HasReaction(*pc));
	// later in the same round: still spent
	game->GameTime += core->Time.round_size - 2;
	EXPECT_FALSE(Combat5e::HasBonusAction(*pc));
	game->GameTime += 1;
	EXPECT_TRUE(Combat5e::HasBonusAction(*pc));
	EXPECT_TRUE(Combat5e::HasReaction(*pc));
}

TEST_F(Combat5eTest, ReactionSettings)
{
	SwitchOn();
	const ResRef shield = "SPWI114";
	// party members: opportunity attacks always, slotted reaction spells ask (when the spell is known)
	EXPECT_EQ(Combat5e::GetSetting(*pc, Combat5e::OpportunityAttack), ActorCombat5e::Setting::Always);
	Combat5e::SetSetting(*pc, Combat5e::OpportunityAttack, ActorCombat5e::Setting::Ask);
	EXPECT_EQ(Combat5e::GetSetting(*pc, Combat5e::OpportunityAttack), ActorCombat5e::Setting::Ask);
	EXPECT_FALSE(pc->combat5e.Empty());
	Combat5e::SetSetting(*pc, Combat5e::OpportunityAttack, ActorCombat5e::Setting::Always);
	EXPECT_TRUE(pc->combat5e.Empty()) << "the default is not stored";
	// nobody answers for a creature the players don't control
	Combat5e::SetSetting(*enemy, shield, ActorCombat5e::Setting::Ask);
	EXPECT_EQ(Combat5e::GetSetting(*enemy, shield), ActorCombat5e::Setting::Always);
	Combat5e::SetSetting(*enemy, shield, ActorCombat5e::Setting::Never);
	EXPECT_EQ(Combat5e::GetSetting(*enemy, shield), ActorCombat5e::Setting::Never);

	// the command, from the actor's seat
	Command cmd(CommandVerb::ReactionSetting5e);
	cmd.actors.push_back(pc->GetGlobalID());
	cmd.text = "*OPPORT";
	cmd.ints[0] = 1;
	EXPECT_TRUE(ApplyCommand(*game, cmd));
	EXPECT_EQ(Combat5e::GetSetting(*pc, Combat5e::OpportunityAttack), ActorCombat5e::Setting::Never);
	cmd.ints[0] = 3;
	EXPECT_FALSE(ApplyCommand(*game, cmd)) << "no such setting";
	cmd.ints[0] = 0;
	cmd.text = "../x";
	EXPECT_FALSE(ApplyCommand(*game, cmd)) << "not a resref";
}

TEST_F(Combat5eTest, LeavingReachProvokesAnOpportunityAttack)
{
	SwitchOn();
	ASSERT_GT(Combat5e::MeleeReach(*enemy), 0u) << "the demo creature needs a melee weapon (or fists)";
	ASSERT_TRUE(Combat5e::InReach(*enemy, *pc, pc->Pos));
	ASSERT_FALSE(Combat5e::InReach(*enemy, *pc, Away()));
	EXPECT_EQ(Combat5e::Threateners(*pc), std::vector<Actor*> { enemy });

	// moving within reach provokes nothing
	Point old = pc->Pos;
	pc->SetPosition(Point(old.x - 2, old.y), false);
	ASSERT_TRUE(Combat5e::InReach(*enemy, *pc, pc->Pos));
	Combat5e::AfterStep(*pc, old);
	EXPECT_TRUE(Combat5e::HasReaction(*enemy));

	// leaving it does, once a round
	old = pc->Pos;
	pc->SetPosition(Away(), false);
	Combat5e::AfterStep(*pc, old);
	EXPECT_FALSE(Combat5e::HasReaction(*enemy)) << "the attack spent the reaction";
	EXPECT_EQ(enemy->combat5e.attackRound, 0u) << "an opportunity attack is not one of the round's attacks";
	pc->SetPosition(old, false);
	pc->SetPosition(Away(), false);
	Combat5e::AfterStep(*pc, old);

	// switched off by the host
	NextRound();
	game->rules5e.opportunityAttacks = false;
	pc->SetPosition(old, false);
	pc->SetPosition(Away(), false);
	Combat5e::AfterStep(*pc, old);
	EXPECT_TRUE(Combat5e::HasReaction(*enemy));
}

TEST_F(Combat5eTest, DisengageAndNeverProvokeNothing)
{
	SwitchOn();
	ASSERT_TRUE(Combat5e::InReach(*enemy, *pc, pc->Pos));
	const Point old = pc->Pos;

	Command disengage(CommandVerb::Disengage5e);
	disengage.actors.push_back(pc->GetGlobalID());
	ASSERT_TRUE(ApplyCommand(*game, disengage));
	EXPECT_TRUE(Combat5e::Disengaged(*pc));
	pc->SetPosition(Away(), false);
	Combat5e::AfterStep(*pc, old);
	EXPECT_TRUE(Combat5e::HasReaction(*enemy));

	// the next round it is over
	NextRound();
	EXPECT_FALSE(Combat5e::Disengaged(*pc));
	Combat5e::SetSetting(*enemy, Combat5e::OpportunityAttack, ActorCombat5e::Setting::Never);
	pc->SetPosition(old, false);
	pc->SetPosition(Away(), false);
	Combat5e::AfterStep(*pc, old);
	EXPECT_TRUE(Combat5e::HasReaction(*enemy)) << "never";
}

TEST_F(Combat5eTest, AskPausesUntilAnswered)
{
	SwitchOn();
	// the party member threatens the enemy that leaves
	ASSERT_TRUE(Combat5e::InReach(*pc, *enemy, enemy->Pos));
	Combat5e::SetSetting(*pc, Combat5e::OpportunityAttack, ActorCombat5e::Setting::Ask);
	const Point old = enemy->Pos;
	enemy->SetPosition(Away(), false);
	Combat5e::AfterStep(*enemy, old);
	ASSERT_EQ(game->reactionPrompts5e.size(), 1u);
	const ReactionPrompt5e prompt = game->reactionPrompts5e[0];
	EXPECT_EQ(prompt.actor, pc->GetGlobalID());
	EXPECT_EQ(prompt.source, enemy->GetGlobalID());
	EXPECT_EQ(prompt.reaction, Combat5e::OpportunityAttack);
	EXPECT_TRUE(Combat5e::HasReaction(*pc)) << "not taken yet";
	EXPECT_TRUE(game->IsPaused() || core->IsFreezed()) << "an auto-pause";

	// one question at a time per creature
	Combat5e::AfterStep(*enemy, old);
	EXPECT_EQ(game->reactionPrompts5e.size(), 1u);

	// the answer is a command of the reactor's seat: declining keeps the reaction
	Command answer(CommandVerb::Reaction5e);
	answer.actors.push_back(pc->GetGlobalID());
	answer.ints[0] = int32_t(prompt.id);
	answer.ints[1] = 0;
	EXPECT_TRUE(ApplyCommand(*game, answer));
	EXPECT_TRUE(game->reactionPrompts5e.empty());
	EXPECT_TRUE(Combat5e::HasReaction(*pc));
	EXPECT_FALSE(ApplyCommand(*game, answer)) << "already answered";

	// asked again and taken (the attacker still threatens)
	enemy->SetPosition(old, false);
	enemy->SetPosition(Away(), false);
	Combat5e::AfterStep(*enemy, old);
	ASSERT_EQ(game->reactionPrompts5e.size(), 1u);
	answer.ints[0] = int32_t(game->reactionPrompts5e[0].id);
	answer.ints[1] = 1;
	EXPECT_TRUE(ApplyCommand(*game, answer));
	EXPECT_FALSE(Combat5e::HasReaction(*pc));

	// a prompt the game ran past (unpaused) counts as declined
	NextRound();
	Combat5e::Ask(*game, *pc, Combat5e::OpportunityAttack, *enemy);
	ASSERT_EQ(game->reactionPrompts5e.size(), 1u);
	Combat5e::DropStalePrompts(*game);
	EXPECT_EQ(game->reactionPrompts5e.size(), 1u) << "the same tick";
	++game->RealTime;
	Combat5e::DropStalePrompts(*game);
	EXPECT_TRUE(game->reactionPrompts5e.empty());
}

TEST_F(Combat5eTest, CreaturesAvoidProvoking)
{
	SwitchOn();
	// another party member, far away: the enemy fights the one at hand instead of walking off
	Actor* far = live->SpawnActor(2, PathMapFlags::PC, Away());
	ASSERT_NE(far, nullptr);
	far->SetBase(IE_EA, EA_PC);
	far->RefreshEffects();
	ASSERT_TRUE(Combat5e::InReach(*pc, *enemy, enemy->Pos));
	EXPECT_EQ(Combat5e::AvoidProvoking(*enemy, far), pc);
	EXPECT_EQ(Combat5e::AvoidProvoking(*enemy, pc), nullptr) << "its target is at hand";
	EXPECT_EQ(Combat5e::AvoidProvoking(*pc, enemy), nullptr) << "players decide for themselves";
	// nobody threatening it: nothing to avoid
	EXPECT_EQ(Combat5e::AvoidProvoking(*far, pc), nullptr);
}

TEST_F(Combat5eTest, OneSlottedSpellPerRound)
{
	FifthEditionRules& rules = SwitchOn();
	// innates and cantrips never count; IsSlotted reads the SPL
	EXPECT_FALSE(Combat5e::IsSlotted(ResRef("nosuchsp")));
	pc->combat5e.slottedRound = Combat5e::Round();
	rules.oneSlottedSpell = false;
	EXPECT_FALSE(Combat5e::SlottedSpellBlocked(*pc, ResRef("nosuchsp")));
	// bonus-action spells are marked in 5espells.2da
	rules.spells[ResRef("tstbonus")].action = FifthEditionRules::SpellRules::Action::Bonus;
	EXPECT_TRUE(Combat5e::IsBonusActionSpell(ResRef("tstbonus")));
	EXPECT_FALSE(Combat5e::IsBonusActionSpell(ResRef("tstother")));
}

TEST_F(Combat5eTest, Concentration)
{
	FifthEditionRules& rules = SwitchOn();
	rules.concentration = true;
	const ResRef first = "tstconc1";
	const ResRef second = "tstconc2";
	rules.spells[first].concentration = true;
	rules.spells[second].concentration = true;
	EXPECT_EQ(Combat5e::ConcentrationDC(4), 10);
	EXPECT_EQ(Combat5e::ConcentrationDC(31), 15);

	// a lasting effect of the spell on the enemy (the demo maps few opcodes; it is not applied)
	static EffectRef damageRef = { "Damage", -1 };
	auto addEffect = [this](const ResRef& spell) {
		std::unique_ptr<Effect> fx = EffectQueue::CreateEffect(damageRef, 0, 0, FX_DURATION_INSTANT_LIMITED);
		ASSERT_NE(fx, nullptr);
		fx->Duration = game->GameTime + 1000;
		fx->SourceRef = spell;
		fx->CasterID = pc->GetGlobalID();
		enemy->fxqueue.AddEffect(std::move(fx));
	};
	auto liveEffects = [this](const ResRef& spell) {
		int count = 0;
		auto it = enemy->fxqueue.GetFirstEffect();
		while (const Effect* fx = enemy->fxqueue.GetNextEffect(it)) {
			if (fx->SourceRef == spell && fx->TimingMode == FX_DURATION_INSTANT_LIMITED) ++count;
		}
		return count;
	};
	Combat5e::NoteSpellCast(*pc, first);
	addEffect(first);
	EXPECT_EQ(pc->combat5e.concentration, first);
	EXPECT_EQ(liveEffects(first), 1);
	Combat5e::ExpireConcentration(*pc);
	EXPECT_EQ(pc->combat5e.concentration, first) << "its effect lasts";

	// a second concentration spell ends the first
	Combat5e::NoteSpellCast(*pc, second);
	addEffect(second);
	EXPECT_EQ(pc->combat5e.concentration, second);
	EXPECT_EQ(liveEffects(first), 0);
	EXPECT_EQ(liveEffects(second), 1);

	// damage no save can beat (DC 100) breaks it
	Combat5e::ConcentrationCheck(*pc, 200);
	EXPECT_TRUE(pc->combat5e.concentration.IsEmpty());
	EXPECT_EQ(liveEffects(second), 0);

	// with the switch off nothing is tracked
	rules.concentration = false;
	Combat5e::NoteSpellCast(*pc, first);
	EXPECT_TRUE(pc->combat5e.concentration.IsEmpty());
}

TEST_F(Combat5eTest, SpellAttackRollsAndCriticals)
{
	FifthEditionRules& rules = SwitchOn();
	const ResRef bolt = "tstbolt";
	rules.spells[bolt].attack = FifthEditionRules::SpellRules::Attack::Ranged;
	static EffectRef damageRef = { "Damage", -1 };
	int hits = 0, misses = 0, crits = 0;
	for (int i = 0; i < 300; ++i) {
		Projectile projectile;
		std::unique_ptr<Effect> fx = EffectQueue::CreateEffect(damageRef, 0, 0, FX_DURATION_INSTANT_PERMANENT);
		ASSERT_NE(fx, nullptr);
		fx->DiceThrown = 1;
		fx->DiceSides = 10;
		projectile.GetEffects().AddEffect(std::move(fx));
		const bool hit = Combat5e::ModifySpellProjectile(*pc, bolt, projectile, enemy->GetGlobalID());
		const EffectQueue& effects = projectile.GetEffects();
		if (!hit) {
			++misses;
			EXPECT_EQ(effects.GetEffectsCount(), 0u) << "a miss carries no effects";
			continue;
		}
		++hits;
		auto it = effects.GetFirstEffect();
		const Effect* landed = effects.GetNextEffect(it);
		ASSERT_NE(landed, nullptr);
		EXPECT_TRUE(landed->DiceThrown == 1 || landed->DiceThrown == 2);
		if (landed->DiceThrown == 2) ++crits;
	}
	EXPECT_GT(hits, 0);
	EXPECT_GT(misses, 0);
	EXPECT_GT(crits, 0) << "a natural 20 doubles the dice";
	EXPECT_LT(crits, hits);

	// unmarked spells roll nothing
	Projectile plain;
	EXPECT_TRUE(Combat5e::ModifySpellProjectile(*pc, ResRef("tstplain"), plain, enemy->GetGlobalID()));
}

TEST_F(Combat5eTest, UpcastingAddsDiceAndRepeats)
{
	FifthEditionRules& rules = SwitchOn();
	rules.upcasting = true;
	const ResRef burn = "tstburn";
	const ResRef missiles = "tstmiss";
	rules.spells[burn].upcastDice = 1;
	rules.spells[burn].upcastSides = 6;
	rules.spells[missiles].upcastRepeat = 1;
	static EffectRef damageRef = { "Damage", -1 };
	auto cast = [&](const ResRef& spell, Projectile& projectile) {
		std::unique_ptr<Effect> fx = EffectQueue::CreateEffect(damageRef, 0, 0, FX_DURATION_INSTANT_PERMANENT);
		fx->DiceThrown = 3;
		fx->DiceSides = 6;
		projectile.GetEffects().AddEffect(std::move(fx));
		Combat5e::ModifySpellProjectile(*pc, spell, projectile, 0);
	};

	Combat5e::SetUpcast(*pc, burn, 2);
	Projectile raised;
	cast(burn, raised);
	auto it = raised.GetEffects().GetFirstEffect();
	EXPECT_EQ(raised.GetEffects().GetNextEffect(it)->DiceThrown, 5u) << "3d6 + 1d6 per level";

	// only the spell it was set for
	Projectile other;
	cast(missiles, other);
	EXPECT_EQ(other.GetEffects().GetEffectsCount(), 1u);

	Combat5e::SetUpcast(*pc, missiles, 2);
	Projectile more;
	cast(missiles, more);
	EXPECT_EQ(more.GetEffects().GetEffectsCount(), 3u) << "one more missile per level";

	Combat5e::SetUpcast(*pc, ResRef(), 0);
	EXPECT_TRUE(pc->combat5e.upcastSpell.IsEmpty());
}

TEST_F(Combat5eTest, PreparedCastingSpendsAnySlotOfItsLevelOrAbove)
{
	FifthEditionRules& rules = SwitchOn();
	rules.upcasting = true;
	Spellbook& book = pc->spellbook;
	constexpr int wizard = IE_SPELL_TYPE_WIZARD;
	// a prepared caster: two first-level slots (detect, dummy prepared), one second-level slot (panic)
	book.SetMemorizableSpellsCount(2, wizard, 0, false);
	book.SetMemorizableSpellsCount(1, wizard, 1, false);
	auto prepare = [&book](const char* name, ieWord level) {
		auto known = MakeHolder<CREKnownSpell>();
		known->SpellResRef = ResRef(name);
		known->Level = level;
		known->Type = wizard;
		return book.MemorizeSpell(known, true);
	};
	ASSERT_TRUE(prepare("detect", 0));
	ASSERT_TRUE(prepare("dummy", 0));
	ASSERT_TRUE(prepare("panic", 1));
	const ResRef detect("detect");
	pc->InParty = 1;
	ASSERT_TRUE(book.IsPreparedBook(wizard));

	// detect's own slot is spent: another first-level slot casts it, then the second-level one (upcast by one)
	ASSERT_TRUE(book.HaveSpell(detect, HS_DEPLETE));
	EXPECT_FALSE(book.HaveSpell(detect, 0));
	EXPECT_EQ(book.ReadySlotsFrom(wizard, 0), 2);
	// the action bar still offers it, with the casts left
	SpellExtHeader info {};
	EXPECT_GT(book.FindSpellInfo(info, detect, 1 << wizard), 0) << "a spent prepared spell stays castable";
	EXPECT_EQ(info.count, 2u);
	EXPECT_TRUE(Combat5e::CanCastPrepared(*pc, detect));
	ASSERT_TRUE(Combat5e::CastPrepared(*pc, detect));
	EXPECT_EQ(book.ReadyCharges(wizard, 0), 0);
	EXPECT_EQ(book.ReadyCharges(wizard, 1), 1) << "the lowest slot first";
	EXPECT_TRUE(pc->combat5e.upcastSpell.IsEmpty());
	ASSERT_TRUE(Combat5e::CastPrepared(*pc, detect));
	EXPECT_EQ(book.ReadyCharges(wizard, 1), 0);
	EXPECT_EQ(pc->combat5e.upcastSpell, detect);
	EXPECT_EQ(pc->combat5e.upcastLevels, 1);
	EXPECT_FALSE(Combat5e::CanCastPrepared(*pc, detect)) << "no slot left";
	EXPECT_EQ(book.FindSpellInfo(info, detect, 1 << wizard), 0) << "nor on the action bar";
	Combat5e::SetUpcast(*pc, ResRef(), 0);

	// a slot never serves a lower level, an unprepared spell, a non-member or a game without the rule
	book.ChargeType(wizard);
	EXPECT_FALSE(Combat5e::CanCastPrepared(*pc, ResRef("sneak"))) << "not prepared";
	ASSERT_TRUE(book.HaveSpell(ResRef("panic"), HS_DEPLETE));
	EXPECT_FALSE(Combat5e::CanCastPrepared(*pc, ResRef("panic"))) << "first-level slots don't cast second-level spells";
	pc->InParty = 0;
	EXPECT_FALSE(Combat5e::CanCastPrepared(*pc, detect));
	pc->InParty = 1;
	rules.upcasting = false;
	EXPECT_FALSE(Combat5e::CanCastPrepared(*pc, detect));
	ASSERT_TRUE(book.HaveSpell(detect, HS_DEPLETE));
	EXPECT_EQ(book.FindSpellInfo(info, detect, 1 << wizard), 0) << "without the rule a spent spell is gone from the bar";
	pc->InParty = 0;
}

TEST_F(Combat5eTest, UpcastCommandCastsAPreparedSpellFromAHigherSlot)
{
	FifthEditionRules& rules = SwitchOn();
	rules.upcasting = true;
	rules.spells[ResRef("detect")].upcastDice = 1;
	rules.spells[ResRef("detect")].upcastSides = 6;
	rules.spells[ResRef("sneak")].upcastDice = 1;
	rules.spells[ResRef("sneak")].upcastSides = 6;
	Spellbook& book = pc->spellbook;
	constexpr int wizard = IE_SPELL_TYPE_WIZARD;
	book.SetMemorizableSpellsCount(1, wizard, 0, false);
	book.SetMemorizableSpellsCount(1, wizard, 2, false);
	for (const auto& entry : { std::make_pair("detect", 0), std::make_pair("panic", 2) }) {
		const char* name = entry.first;
		const int level = entry.second;
		auto known = MakeHolder<CREKnownSpell>();
		known->SpellResRef = ResRef(name);
		known->Level = ieWord(level);
		known->Type = wizard;
		ASSERT_TRUE(book.MemorizeSpell(known, true));
		book.GetSpellMemorization(wizard, unsigned(level))->knownSpells.push_back(known);
	}
	// sneak is in the book (known) but not prepared
	auto sneak = MakeHolder<CREKnownSpell>();
	sneak->SpellResRef = ResRef("sneak");
	sneak->Level = 0;
	sneak->Type = wizard;
	book.GetSpellMemorization(wizard, 0)->knownSpells.push_back(sneak);

	Command cmd(CommandVerb::Upcast5e);
	cmd.actors.push_back(pc->GetGlobalID());
	cmd.resref = ResRef("panic"); // the ready third-level slot to spend
	cmd.text = "detect";
	cmd.ints[0] = wizard;
	cmd.ints[1] = 2;
	cmd.ints[2] = 0;
	std::string reason;
	cmd.text = "sneak";
	EXPECT_FALSE(CheckPeerCommand(*game, cmd, &reason));
	EXPECT_EQ(reason, "the spell is not prepared at that level");
	// a spell with a row that doesn't grow with its slot (every player spell has a row: DISPEL)
	rules.spells[ResRef("dull")].dispel = true;
	cmd.text = "dull";
	EXPECT_FALSE(CheckPeerCommand(*game, cmd, &reason));
	EXPECT_EQ(reason, "a spell that doesn't grow with its slot");
	cmd.text = "nothing";
	EXPECT_FALSE(CheckPeerCommand(*game, cmd, &reason));
	EXPECT_EQ(reason, "not a spell of 5espells.2da");
	cmd.text = "detect";
	cmd.ints[1] = 9;
	EXPECT_FALSE(CheckPeerCommand(*game, cmd, &reason)) << "a slot level the caster doesn't have";
	cmd.ints[1] = 0;
	EXPECT_FALSE(CheckPeerCommand(*game, cmd, &reason)) << "not a higher slot";
	cmd.ints[1] = 2;
	cmd.ints[2] = -1;
	EXPECT_FALSE(CheckPeerCommand(*game, cmd, &reason));
	cmd.ints[2] = 0;
	cmd.ints[0] = 7;
	EXPECT_FALSE(CheckPeerCommand(*game, cmd, &reason)) << "book type";
	cmd.ints[0] = wizard;
	cmd.resref = ResRef("detect");
	EXPECT_FALSE(CheckPeerCommand(*game, cmd, &reason)) << "no ready memorisation of that name at the slot level";
	cmd.resref = ResRef("panic");
	ASSERT_TRUE(ApplyCommand(*game, cmd));
	EXPECT_EQ(book.ReadyCharges(wizard, 2), 0);
	EXPECT_EQ(book.ReadyCharges(wizard, 0), 1) << "the prepared spell's own slot stays";
	EXPECT_EQ(pc->combat5e.upcastSpell, ResRef("detect"));
	EXPECT_EQ(pc->combat5e.upcastLevels, 2);
	EXPECT_FALSE(ApplyCommand(*game, cmd)) << "the slot is spent";
	Combat5e::SetUpcast(*pc, ResRef(), 0);
}

TEST_F(Combat5eTest, SpellListsFollowTheFifthEditionLevels)
{
	FifthEditionRules& rules = SwitchOn();
	rules.spells[ResRef("SPWI306")].level = 2; // wizard Hold Person
	rules.spells[ResRef("SPWI701")].removed = true; // Spell Turning
	rules.spells[ResRef("SPWI304")].concentration = false; // a row without LEVEL
	EXPECT_FALSE(rules.ListedAtNameLevel(ResRef("SPWI306")));
	EXPECT_TRUE(rules.ListedAtNameLevel(ResRef("SPWI304")));
	EXPECT_TRUE(rules.ListedAtNameLevel(ResRef("SPWI305"))) << "no row";
	EXPECT_FALSE(rules.ListedAtNameLevel(ResRef("SPWI701")));
	EXPECT_TRUE(rules.SpellRemoved(ResRef("SPWI701")));
	EXPECT_EQ(rules.MovedTo(true, 2), std::vector<ResRef> { ResRef("SPWI306") });
	EXPECT_TRUE(rules.MovedTo(false, 2).empty()) << "a wizard spell isn't a priest's";
	EXPECT_TRUE(rules.MovedTo(true, 3).empty());
}

TEST_F(Combat5eTest, ReactionSpellOnHit)
{
	FifthEditionRules& rules = SwitchOn();
	const ResRef shield = "tstshld";
	auto& spell = rules.spells[shield];
	spell.action = FifthEditionRules::SpellRules::Action::Reaction;
	spell.trigger = FifthEditionRules::SpellRules::Trigger::Hit;
	spell.reactionAC = 5;
	// not ready: no reaction
	EXPECT_TRUE(Combat5e::ReadyReactionSpell(*pc, int(FifthEditionRules::SpellRules::Trigger::Hit)).IsEmpty());
	EXPECT_EQ(Combat5e::ReactToHit(*pc, *enemy, 1), 0);
	EXPECT_TRUE(Combat5e::HasReaction(*pc));
}

TEST_F(Combat5eTest, PerSaveAdvantage)
{
	FifthEditionRules& rules = game->rules5e;
	constexpr ieDword poisonState = 5;
	rules.advantageSaveTypeState[2] = int(poisonState); // death: poison
	EXPECT_EQ(rules.SaveAdvantage(*pc, 2), 0);
	pc->SetSpellState(poisonState);
	EXPECT_EQ(rules.SaveAdvantage(*pc, 2), 1);
	EXPECT_EQ(rules.SaveAdvantage(*pc, 0), 0) << "only against poison";
	rules.disadvantageSaveState = int(poisonState + 1);
	pc->SetSpellState(poisonState + 1);
	EXPECT_EQ(rules.SaveAdvantage(*pc, 2), 0) << "any advantage and any disadvantage cancel";
	EXPECT_EQ(rules.SaveAdvantage(*pc, 0), -1);
	pc->RefreshEffects();
}

TEST_F(Combat5eTest, ConditionsGiveAttackAdvantage)
{
	FifthEditionRules& rules = game->rules5e;
	EXPECT_EQ(rules.AttackAdvantage(*pc, enemy), 0);
	pc->SetBaseBit(IE_STATE_ID, STATE_BLIND, true);
	pc->RefreshEffects();
	EXPECT_EQ(rules.AttackAdvantage(*pc, enemy), 0) << "off without CONDITION_ADVANTAGE";
	rules.conditionAdvantage = true;
	EXPECT_EQ(rules.AttackAdvantage(*pc, enemy), -1) << "a blind attacker";
	enemy->SetBaseBit(IE_STATE_ID, STATE_SLEEP, true);
	enemy->RefreshEffects();
	EXPECT_EQ(rules.AttackAdvantage(*pc, enemy), 0) << "against a sleeper: cancelled";
	pc->SetBaseBit(IE_STATE_ID, STATE_BLIND, false);
	pc->RefreshEffects();
	EXPECT_EQ(rules.AttackAdvantage(*pc, enemy), 1);
	enemy->SetBaseBit(IE_STATE_ID, STATE_SLEEP, false);
	enemy->RefreshEffects();
	// a ranged attack with an enemy at hand
	ASSERT_TRUE(Combat5e::InReach(*enemy, *pc, pc->Pos));
	game->rules5e.actionEconomy = true;
	EXPECT_EQ(rules.AttackAdvantage(*pc, enemy, true), -1);
	EXPECT_EQ(rules.AttackAdvantage(*pc, enemy, false), 0);
}

TEST_F(Combat5eTest, HostOptions)
{
	FifthEditionRules::HostOptions options;
	EXPECT_TRUE(options.Set("ONE_SLOTTED_SPELL", 1));
	EXPECT_TRUE(options.Set("CHARACTER_LEVEL_CAP", 30));
	EXPECT_TRUE(options.Set("ABILITY_SCORES", 2));
	EXPECT_FALSE(options.Set("ABILITY_SCORES", 3));
	EXPECT_FALSE(options.Set("MULTICLASS_XP_PERCENT", 0));
	EXPECT_FALSE(options.Set("NO_SUCH_OPTION", 0));
	const std::string text = options.Encode();
	FifthEditionRules::HostOptions decoded;
	EXPECT_TRUE(decoded.Decode(text));
	EXPECT_EQ(decoded, options);
	FifthEditionRules::HostOptions untouched;
	EXPECT_FALSE(untouched.Decode("ONE_SLOTTED_SPELL=1;BOGUS=2"));
	EXPECT_EQ(untouched, FifthEditionRules::HostOptions()) << "nothing set from a bad text";
	EXPECT_FALSE(untouched.Decode("ONE_SLOTTED_SPELL=x"));
	EXPECT_TRUE(untouched.Decode(""));

	// the host's command sets the game's options and the rules follow
	game->rules5e.loaded = true;
	Command cmd(CommandVerb::GameOption5e);
	cmd.text = "OPPORTUNITY_ATTACKS";
	cmd.ints[0] = 1;
	cmd.seat = game->GetCommandQueue().hostSeat;
	EXPECT_TRUE(ApplyCommand(*game, cmd));
	EXPECT_TRUE(game->options5e.opportunityAttacks);
	EXPECT_TRUE(game->rules5e.opportunityAttacks);
	cmd.ints[0] = 7;
	EXPECT_FALSE(ApplyCommand(*game, cmd)) << "out of range";
	// another seat may not
	cmd.ints[0] = 0;
	cmd.seat = uint8_t(game->GetCommandQueue().hostSeat + 1);
	std::string reason;
	EXPECT_FALSE(CheckPeerCommand(*game, cmd, &reason));
	EXPECT_FALSE(ApplyCommand(*game, cmd));
	EXPECT_TRUE(game->options5e.opportunityAttacks);
}

TEST_F(Combat5eTest, StateIsHashedOnlyWhenUsed)
{
	const uint64_t before = ComputeStateHash(*game);
	SwitchOn();
	game->rules5e.loaded = false;
	EXPECT_EQ(ComputeStateHash(*game), before) << "switches are not state; unused tokens hash nothing";
	Combat5e::UseReaction(*pc);
	const uint64_t used = ComputeStateHash(*game);
	EXPECT_NE(used, before);
	pc->combat5e = ActorCombat5e();
	EXPECT_EQ(ComputeStateHash(*game), before);
	game->rules5e.loaded = true;
	EXPECT_NE(ComputeStateHash(*game), before) << "a 5e game hashes its host options";
}

TEST_F(Combat5eTest, SidecarKeepsOptionsPromptsAndPartyState)
{
	FifthEditionRules& rules = SwitchOn();
	// the sidecar keeps party members by their place (area actors by ID, applied with the area)
	Actor* member = game->GetPC(0, false);
	bool joined = false;
	if (!member) {
		member = gamedata->GetCreature(ResRef("protagon"));
		ASSERT_NE(member, nullptr);
		game->JoinParty(member, JP_JOIN);
		joined = true;
	}
	Actor* pc = member;
	Combat5e::UseBonusAction(*pc);
	Combat5e::SetSetting(*pc, Combat5e::OpportunityAttack, ActorCombat5e::Setting::Never);
	pc->combat5e.concentration = "tstconc1";
	FifthEditionRules::HostOptions options = game->options5e;
	options.Set("ONE_SLOTTED_SPELL", 1);
	options.Set("CHARACTER_LEVEL_CAP", 12);
	game->SetHostOptions5e(options);
	Combat5e::Ask(*game, *pc, Combat5e::OpportunityAttack, *enemy);
	ASSERT_EQ(game->reactionPrompts5e.size(), 1u);
	const ActorCombat5e state = pc->combat5e;
	const std::vector<ReactionPrompt5e> prompts = game->reactionPrompts5e;
	const uint32_t nextPrompt = game->nextReactionPrompt5e;

	const path_t folder = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-combat5e-{}", getpid()));
	DelTree(folder, false);
	ASSERT_TRUE(MakeDirectories(folder));
	ASSERT_TRUE(SimulationSave::Write(folder, *game));

	pc->combat5e = ActorCombat5e();
	game->reactionPrompts5e.clear();
	game->nextReactionPrompt5e = 1;
	game->SetHostOptions5e(FifthEditionRules::HostOptions());
	EXPECT_FALSE(rules.oneSlottedSpell);
	SimulationSave::ApplyRulesState(folder, *game);
	EXPECT_EQ(pc->combat5e, state);
	EXPECT_EQ(game->options5e, options);
	EXPECT_TRUE(game->rules5e.oneSlottedSpell);
	ASSERT_EQ(game->reactionPrompts5e.size(), prompts.size());
	EXPECT_EQ(game->reactionPrompts5e[0].id, prompts[0].id);
	EXPECT_EQ(game->reactionPrompts5e[0].reaction, prompts[0].reaction);
	EXPECT_EQ(game->nextReactionPrompt5e, nextPrompt);
	DelTree(folder, false);
	RemoveDirectory(folder);
	pc->combat5e = ActorCombat5e();
	if (joined) game->LeaveParty(pc);
}

// --- class features (core/Features5e.h) ---

TEST_F(Combat5eTest, PoolsCostsAndRests)
{
	FifthEditionRules& rules = SwitchOn();
	pc->classLevels5e.Set(20, 5); // a monk
	ASSERT_EQ(Features5e::ClassLevel(*pc, 20), 5) << "the monk's class level";
	EXPECT_EQ(Features5e::PoolMax(*pc, ResRef("FOCUS")), 0) << "no pools without 5epools.2da";

	FifthEditionRules::PoolRules focus;
	focus.name = "FOCUS";
	focus.classID = 20;
	focus.fromLevel = 2;
	focus.perLevel = true;
	focus.shortRest = true;
	rules.pools.push_back(focus);
	const ResRef flurry = "tstflur";
	rules.spells[flurry].costPool = "FOCUS";
	rules.spells[flurry].cost = 2;
	const ResRef rest = "tstrest";
	rules.spells[rest].shortRest = true;

	EXPECT_EQ(Features5e::PoolMax(*pc, focus.name), 5);
	EXPECT_EQ(Features5e::PoolLeft(*pc, focus.name), 5);
	EXPECT_TRUE(pc->combat5e.FeaturesEmpty());
	const uint64_t before = ComputeStateHash(*game);
	EXPECT_TRUE(Features5e::CanPay(*pc, flurry));
	Features5e::SpellReleased(*pc, flurry);
	Features5e::SpellReleased(*pc, flurry);
	EXPECT_EQ(Features5e::PoolLeft(*pc, focus.name), 1);
	EXPECT_FALSE(Features5e::CanPay(*pc, flurry)) << "2 points, 1 left";
	EXPECT_NE(ComputeStateHash(*game), before) << "spent points are hashed";

	Features5e::SpellApplied(*pc, rest);
	EXPECT_EQ(Features5e::PoolLeft(*pc, focus.name), 5) << "a REST SHORT spell refills short-rest pools";
	EXPECT_EQ(ComputeStateHash(*game), before) << "nothing spent hashes as before";

	// long-rest pools wait for the long rest
	rules.pools.back().shortRest = false;
	Features5e::SpellReleased(*pc, flurry);
	Features5e::SpellApplied(*pc, rest);
	EXPECT_EQ(Features5e::PoolLeft(*pc, focus.name), 3);
	pc->Rest(8);
	EXPECT_EQ(Features5e::PoolLeft(*pc, focus.name), 5);

	// a level 1 monk has no Focus yet
	pc->classLevels5e.Set(20, 1);
	EXPECT_EQ(Features5e::PoolMax(*pc, focus.name), 0);
	EXPECT_FALSE(Features5e::CanPay(*pc, flurry));
	pc->classLevels5e.Set(20, 0);
	pc->combat5e = ActorCombat5e();
}

TEST_F(Combat5eTest, FeatureStateIsSaved)
{
	FifthEditionRules& rules = SwitchOn();
	FifthEditionRules::PoolRules sorcery;
	sorcery.name = "SORCERY";
	sorcery.classID = 19;
	sorcery.perLevel = true;
	rules.pools.push_back(sorcery);
	Actor* member = game->GetPC(0, false);
	bool joined = false;
	if (!member) {
		member = gamedata->GetCreature(ResRef("protagon"));
		ASSERT_NE(member, nullptr);
		game->JoinParty(member, JP_JOIN);
		joined = true;
	}
	member->combat5e.poolsUsed[sorcery.name] = 2;
	member->combat5e.metamagic = FifthEditionRules::Quickened;
	const ActorCombat5e state = member->combat5e;
	const path_t folder = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-features5e-{}", getpid()));
	DelTree(folder, false);
	ASSERT_TRUE(MakeDirectories(folder));
	ASSERT_TRUE(SimulationSave::Write(folder, *game));
	member->combat5e = ActorCombat5e();
	SimulationSave::ApplyRulesState(folder, *game);
	EXPECT_EQ(member->combat5e, state);
	DelTree(folder, false);
	RemoveDirectory(folder);
	member->combat5e = ActorCombat5e();
	if (joined) game->LeaveParty(member);
}

TEST_F(Combat5eTest, MetamagicQuickensTheNextSlottedSpell)
{
	FifthEditionRules& rules = SwitchOn();
	const ResRef quicken = "tstquik";
	rules.spells[quicken].metamagic = FifthEditionRules::Quickened;
	const ResRef slotted = "spwi112"; // a wizard spell of the demo data
	Features5e::SpellReleased(*pc, quicken);
	EXPECT_EQ(pc->combat5e.metamagic, FifthEditionRules::Quickened);
	EXPECT_FALSE(Features5e::CanPay(*pc, quicken)) << "one metamagic at a time";
	if (Combat5e::IsSlotted(slotted)) {
		EXPECT_TRUE(Features5e::Quickened(*pc, slotted));
		Features5e::SpellReleased(*pc, slotted);
		EXPECT_EQ(pc->combat5e.metamagic, 0) << "spent by the slotted spell";
	}
	EXPECT_FALSE(Features5e::Quickened(*pc, quicken)) << "not a slotted spell";
	pc->combat5e = ActorCombat5e();
}

TEST_F(Combat5eTest, BeamsAddAndMarkDamage)
{
	FifthEditionRules& rules = SwitchOn();
	const ResRef blast = "tstblst";
	auto& spell = rules.spells[blast];
	spell.attack = FifthEditionRules::SpellRules::Attack::Ranged;
	spell.beamLevels = { 5, 11, 17 };
	pc->SetBase(IE_LEVEL, 11);
	pc->SetBase(IE_CLASS, 19);
	EXPECT_EQ(Features5e::Beams(*pc, spell), 3);
	pc->SetBase(IE_LEVEL, 4);
	EXPECT_EQ(Features5e::Beams(*pc, spell), 1);
	pc->SetBase(IE_LEVEL, 17);
	EXPECT_EQ(Features5e::Beams(*pc, spell), 4);

	static EffectRef damageRef = { "Damage", -1 };
	size_t most = 0;
	for (int i = 0; i < 200; ++i) {
		Projectile projectile;
		std::unique_ptr<Effect> fx = EffectQueue::CreateEffect(damageRef, 0, 0, FX_DURATION_INSTANT_PERMANENT);
		fx->DiceThrown = 1;
		fx->DiceSides = 10;
		projectile.GetEffects().AddEffect(std::move(fx));
		if (Combat5e::ModifySpellProjectile(*pc, blast, projectile, enemy->GetGlobalID())) {
			most = std::max(most, projectile.GetEffects().GetEffectsCount());
		}
	}
	EXPECT_EQ(most, 4u) << "each beam that hits carries its own damage";

	// Hex: the caster's mark on the target adds its dice
	const ResRef hex = "tsthex";
	rules.spells[hex].markDice = 1;
	rules.spells[hex].markSides = 6;
	EXPECT_EQ(Features5e::MarkDamage(*pc, *enemy), 0);
	std::unique_ptr<Effect> mark = EffectQueue::CreateEffect(damageRef, 0, 0, FX_DURATION_INSTANT_LIMITED);
	mark->SourceRef = hex;
	mark->CasterID = pc->GetGlobalID();
	mark->Duration = 1000;
	mark->Parameter1 = 0;
	enemy->fxqueue.AddEffect(std::move(mark));
	for (int i = 0; i < 20; ++i) {
		const int extra = Features5e::MarkDamage(*pc, *enemy);
		EXPECT_GE(extra, 1);
		EXPECT_LE(extra, 6);
	}
	EXPECT_EQ(Features5e::MarkDamage(*enemy, *pc), 0) << "only the caster's own mark";
}

TEST_F(Combat5eTest, UnarmoredDefenseAndDeflect)
{
	FifthEditionRules& rules = SwitchOn();
	pc->classLevels5e.Set(20, 3);
	pc->SetBase(IE_WIS, 16);
	pc->SetBase(IE_DEX, 14);
	pc->RefreshEffects();
	EXPECT_EQ(Features5e::UnarmoredBonus(*pc), 0) << "no class columns, no bonus";
	rules.classes[20].unarmoredStat = IE_WIS;
	rules.classes[20].deflectLevel = 3;
	EXPECT_EQ(Features5e::UnarmoredBonus(*pc), 3);
	const int before = pc->AC.GetTotal();
	pc->RefreshEffects();
	EXPECT_EQ(pc->AC.GetTotal(), before - 3) << "descending AC: 3 better";

	// Deflect Attacks: the reaction takes 1d10 + DEX + level off, once a round
	const int reduced = Features5e::Deflect(*pc, *enemy, 100);
	EXPECT_GE(reduced, 1 + 2 + 3);
	EXPECT_LE(reduced, 10 + 2 + 3);
	EXPECT_EQ(Features5e::Deflect(*pc, *enemy, 100), 0) << "the reaction is spent";
	NextRound();
	Combat5e::SetSetting(*pc, Features5e::DeflectAttacks, ActorCombat5e::Setting::Never);
	EXPECT_EQ(Features5e::Deflect(*pc, *enemy, 100), 0);
	pc->combat5e = ActorCombat5e();
	rules.classes.erase(20);
	pc->classLevels5e.Set(20, 0);
	pc->RefreshEffects();
}

TEST_F(Combat5eTest, FeatureChoicesAtLevelUp)
{
	FifthEditionRules& rules = SwitchOn();
	pc->classLevels5e.Set(19, 1); // a sorcerer
	const ieDword oldClass = pc->GetBase(IE_CLASS);
	pc->SetBase(IE_CLASS, 1); // a wizard's spell book, for the demo's wizard spells
	EXPECT_TRUE(Features5e::FeatureChoices(*pc).empty()) << "nothing to choose without 5epicks.2da";

	FifthEditionRules::ChoiceGroup metamagic;
	metamagic.name = "METAMAGIC";
	metamagic.classID = 19;
	metamagic.picks = { 0, 1 }; // none at 1, one from 2 on
	rules.choiceGroups.push_back(metamagic);
	FifthEditionRules::ChoiceOption innate; // learnt (the demo's wizard spells stand in for the options)
	innate.option = "spwi112";
	innate.group = "METAMAGIC";
	innate.innate = true;
	rules.choiceOptions.push_back(innate);
	FifthEditionRules::ChoiceOption later = innate;
	later.option = "spwi110";
	later.level = 5;
	rules.choiceOptions.push_back(later);

	EXPECT_TRUE(Features5e::FeatureChoices(*pc).empty()) << "no pick at level 1";
	std::string reason;
	EXPECT_FALSE(Features5e::CanChooseFeature(*pc, innate.option, &reason));
	EXPECT_EQ(reason, "no choice left");

	pc->classLevels5e.Set(19, 2);
	auto choices = Features5e::FeatureChoices(*pc);
	ASSERT_EQ(choices.size(), 1u);
	EXPECT_EQ(choices[0].group, "METAMAGIC");
	EXPECT_EQ(choices[0].pending, 1);
	ASSERT_EQ(choices[0].options.size(), 1u) << "the level 5 option waits";
	EXPECT_EQ(choices[0].options[0], innate.option);
	EXPECT_FALSE(Features5e::CanChooseFeature(*pc, later.option, &reason));
	EXPECT_EQ(reason, "class level too low");
	EXPECT_FALSE(Features5e::CanChooseFeature(*pc, ResRef("spwi113"), &reason)) << "not an option";

	// the command: refused for a non-option, taken once
	Command cmd(CommandVerb::ChooseFeature5e);
	cmd.actors.push_back(pc->GetGlobalID());
	cmd.seat = uint8_t(game->GetCommandQueue().hostSeat + 1);
	cmd.text = "../x";
	EXPECT_FALSE(CheckPeerCommand(*game, cmd, &reason)) << "not a resource name";
	cmd.text = "spwi110";
	EXPECT_FALSE(CheckPeerCommand(*game, cmd, &reason));
	EXPECT_EQ(reason, "class level too low");
	cmd.text = "spwi112";
	EXPECT_TRUE(CheckPeerCommand(*game, cmd, &reason)) << reason;
	cmd.seat = game->GetCommandQueue().hostSeat;
	EXPECT_FALSE(ApplyCommand(*game, cmd)) << "the demo has no such spell: nothing taken";
	EXPECT_EQ(Features5e::FeatureChoices(*pc).size(), 1u);

	// an APPLY option is had while its spell's effects are on the character (Agonizing Blast's state)
	rules.choiceOptions[0].innate = false;
	static EffectRef damageRef = { "Damage", -1 };
	std::unique_ptr<Effect> fx = EffectQueue::CreateEffect(damageRef, 0, 0, FX_DURATION_INSTANT_LIMITED);
	ASSERT_NE(fx, nullptr);
	fx->Duration = game->GameTime + 1000;
	fx->SourceRef = innate.option;
	pc->fxqueue.AddEffect(std::move(fx));
	EXPECT_TRUE(Features5e::HasFeature(*pc, rules.choiceOptions[0]));
	EXPECT_TRUE(Features5e::FeatureChoices(*pc).empty()) << "the level's one pick is made";
	EXPECT_FALSE(CheckPeerCommand(*game, cmd, &reason));
	EXPECT_EQ(reason, "already chosen");
	pc->classLevels5e.Set(19, 5);
	ASSERT_EQ(Features5e::FeatureChoices(*pc).size(), 0u) << "still one pick at level 5";
	rules.choiceGroups[0].picks.push_back(2);
	pc->classLevels5e.Set(19, 3);
	EXPECT_EQ(Features5e::FeatureChoices(*pc).size(), 0u) << "the last count holds on, but the other option needs level 5";
	pc->classLevels5e.Set(19, 5);
	ASSERT_EQ(Features5e::FeatureChoices(*pc).size(), 1u);
	EXPECT_EQ(Features5e::FeatureChoices(*pc)[0].options.at(0), later.option);
	pc->fxqueue.RemoveAllEffects(innate.option);

	pc->SetBase(IE_CLASS, oldClass);
	pc->classLevels5e.Set(19, 0);
}

// --- the 2024 classes (core/Features5e.h: pools' 2024 forms, grants, Rage, Sneak Attack, smites, saves) ---

TEST_F(Combat5eTest, PoolForms2024)
{
	FifthEditionRules& rules = SwitchOn();
	pc->classLevels5e.Set(2, 3); // a fighter (barbarian) 3
	pc->SetBase(IE_CHR, 16);
	pc->RefreshEffects();
	FifthEditionRules::PoolRules rage;
	rage.name = "RAGE";
	rage.classID = 2;
	rage.byLevel = { 2, 2, 3, 3, 3, 4 };
	rage.shortOne = true;
	rules.pools.push_back(rage);
	FifthEditionRules::PoolRules inspire;
	inspire.name = "INSPIRE";
	inspire.classID = 2;
	inspire.abilityStat = IE_CHR;
	inspire.shortRest = true;
	inspire.shortFrom = 5;
	rules.pools.push_back(inspire);
	FifthEditionRules::PoolRules hands;
	hands.name = "LAYHAND";
	hands.classID = 2;
	hands.perLevelTimes = 5;
	rules.pools.push_back(hands);
	FifthEditionRules::PoolRules superior;
	superior.name = "SUPERIOR";
	superior.classID = 2;
	superior.fixed = 4;
	superior.perLevel = false;
	superior.needs = "tstbtm";
	rules.pools.push_back(superior);

	EXPECT_EQ(Features5e::PoolMax(*pc, rage.name), 3) << "by class level";
	pc->classLevels5e.Set(2, 9);
	EXPECT_EQ(Features5e::PoolMax(*pc, rage.name), 4) << "the last count goes on";
	EXPECT_EQ(Features5e::PoolMax(*pc, inspire.name), 3) << "the CHA modifier";
	EXPECT_EQ(Features5e::PoolMax(*pc, hands.name), 45) << "5 x the level";
	EXPECT_EQ(Features5e::PoolMax(*pc, superior.name), 0) << "only with the subclass";

	// REST ONE: a short rest gives one back; SHORT:5 refills from class level 5
	pc->combat5e.poolsUsed[rage.name] = 3;
	pc->combat5e.poolsUsed[inspire.name] = 2;
	Features5e::ShortRest(*pc);
	EXPECT_EQ(Features5e::PoolLeft(*pc, rage.name), 2);
	EXPECT_EQ(Features5e::PoolLeft(*pc, inspire.name), 3);
	pc->classLevels5e.Set(2, 4);
	pc->combat5e.poolsUsed[inspire.name] = 2;
	Features5e::ShortRest(*pc);
	EXPECT_EQ(Features5e::PoolLeft(*pc, inspire.name), 1) << "a long rest's before level 5";

	// a COST in a pool the tables don't have is no cost (5espells.2da without component 90)
	const ResRef shape = "tstshap";
	rules.spells[shape].costPool = "NOPOOL";
	rules.spells[shape].cost = 1;
	EXPECT_TRUE(Features5e::CanPay(*pc, shape));
	// Lay on Hands: HEAL POOL needs a point left
	const ResRef layOn = "tstlay";
	rules.spells[layOn].costPool = hands.name;
	rules.spells[layOn].poolHeal = true;
	pc->combat5e.poolsUsed[hands.name] = 19; // 4 x 5 = 20 points
	EXPECT_TRUE(Features5e::CanPay(*pc, layOn));
	pc->combat5e.poolsUsed[hands.name] = 20;
	EXPECT_FALSE(Features5e::CanPay(*pc, layOn));
	pc->combat5e = ActorCombat5e();
	pc->classLevels5e.Set(2, 0);
}

TEST_F(Combat5eTest, GrantsAndKitSubclasses)
{
	FifthEditionRules& rules = SwitchOn();
	pc->classLevels5e.Set(4, 2); // a rogue 2
	FifthEditionRules::Grant grant;
	grant.spell = "tstarch";
	grant.classID = 4;
	grant.level = 3;
	rules.grants.push_back(grant);
	EXPECT_FALSE(Features5e::GrantDue(*pc, grant.spell)) << "level 3";
	pc->classLevels5e.Set(4, 3);
	EXPECT_TRUE(Features5e::GrantDue(*pc, grant.spell));
	rules.grants.back().kit = "SWASHBUCKLER";
	EXPECT_FALSE(Features5e::GrantDue(*pc, grant.spell)) << "only for that kit";
	rules.grants.back().kit = "!SWASHBUCKLER|ASSASIN";
	EXPECT_TRUE(Features5e::GrantDue(*pc, grant.spell)) << "any kit but those";
	rules.grants.back().needs = "tstnone";
	EXPECT_FALSE(Features5e::GrantDue(*pc, grant.spell)) << "only with the option it needs";
	rules.grants.back().needs = ResRef();

	// a subclass the kit gives counts as chosen: the level-up screen asks for none
	FifthEditionRules::ChoiceGroup archetype;
	archetype.name = "ROGUEARC";
	archetype.classID = 4;
	archetype.picks = { 0, 0, 1 };
	rules.choiceGroups.push_back(archetype);
	FifthEditionRules::ChoiceOption option;
	option.option = grant.spell;
	option.group = archetype.name;
	option.level = 3;
	rules.choiceOptions.push_back(option);
	FifthEditionRules::ChoiceOption other = option;
	other.option = "tstthf";
	rules.choiceOptions.push_back(other);
	EXPECT_TRUE(Features5e::FeatureChoices(*pc).empty()) << "the kit's subclass";
	rules.grants.clear();
	ASSERT_EQ(Features5e::FeatureChoices(*pc).size(), 1u);
	EXPECT_EQ(Features5e::FeatureChoices(*pc)[0].options.size(), 2u);
	pc->classLevels5e.Set(4, 0);
}

TEST_F(Combat5eTest, RageSneakAttackAndSmite)
{
	FifthEditionRules& rules = SwitchOn();
	WeaponInfo finesse;
	finesse.wflags = WEAPON_MELEE | WEAPON_FINESSE;
	WeaponInfo heavy;
	heavy.wflags = WEAPON_MELEE;
	const uint8_t first = Features5e::FirstAttackOfRound;
	EXPECT_EQ(Features5e::ClassHit(*pc, *enemy, finesse, 5, first, 1, false), 5) << "no class columns, nothing more";

	// Rage: +2 melee damage while raging (+3 at 9, +4 at 16)
	rules.classes[2].rageLevel = 1;
	rules.namedStates["RAGE"] = 177;
	pc->classLevels5e.Set(2, 9);
	EXPECT_EQ(Features5e::RageDamage(*pc), 0) << "not raging";
	pc->SetSpellState(177);
	EXPECT_EQ(Features5e::RageDamage(*pc), 3);
	EXPECT_EQ(Features5e::ClassHit(*pc, *enemy, heavy, 5, 0, 0, false), 8);
	pc->classLevels5e.Set(2, 0);
	EXPECT_EQ(Features5e::RageDamage(*pc), 0);

	// Sneak Attack: ceil(level / 2) d6 with a finesse weapon and advantage, once a round (doubled on a critical)
	rules.classes[4].sneakLevel = 1;
	pc->classLevels5e.Set(4, 5);
	EXPECT_EQ(Features5e::SneakAttackDice(*pc), 3);
	for (int i = 0; i < 20; ++i) {
		const int hit = Features5e::ClassHit(*pc, *enemy, finesse, 5, first, 1, false);
		EXPECT_GE(hit, 5 + 3);
		EXPECT_LE(hit, 5 + 18);
	}
	EXPECT_EQ(Features5e::ClassHit(*pc, *enemy, finesse, 5, 0, 1, false), 5) << "once a round";
	EXPECT_EQ(Features5e::ClassHit(*pc, *enemy, heavy, 5, first, 1, false), 5) << "not with a heavy weapon";
	EXPECT_EQ(Features5e::ClassHit(*pc, *enemy, finesse, 5, first, 0, false), 5) << "no advantage, no ally next to it";
	EXPECT_EQ(Features5e::ClassHit(*pc, *enemy, finesse, 5, first, -1, false), 5) << "never with disadvantage";
	int most = 0;
	for (int i = 0; i < 200; ++i) most = std::max(most, Features5e::ClassHit(*pc, *enemy, finesse, 0 + 1, first, 1, true));
	EXPECT_GT(most, 1 + 18) << "a critical doubles the dice";

	// Divine Smite: the next hit after the spell, its effects gone with it
	pc->classLevels5e.Set(4, 0);
	const ResRef smite = "tstsmit";
	rules.spells[smite].nextHitDice = 2;
	rules.spells[smite].nextHitSides = 8;
	static EffectRef damageRef = { "Damage", -1 }; // any effect of the spell: the demo has no State:Set
	std::unique_ptr<Effect> fx = EffectQueue::CreateEffect(damageRef, 0, 0, FX_DURATION_INSTANT_LIMITED);
	ASSERT_NE(fx, nullptr);
	fx->Duration = game->GameTime + 1000;
	fx->SourceRef = smite;
	pc->fxqueue.AddEffect(std::move(fx));
	const int smitten = Features5e::ClassHit(*pc, *enemy, heavy, 5, 0, 0, false);
	EXPECT_GE(smitten, 5 + 2);
	EXPECT_LE(smitten, 5 + 16);
	EXPECT_EQ(pc->fxqueue.HasSource(smite), nullptr) << "spent";
	EXPECT_EQ(Features5e::ClassHit(*pc, *enemy, heavy, 5, 0, 0, false), 5);

	rules.classes.clear();
	rules.namedStates.clear();
	pc->RefreshEffects();
}

TEST_F(Combat5eTest, UncannyDodgeEvasionIndomitableInspirationAura)
{
	FifthEditionRules& rules = SwitchOn();
	// Uncanny Dodge: the reaction halves a hit, once a round
	rules.classes[4].uncannyLevel = 5;
	rules.classes[4].evasionLevel = 7;
	pc->classLevels5e.Set(4, 4);
	EXPECT_EQ(Features5e::UncannyDodge(*pc, 20), 0) << "level 5";
	pc->classLevels5e.Set(4, 7);
	EXPECT_EQ(Features5e::UncannyDodge(*pc, 20), 10);
	EXPECT_EQ(Features5e::UncannyDodge(*pc, 20), 0) << "the reaction is spent";
	NextRound();
	Combat5e::SetSetting(*pc, Features5e::UncannyDodgeKey, ActorCombat5e::Setting::Never);
	EXPECT_EQ(Features5e::UncannyDodge(*pc, 20), 0);

	// Evasion: DEX (breath) saves for half: none on a save, half on a failure
	EXPECT_EQ(Features5e::EvasionDamage(*pc, 2, true, 20), 0);
	EXPECT_EQ(Features5e::EvasionDamage(*pc, 2, false, 20), 10);
	EXPECT_EQ(Features5e::EvasionDamage(*pc, 1, true, 20), -1) << "not a DEX save";
	EXPECT_EQ(Features5e::EvasionDamage(*enemy, 2, true, 20), -1) << "not a rogue";

	// Indomitable: a pool point rerolls a failed save with the class level added
	FifthEditionRules::PoolRules indomitable;
	indomitable.name = "INDOMIT";
	indomitable.classID = 2;
	indomitable.fromLevel = 9;
	indomitable.fixed = 1;
	indomitable.perLevel = false;
	rules.pools.push_back(indomitable);
	rules.classes[2].rerollPool = indomitable.name;
	pc->classLevels5e.Set(2, 9);
	int bonus = 0;
	EXPECT_TRUE(Features5e::RerollSave(*pc, bonus));
	EXPECT_EQ(bonus, 9);
	EXPECT_FALSE(Features5e::RerollSave(*pc, bonus)) << "once per long rest";

	// Bardic Inspiration: the bard's die (d10 at level 10), spent by the roll it is added to
	rules.classes[5].inspireLevel = 1;
	rules.namedStates["INSPIRED"] = 192;
	enemy->classLevels5e.Set(5, 10);
	EXPECT_EQ(Features5e::InspirationDie(*pc, false), 0) << "not inspired";
	static EffectRef stateRef = { "State:Set", -1 };
	std::unique_ptr<Effect> fx = EffectQueue::CreateEffect(stateRef, 0, 192, FX_DURATION_INSTANT_LIMITED);
	// (the demo data has no State:Set: the real-data tests cover it there)
	if (fx) {
		fx->Duration = game->GameTime + 1000;
		fx->SourceRef = "tstinsp";
		fx->CasterID = enemy->GetGlobalID();
		fx->IsVariable = 1;
		pc->fxqueue.AddEffect(std::move(fx));
		pc->SetSpellState(192);
		EXPECT_EQ(Features5e::InspirationDie(*pc, false), 10);
		const int roll = Features5e::InspirationDie(*pc, true);
		EXPECT_GE(roll, 1);
		EXPECT_LE(roll, 10);
		EXPECT_EQ(pc->fxqueue.HasSource(ResRef("tstinsp")), nullptr) << "spent";
	}

	// Aura of Protection: the paladin's CHA modifier on its and its allies' saves (not its enemies')
	rules.namedStates["AURA_PROTECTION"] = 191;
	pc->SetBase(IE_CHR, 16);
	pc->RefreshEffects();
	EXPECT_EQ(Features5e::SaveBonus(*pc), 0);
	pc->SetSpellState(191);
	EXPECT_EQ(Features5e::SaveBonus(*pc), 3);
	EXPECT_EQ(Features5e::SaveBonus(*enemy), 0) << "an enemy next to the paladin";

	pc->combat5e = ActorCombat5e();
	pc->classLevels5e.Set(2, 0);
	pc->classLevels5e.Set(4, 0);
	enemy->classLevels5e.Set(5, 0);
	rules.classes.clear();
	rules.namedStates.clear();
	pc->RefreshEffects();
}
TEST_F(Combat5eTest, FreePreparationHotlistAndSlotPool)
{
	FifthEditionRules& rules = SwitchOn();
	rules.upcasting = true;
	rules.freePreparation = true;
	Spellbook& book = pc->spellbook;
	constexpr int wizard = IE_SPELL_TYPE_WIZARD;
	// two first-level slots, one second-level slot; the spellbook: detect, sneak, dummy (1st), panic (2nd)
	book.SetMemorizableSpellsCount(2, wizard, 0, false);
	book.SetMemorizableSpellsCount(1, wizard, 1, false);
	for (const auto& entry : { std::make_pair("detect", 0), std::make_pair("sneak", 0), std::make_pair("dummy", 0), std::make_pair("panic", 1) }) {
		auto known = MakeHolder<CREKnownSpell>();
		known->SpellResRef = ResRef(entry.first);
		known->Level = ieWord(entry.second);
		known->Type = wizard;
		book.GetSpellMemorization(wizard, unsigned(entry.second))->knownSpells.push_back(known);
	}
	const ResRef detect("detect");
	const ResRef sneak("sneak");
	const ResRef dummy("dummy");
	pc->InParty = 0;
	EXPECT_FALSE(book.FreePrepared(wizard)) << "not a party member";
	pc->InParty = 1;
	ASSERT_TRUE(book.FreePrepared(wizard));
	EXPECT_FALSE(book.FreePrepared(IE_SPELL_TYPE_INNATE));
	// a book without slots isn't a caster's (a wizard's priest book holding a feat's Bless): it memorises as before
	std::vector<std::pair<ieWord, ieWord>> priestSlots;
	for (unsigned int level = 0; level < book.GetSpellLevelCount(IE_SPELL_TYPE_PRIEST); ++level) {
		CRESpellMemorization* sm = book.GetSpellMemorization(IE_SPELL_TYPE_PRIEST, level);
		priestSlots.emplace_back(sm->SlotCount, sm->SlotCountWithBonus);
		sm->SlotCount = 0;
		sm->SlotCountWithBonus = 0;
	}
	EXPECT_FALSE(book.FreePrepared(IE_SPELL_TYPE_PRIEST)) << "no slots";
	for (unsigned int level = 0; level < priestSlots.size(); ++level) {
		CRESpellMemorization* sm = book.GetSpellMemorization(IE_SPELL_TYPE_PRIEST, level);
		sm->SlotCount = priestSlots[level].first;
		sm->SlotCountWithBonus = priestSlots[level].second;
	}
	EXPECT_EQ(book.ReadyCharges(wizard, 0), 2) << "the slots are a pool: nothing prepared, all ready";
	EXPECT_EQ(book.SlotTotal(wizard, 0), 2);

	// preparing: free, any time; at most as many as slots, only spells of the book, once each
	const uint64_t before = ComputeStateHash(*game);
	std::string why;
	ASSERT_TRUE(book.Prepare(wizard, 0, detect));
	EXPECT_FALSE(book.CanPrepare(wizard, 0, detect, &why));
	EXPECT_EQ(why, "already prepared");
	EXPECT_FALSE(book.CanPrepare(wizard, 0, ResRef("missile"), &why));
	EXPECT_EQ(why, "not a spell the caster may prepare at that level");
	EXPECT_FALSE(book.CanPrepare(wizard, 1, detect, &why)) << "at its own level only";
	ASSERT_TRUE(book.Prepare(wizard, 0, sneak));
	EXPECT_FALSE(book.CanPrepare(wizard, 0, dummy, &why));
	EXPECT_EQ(why, "as many spells prepared as slots");
	EXPECT_EQ(book.ReadyCharges(wizard, 0), 2) << "preparing spends nothing";
	EXPECT_NE(ComputeStateHash(*game), before) << "the hotlist is the spellbook: hashed";

	// casting spends the pool; the spell stays prepared
	ASSERT_TRUE(book.HaveSpell(detect, HS_DEPLETE));
	EXPECT_EQ(book.ReadyCharges(wizard, 0), 1);
	const uint64_t spent = ComputeStateHash(*game);
	EXPECT_TRUE(book.HaveSpell(detect, 0)) << "still prepared, a slot is ready";
	ASSERT_TRUE(book.HaveSpell(detect, HS_DEPLETE)) << "the same spell twice from the pool";
	EXPECT_EQ(book.ReadyCharges(wizard, 0), 0);
	EXPECT_NE(ComputeStateHash(*game), spent) << "spent slots are hashed";
	EXPECT_FALSE(book.HaveSpell(sneak, HS_DEPLETE)) << "no first-level slot left: the higher slot is CastPrepared's";
	EXPECT_TRUE(book.HaveSpell(sneak, 0)) << "a second-level slot is still ready";
	ASSERT_TRUE(Combat5e::CastPrepared(*pc, sneak));
	EXPECT_EQ(book.ReadyCharges(wizard, 1), 0);
	EXPECT_EQ(pc->combat5e.upcastLevels, 1) << "upcast by the higher slot";
	Combat5e::SetUpcast(*pc, ResRef(), 0);
	SpellExtHeader info {};
	EXPECT_EQ(book.FindSpellInfo(info, detect, 1 << wizard), 0) << "no slot: off the action bar";

	// swapping refills nothing; a rest refills the pool and keeps the hotlist
	ASSERT_TRUE(book.Unprepare(wizard, 0, sneak));
	EXPECT_FALSE(book.CanUnprepare(wizard, 0, sneak));
	ASSERT_TRUE(book.Prepare(wizard, 0, dummy));
	EXPECT_EQ(book.ReadyCharges(wizard, 0), 0) << "swapping refills nothing";
	book.ChargeAllSpells();
	EXPECT_EQ(book.ReadyCharges(wizard, 0), 2);
	EXPECT_EQ(book.ReadyCharges(wizard, 1), 1);
	EXPECT_EQ(book.GetMemorizedSpellsCount(wizard, 0, false), 2u);
	EXPECT_GT(book.FindSpellInfo(info, dummy, 1 << wizard), 0);

	// an old save: memorised twice and spent, becomes a hotlist with the spent ones counted from the pool
	rules.freePreparation = false;
	book.ChargeAllSpells();
	auto known = MakeHolder<CREKnownSpell>();
	known->SpellResRef = detect;
	known->Level = 0;
	known->Type = wizard;
	book.GetSpellMemorization(wizard, 0)->memorizedSpells.clear();
	ASSERT_TRUE(book.MemorizeSpell(known, true));
	ASSERT_TRUE(book.MemorizeSpell(known, true));
	ASSERT_TRUE(book.HaveSpell(detect, HS_DEPLETE));
	rules.freePreparation = true;
	EXPECT_TRUE(book.NormalizeFreePrepared());
	EXPECT_EQ(book.GetMemorizedSpellsCount(wizard, 0, false), 1u) << "prepared once";
	EXPECT_EQ(book.ReadyCharges(wizard, 0), 1) << "the spent memorisation is a spent slot";
	EXPECT_FALSE(book.NormalizeFreePrepared()) << "once";

	// without the switch: memorisation as before
	rules.freePreparation = false;
	EXPECT_FALSE(book.FreePrepared(wizard));
	EXPECT_FALSE(book.CanPrepare(wizard, 0, sneak, &why));
	pc->InParty = 0;
	pc->combat5e = ActorCombat5e();
}

// an old save of a caster that was spontaneous then (the mod's 5eclass.2da made wizards and priests spontaneous before
// free preparation): its pages hold every known spell once per slot, spent alike (CreateSorcererMemory)
TEST_F(Combat5eTest, FreePreparationTakesOverASpontaneousPageAndFillsANewHotlist)
{
	FifthEditionRules& rules = SwitchOn();
	rules.upcasting = true;
	rules.freePreparation = true;
	rules.spells[ResRef("gone")].removed = true;
	Spellbook& book = pc->spellbook;
	constexpr int priest = IE_SPELL_TYPE_PRIEST;
	book.SetMemorizableSpellsCount(2, priest, 0, false);
	const std::vector<ResRef> names = { ResRef("detect"), ResRef("sneak"), ResRef("dummy") };
	CRESpellMemorization* sm = book.GetSpellMemorization(priest, 0);
	for (const ResRef& name : names) {
		auto known = MakeHolder<CREKnownSpell>();
		known->SpellResRef = name;
		known->Level = 0;
		known->Type = priest;
		sm->knownSpells.push_back(known);
		// twice each, one of the two spent: one slot of the two
		for (int i = 0; i < 2; ++i) {
			auto memorized = MakeHolder<CREMemorizedSpell>();
			memorized->SpellResRef = name;
			memorized->Flags = i == 0 ? 0 : 1;
			sm->memorizedSpells.push_back(memorized);
		}
	}
	pc->InParty = 1;
	ASSERT_TRUE(book.FreePrepared(priest));
	EXPECT_TRUE(book.NormalizeFreePrepared());
	ASSERT_EQ(book.GetMemorizedSpellsCount(priest, 0, false), 2u) << "the first spells, as many as the slots";
	EXPECT_EQ(sm->memorizedSpells[0]->SpellResRef, names[0]);
	EXPECT_EQ(sm->memorizedSpells[1]->SpellResRef, names[1]);
	EXPECT_EQ(book.SpentSlots(priest, 0), 1) << "one slot was spent, not one per spell";
	EXPECT_EQ(book.ReadyCharges(priest, 0), 1);
	EXPECT_EQ(book.GetKnownSpellsCount(priest, 0), 3u) << "every known spell stays in the book";
	EXPECT_FALSE(book.NormalizeFreePrepared()) << "once";

	// a book memorising past its slots without that layout (a slot bonus gone) is left as it is
	book.ChargeAllSpells();
	sm->memorizedSpells.clear();
	for (const ResRef& name : names) {
		auto memorized = MakeHolder<CREMemorizedSpell>();
		memorized->SpellResRef = name;
		memorized->Flags = 1;
		sm->memorizedSpells.push_back(memorized);
	}
	EXPECT_FALSE(book.NormalizeFreePrepared());
	EXPECT_EQ(book.GetMemorizedSpellsCount(priest, 0, false), 3u);

	// a new character's hotlist: the free places take the book's first spells, removed ones left out
	sm->memorizedSpells.clear();
	sm->knownSpells.erase(sm->knownSpells.begin());
	auto gone = MakeHolder<CREKnownSpell>();
	gone->SpellResRef = ResRef("gone");
	gone->Level = 0;
	gone->Type = priest;
	sm->knownSpells.insert(sm->knownSpells.begin(), gone);
	ASSERT_TRUE(book.Prepare(priest, 0, names[2]));
	EXPECT_EQ(book.FillHotlist(priest), 1);
	ASSERT_EQ(book.GetMemorizedSpellsCount(priest, 0, false), 2u);
	EXPECT_EQ(sm->memorizedSpells[1]->SpellResRef, names[1]) << "the first preparable spell not on the list";
	EXPECT_EQ(book.FillHotlist(priest), 0) << "full";
	pc->InParty = 0;
	EXPECT_EQ(book.FillHotlist(priest), 0) << "not a party member: no free preparation";
	pc->combat5e = ActorCombat5e();
}

TEST_F(Combat5eTest, PrepareCommandIsValidated)
{
	FifthEditionRules& rules = SwitchOn();
	rules.upcasting = true;
	rules.freePreparation = true;
	rules.spells[ResRef("gone")].removed = true;
	Spellbook& book = pc->spellbook;
	constexpr int wizard = IE_SPELL_TYPE_WIZARD;
	book.SetMemorizableSpellsCount(1, wizard, 0, false);
	for (const char* name : { "detect", "sneak", "gone" }) {
		auto known = MakeHolder<CREKnownSpell>();
		known->SpellResRef = ResRef(name);
		known->Level = 0;
		known->Type = wizard;
		book.GetSpellMemorization(wizard, 0)->knownSpells.push_back(known);
	}
	pc->InParty = 1;
	Command cmd(CommandVerb::Prepare5e);
	cmd.actors.push_back(pc->GetGlobalID());
	cmd.resref = ResRef("detect");
	cmd.ints = { wizard, 0, 1, 0 };
	std::string reason;
	EXPECT_TRUE(CheckPeerCommand(*game, cmd, &reason)) << reason;
	auto refused = [&](Command bad, const char* why) {
		std::string said;
		EXPECT_FALSE(CheckPeerCommand(*game, bad, &said)) << why;
		EXPECT_FALSE(ApplyCommand(*game, bad)) << why;
		return said;
	};
	Command bad = cmd;
	bad.actors[0] = enemy->GetGlobalID();
	refused(bad, "not the players' creature");
	bad = cmd;
	bad.actors.push_back(pc->GetGlobalID());
	refused(bad, "one actor");
	bad = cmd;
	bad.ints[2] = 2;
	EXPECT_EQ(refused(bad, "prepare is 0 or 1"), "prepare or unprepare");
	bad = cmd;
	bad.ints[0] = 7;
	refused(bad, "book type");
	bad = cmd;
	bad.ints[1] = 12;
	refused(bad, "spell level");
	bad.ints[1] = -1;
	refused(bad, "spell level");
	bad = cmd;
	bad.ints[3] = 1;
	refused(bad, "unused argument");
	bad = cmd;
	bad.text = "x";
	refused(bad, "no text");
	bad = cmd;
	bad.target = enemy->GetGlobalID();
	refused(bad, "no target");
	bad = cmd;
	bad.resref = ResRef("missile");
	refused(bad, "not in the book");
	bad.resref = ResRef("gone");
	refused(bad, "a removed spell");
	bad.resref = ResRef("de/tect");
	refused(bad, "not a plain name");
	bad = cmd;
	bad.ints[2] = 0;
	refused(bad, "not prepared: nothing to unprepare");

	ASSERT_TRUE(ApplyCommand(*game, cmd));
	EXPECT_EQ(book.GetMemorizedSpellsCount(wizard, 0, false), 1u);
	refused(cmd, "already prepared");
	bad = cmd;
	bad.resref = ResRef("sneak");
	refused(bad, "never more than the slots");
	bad = cmd;
	bad.ints[2] = 0;
	ASSERT_TRUE(ApplyCommand(*game, bad)) << "unprepare";
	EXPECT_EQ(book.GetMemorizedSpellsCount(wizard, 0, false), 0u);

	// the server checks again on apply: a hotlist filled since the client sent it
	ASSERT_TRUE(book.Prepare(wizard, 0, ResRef("sneak")));
	EXPECT_FALSE(ApplyCommand(*game, cmd));
	ASSERT_TRUE(book.Unprepare(wizard, 0, ResRef("sneak")));
	rules.freePreparation = false;
	EXPECT_FALSE(CheckPeerCommand(*game, cmd, &reason)) << "not without free preparation";
	pc->InParty = 0;
}

TEST_F(Combat5eTest, DispelEndsSpellsByLevel)
{
	// the rule itself (Combat5e::Dispel); which effects are a spell's dispel and the upcast slot level are checked on
	// EET's real Dispel Magic (Eet5eRealData), the demo has no DispelEffects opcode
	FifthEditionRules& rules = SwitchOn();
	rules.dispel5e = true;
	rules.spells[ResRef("shield")].level = 1;
	rules.spells[ResRef("turning")].level = 7;
	rules.spells[ResRef("turning")].dispel = true; // a removed protection BG made undispellable
	rules.spells[ResRef("globe")].level = 4;
	rules.spells[ResRef("globe")].dispel = true;
	static EffectRef damageRef = { "Damage", -1 };

	auto protect = [this](const char* source, ieDword resistance, int count = 1) {
		for (int i = 0; i < count; ++i) {
			std::unique_ptr<Effect> fx = EffectQueue::CreateEffect(damageRef, 0, 0, FX_DURATION_INSTANT_LIMITED);
			fx->Duration = 100000;
			fx->SourceRef = ResRef(source);
			fx->Resistance = resistance;
			fx->CasterID = enemy->GetGlobalID();
			enemy->fxqueue.AddEffect(std::move(fx));
		}
	};
	auto live = [this](const char* source) {
		int n = 0;
		auto it = enemy->fxqueue.GetFirstEffect();
		while (const Effect* fx = enemy->fxqueue.GetNextEffect(it)) {
			if (fx->SourceRef == ResRef(source) && fx->TimingMode == FX_DURATION_INSTANT_LIMITED) ++n;
		}
		return n;
	};
	auto dispeller = [this](int slotLevel) {
		std::unique_ptr<Effect> fx = EffectQueue::CreateEffect(damageRef, 0, 1, FX_DURATION_INSTANT_PERMANENT);
		fx->SourceRef = ResRef("dispel");
		fx->InventorySlot = 0xffff;
		fx->SpellLevel = ieDword(slotLevel);
		fx->CasterID = pc->GetGlobalID();
		return fx;
	};
	auto clear = [this]() {
		auto it = enemy->fxqueue.GetFirstEffect();
		while (Effect* fx = enemy->fxqueue.GetNextEffect(it)) {
			fx->TimingMode = FX_DURATION_JUST_EXPIRED;
		}
	};
	std::unique_ptr<Effect> third = dispeller(3);
	ASSERT_NE(third, nullptr);
	EXPECT_FALSE(Combat5e::IsSpellDispel(*third)) << "only the dispel opcode";

	// slot level or lower: ends; BG's undispellable stays undispellable unless marked DISPEL; a bad check holds
	for (unsigned int stat : { IE_INT, IE_WIS, IE_CHR }) pc->SetBase(stat, 1); // -5
	EXPECT_EQ(Combat5e::DispelCheckModifier(pc), -5);
	protect("shield", FX_CAN_DISPEL, 2);
	protect("turning", 0, 2);
	protect("mantle", 0);
	EXPECT_EQ(Combat5e::Dispel(*enemy, *third), 1);
	EXPECT_EQ(live("shield"), 0) << "level 1: ends";
	EXPECT_EQ(live("turning"), 2) << "level 7: d20 - 5 never reaches DC 17";
	EXPECT_EQ(live("mantle"), 1) << "not dispellable, not marked";
	EXPECT_EQ(Combat5e::Dispel(*enemy, *dispeller(7)), 1) << "a seventh-level dispel ends Spell Turning";
	EXPECT_EQ(live("turning"), 0);
	EXPECT_EQ(live("mantle"), 1);
	clear();

	// the check: d20 + modifier against 10 + level, once per spell (its effects together), from the sim RNG
	for (unsigned int stat : { IE_INT, IE_WIS, IE_CHR }) pc->SetBase(stat, 10); // +0
	EXPECT_EQ(Combat5e::DispelCheckModifier(pc), 0);
	EXPECT_EQ(Combat5e::DispelCheckModifier(nullptr), 0);
	int ended = 0;
	for (int i = 0; i < 200; ++i) {
		protect("globe", 0, 3);
		Combat5e::Dispel(*enemy, *third);
		const int left = live("globe");
		EXPECT_TRUE(left == 0 || left == 3) << "one decision per spell";
		if (left == 0) ++ended;
		clear();
	}
	// DC 14 at +0: 7 in 20
	EXPECT_GT(ended, 40);
	EXPECT_LT(ended, 100);
}
}

#endif
