// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// 5e per-class levels (core/Rules5e.h; 5erules.2da PER_CLASS_LEVELS, fork/5e/README.md): the
// level-up rules, an actor taking levels in two classes, the state hash and the save sidecar.
// GUIScripts/PerClass5e.py has the same rules, checked with the same numbers in demo/Tests.py.

#include "../../core/Rules5e.h"
#include "../../includes/ie_stats.h"

#include <gtest/gtest.h>

namespace GemRB {

using Rules = FifthEditionRules;
using Result = FifthEditionRules::ClassLevelUp;

// the BG5e mod's XPLEVEL.2DA row (rules-spec section 10): X(1) .. X(20), then unreachable levels
static const std::vector<int> modXP = {
	0, 1500, 4000, 9000, 18000, 35000, 60000, 110000, 175000, 275000,
	425000, 650000, 950000, 1350000, 1850000, 2500000, 3250000, 4100000, 5000000, 6000000,
	100000000, 101000000
};

static constexpr ieDword MAGE = 1;
static constexpr ieDword FIGHTER = 2;
static constexpr ieDword CLERIC = 3;
static constexpr ieDword THIEF = 4;
static constexpr ieDword PALADIN = 6;
static constexpr ieDword FIGHTER_MAGE = 7;
static constexpr ieDword MONK = 20;

static ClassLevels5e Levels(std::initializer_list<std::pair<ieDword, int>> classes)
{
	ClassLevels5e levels;
	for (const auto& cls : classes) {
		levels.Set(cls.first, cls.second);
	}
	return levels;
}

// the 2024 prerequisites of the sample 5eclass.2da, switch on
static Rules PerClassRules()
{
	Rules rules;
	rules.perClassLevels = true;
	rules.classes[MAGE].prerequisites = { { { IE_INT, 13 } } };
	rules.classes[FIGHTER].prerequisites = { { { IE_STR, 13 } }, { { IE_DEX, 13 } } };
	rules.classes[CLERIC].prerequisites = { { { IE_WIS, 13 } } };
	rules.classes[PALADIN].prerequisites = { { { IE_STR, 13 }, { IE_CHR, 13 } } };
	rules.classes[MONK].prerequisites = { { { IE_DEX, 13 }, { IE_WIS, 13 } } };
	return rules;
}

// STR 15, DEX 12, INT 14, WIS 10, CHA 13
static int Scores(ieDword stat)
{
	switch (stat) {
		case IE_STR:
			return 15;
		case IE_INT:
			return 14;
		case IE_CHR:
			return 13;
		case IE_DEX:
			return 12;
		default:
			return 10;
	}
}

TEST(PerClass5e, ClassLevels)
{
	ClassLevels5e levels;
	EXPECT_TRUE(levels.Empty());
	EXPECT_EQ(levels.Total(), 0);
	levels.Set(FIGHTER, 5);
	levels.Set(MAGE, 3);
	levels.Set(99, 4); // beyond the class IDs: ignored
	EXPECT_FALSE(levels.Empty());
	EXPECT_EQ(levels.Get(FIGHTER), 5);
	EXPECT_EQ(levels.Get(MAGE), 3);
	EXPECT_EQ(levels.Get(THIEF), 0);
	EXPECT_EQ(levels.Get(99), 0);
	EXPECT_EQ(levels.Total(), 8);
	const auto taken = levels.Taken();
	ASSERT_EQ(taken.size(), 2u);
	EXPECT_EQ(taken[0], std::make_pair(MAGE, 3));
	EXPECT_EQ(taken[1], std::make_pair(FIGHTER, 5));
	EXPECT_EQ(levels, Levels({ { FIGHTER, 5 }, { MAGE, 3 } }));
}

TEST(PerClass5e, SingleClassesOnly)
{
	for (ieDword cls : { 1, 2, 3, 4, 5, 6, 11, 12, 19, 20, 21 }) {
		EXPECT_TRUE(Rules::IsPerClassClass(cls)) << cls;
	}
	for (ieDword cls : { 0, 7, 8, 9, 10, 13, 14, 15, 16, 17, 18, 22, 255 }) {
		EXPECT_FALSE(Rules::IsPerClassClass(cls)) << cls;
	}
}

TEST(PerClass5e, Prerequisites)
{
	const Rules rules = PerClassRules();
	EXPECT_TRUE(rules.MeetsPrerequisites(MAGE, Scores)); // INT 14
	EXPECT_TRUE(rules.MeetsPrerequisites(FIGHTER, Scores)); // STR 15 or DEX 12
	EXPECT_FALSE(rules.MeetsPrerequisites(CLERIC, Scores)); // WIS 10
	EXPECT_TRUE(rules.MeetsPrerequisites(PALADIN, Scores)); // STR 15 and CHA 13
	EXPECT_FALSE(rules.MeetsPrerequisites(MONK, Scores)); // DEX 12, WIS 10
	EXPECT_TRUE(rules.MeetsPrerequisites(THIEF, Scores)) << "no PREREQ: no prerequisites";
	auto dexterous = [](ieDword stat) { return stat == IE_DEX ? 13 : 8; };
	EXPECT_TRUE(rules.MeetsPrerequisites(FIGHTER, dexterous)) << "either alternative";
}

TEST(PerClass5e, CheckClassLevelUp)
{
	const Rules rules = PerClassRules();
	const ClassLevels5e fighter5 = Levels({ { FIGHTER, 5 } });

	EXPECT_EQ(Rules().CheckClassLevelUp(fighter5, MAGE, Scores, 99999999, modXP), Result::SwitchOff);
	EXPECT_EQ(rules.CheckClassLevelUp(fighter5, MAGE, Scores, 99999999, modXP), Result::Ok);
	EXPECT_EQ(rules.CheckClassLevelUp(fighter5, FIGHTER, Scores, 99999999, modXP), Result::Ok);
	EXPECT_EQ(rules.CheckClassLevelUp(fighter5, FIGHTER_MAGE, Scores, 99999999, modXP), Result::NotAClass);
	EXPECT_EQ(rules.CheckClassLevelUp(ClassLevels5e(), FIGHTER, Scores, 99999999, modXP), Result::NotAClass);
	// a new class: the new one's prerequisites ...
	EXPECT_EQ(rules.CheckClassLevelUp(fighter5, CLERIC, Scores, 99999999, modXP), Result::Prerequisites);
	// ... and the classes taken; none for a class already taken
	const ClassLevels5e monk = Levels({ { MONK, 2 } });
	EXPECT_EQ(rules.CheckClassLevelUp(monk, MAGE, Scores, 99999999, modXP), Result::Prerequisites);
	EXPECT_EQ(rules.CheckClassLevelUp(monk, MONK, Scores, 99999999, modXP), Result::Ok);

	// XP: X(character level + 1), whichever class; no check without a table
	EXPECT_EQ(rules.CheckClassLevelUp(fighter5, MAGE, Scores, 34999, modXP), Result::NotEnoughXP);
	EXPECT_EQ(rules.CheckClassLevelUp(fighter5, MAGE, Scores, 35000, modXP), Result::Ok);
	const ClassLevels5e fm53 = Levels({ { FIGHTER, 5 }, { MAGE, 3 } });
	EXPECT_EQ(rules.CheckClassLevelUp(fm53, MAGE, Scores, 174999, modXP), Result::NotEnoughXP);
	EXPECT_EQ(rules.CheckClassLevelUp(fm53, FIGHTER, Scores, 175000, modXP), Result::Ok);
	EXPECT_EQ(rules.CheckClassLevelUp(fm53, MAGE, Scores, 0, {}), Result::Ok);

	// caps: 20 per class, CHARACTER_LEVEL_CAP for the sum
	const ClassLevels5e f19m1 = Levels({ { FIGHTER, 19 }, { MAGE, 1 } });
	EXPECT_EQ(rules.CheckClassLevelUp(f19m1, FIGHTER, Scores, 99999999, modXP), Result::CharacterCap);
	Rules uncapped = rules;
	uncapped.characterLevelCap = 0;
	EXPECT_EQ(uncapped.CheckClassLevelUp(f19m1, FIGHTER, Scores, 99999999, modXP), Result::Ok);
	EXPECT_EQ(uncapped.CheckClassLevelUp(f19m1, FIGHTER, Scores, 6999999, modXP), Result::NotEnoughXP) << "X(21)";
	const ClassLevels5e f20m5 = Levels({ { FIGHTER, 20 }, { MAGE, 5 } });
	EXPECT_EQ(uncapped.CheckClassLevelUp(f20m5, FIGHTER, Scores, 99999999, modXP), Result::ClassCap);
	EXPECT_EQ(uncapped.CheckClassLevelUp(f20m5, MAGE, Scores, 99999999, modXP), Result::Ok);
}

TEST(PerClass5e, LevelThresholds)
{
	const Rules rules = PerClassRules();
	EXPECT_EQ(rules.LevelUpXP(modXP, 1), 0);
	EXPECT_EQ(rules.LevelUpXP(modXP, 2), 1500);
	EXPECT_EQ(rules.LevelUpXP(modXP, 9), 175000); // F5/M3 -> character level 9
	EXPECT_EQ(rules.LevelUpXP(modXP, 20), 6000000);
	EXPECT_EQ(rules.LevelUpXP(modXP, 21), -1);
	Rules uncapped = rules;
	uncapped.characterLevelCap = 0;
	EXPECT_EQ(uncapped.LevelUpXP(modXP, 21), 7000000);
	EXPECT_EQ(uncapped.LevelUpXP(modXP, 40), 26000000);
	uncapped.xpPerLevelAbove20 = 500000;
	EXPECT_EQ(uncapped.LevelUpXP(modXP, 22), 7000000);
}

TEST(PerClass5e, HitPoints)
{
	// the mod's tables (value d1): level 1 the maximum, then the average
	std::vector<Rules::HitDie> fighter(20, Rules::HitDie { 1, 6, 0 });
	fighter[0].rolls = 10;
	// a 2e-style d6 table
	std::vector<Rules::HitDie> mage(20, Rules::HitDie { 6, 1, 0 });

	EXPECT_EQ(Rules::ClassLevelHitPoints(fighter, 1), 6) << "a new class's first level: the average";
	EXPECT_EQ(Rules::ClassLevelHitPoints(fighter, 6), 6);
	EXPECT_EQ(Rules::ClassLevelHitPoints(mage, 1), 4);
	EXPECT_EQ(Rules::ClassLevelHitPoints(mage, 25), 4) << "beyond the table: its last row";
	EXPECT_EQ(Rules::ClassLevelHitPoints({}, 2), 0);
	EXPECT_EQ(Rules::ClassLevelHitPoints({ { 0, 0, 0 }, { 0, 0, 0 } }, 2), 1) << "at least 1";
}

}

// FIXME: remove once fixed, this is excluding non-linux build bots (as the other live tests)
#if defined(USE_OPENGL_BACKEND) || (!defined(__APPLE__) && !defined(WIN32))

	#include "DeterminismHarness.h"
	#include "LiveGameFixture.h"

	#include "../../core/Command.h"
	#include "../../core/Determinism.h"
	#include "../../core/Game.h"
	#include "../../core/SaveGame.h"
	#include "../../core/SaveGameIterator.h"
	#include "../../core/SimulationSave.h"
	#include "../../core/Spell.h"
	#include "../../core/StateHash.h"
	#include "../../core/Scriptable/Actor.h"
	#include "../../core/System/VFS.h"
	#include "../../includes/ie_stats.h"

	#include <cstdio>
	#include <unistd.h>

namespace GemRB {

// a BG2 CLASS.IDS and the hit point tables unhardcoded/shared/hpclass.2da names (the demo has
// neither): d10 fighters, d6 mages
static void WriteTestData(const path_t& dir)
{
	auto write = [&dir](const char* name, const std::string& text) {
		FILE* file = fopen(PathJoin(dir, name).c_str(), "w");
		if (!file) return;
		fputs(text.c_str(), file);
		fclose(file);
	};
	write("class.ids", "IDS V1.0\n1 MAGE\n2 FIGHTER\n3 CLERIC\n4 THIEF\n5 BARD\n6 PALADIN\n7 FIGHTER_MAGE\n8 FIGHTER_CLERIC\n"
			   "9 FIGHTER_THIEF\n10 FIGHTER_MAGE_THIEF\n11 DRUID\n12 RANGER\n13 MAGE_THIEF\n14 CLERIC_MAGE\n15 CLERIC_THIEF\n"
			   "16 FIGHTER_DRUID\n17 FIGHTER_MAGE_CLERIC\n18 CLERIC_RANGER\n19 SORCERER\n20 MONK\n21 SHAMAN\n");
	std::string war = "2DA V1.0\n0\n   SIDES ROLLS MODIFIER\n";
	std::string wiz = war;
	for (int level = 1; level <= 20; ++level) {
		war += std::to_string(level) + "  10 1 0\n";
		wiz += std::to_string(level) + "  6 1 0\n";
	}
	write("hpwar.2da", war);
	write("hpwiz.2da", wiz);
}

class PerClass5eTest : public LiveGameTest {
public:
	static void SetUpTestSuite()
	{
		LiveGameTest::SetUpTestSuite();
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
		path_t dir = "perclass5e-data";
		if (DirExists(dir) || MakeDirectory(dir)) {
			WriteTestData(dir);
			gamedata->AddSource(dir, "5e per-class test data", PLUGIN_RESOURCE_DIRECTORY);
		}
		Game* game = core->GetGame();
		while (game && game->GetPartySize(false) < 2) {
			Actor* actor = gamedata->GetCreature(ResRef("protagon"));
			if (!actor) break;
			game->JoinParty(actor, JP_JOIN);
		}
	}

	static void TearDownTestSuite()
	{
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		LiveGameTest::TearDownTestSuite();
	}

protected:
	Game* game = nullptr;
	Actor* pc = nullptr;

	void SetUp() override
	{
		game = core->GetGame();
		ASSERT_NE(game, nullptr);
		pc = game->GetPC(0, false);
		ASSERT_NE(pc, nullptr);
		saved = game->rules5e;
		game->rules5e = PerClassRules();
		MakeFighter(pc, 5);
	}

	void TearDown() override
	{
		// some tests load another game
		if (core->GetGame()) core->GetGame()->rules5e = saved;
	}

	// the demo with its party in the area (where the state hash sees them), the first a fighter 5
	void FreshGame()
	{
		game = DeterminismHarness::LoadDemoGame();
		ASSERT_NE(game, nullptr);
		game->rules5e = PerClassRules();
		pc = game->GetPC(0, false);
		ASSERT_NE(pc, nullptr);
		MakeFighter(pc, 5);
	}

	// a single-classed fighter 5 with the scores of Scores() and 40 hit points
	static void MakeFighter(Actor* actor, ieDword level)
	{
		actor->classLevels5e = ClassLevels5e();
		actor->SetBase(IE_KIT, 0);
		actor->SetBase(IE_MC_FLAGS, actor->GetBase(IE_MC_FLAGS) & ~MC_WAS_ANY);
		actor->SetBase(IE_CLASS, FIGHTER);
		actor->SetBase(IE_LEVEL, level);
		actor->SetBase(IE_LEVEL2, 0);
		actor->SetBase(IE_LEVEL3, 0);
		for (ieDword stat : { IE_STR, IE_DEX, IE_CON, IE_INT, IE_WIS, IE_CHR }) {
			actor->SetBase(stat, ieDword(Scores(stat)));
		}
		actor->SetBase(IE_XP, 200000);
		actor->SetBase(IE_MAXHITPOINTS, 40);
		actor->SetBase(IE_HITPOINTS, 40);
	}

private:
	FifthEditionRules saved;
};

TEST_F(PerClass5eTest, SwitchOffChangesNothing)
{
	game->rules5e = FifthEditionRules();
	EXPECT_EQ(pc->CheckClassLevelUp5e(MAGE), Result::SwitchOff);
	EXPECT_EQ(pc->TakeClassLevel5e(MAGE), Result::SwitchOff);
	EXPECT_TRUE(pc->classLevels5e.Empty());
	EXPECT_EQ(pc->GetBase(IE_LEVEL), 5u);
	EXPECT_EQ(pc->GetBase(IE_MAXHITPOINTS), 40u);
	EXPECT_EQ(pc->GetLevelInClass(MAGE), 0u);
}

TEST_F(PerClass5eTest, TakeLevelsInTwoClasses)
{
	// a single class: what its first per-class level-up starts from
	EXPECT_EQ(pc->CurrentClassLevels5e(), Levels({ { FIGHTER, 5 } }));
	EXPECT_EQ(pc->CheckClassLevelUp5e(CLERIC), Result::Prerequisites);
	EXPECT_EQ(pc->TakeClassLevel5e(CLERIC), Result::Prerequisites);
	EXPECT_TRUE(pc->classLevels5e.Empty()) << "a refused level changes nothing";

	// fighter 5 -> fighter 5 / mage 1: d6 average
	ASSERT_EQ(pc->TakeClassLevel5e(MAGE), Result::Ok);
	EXPECT_EQ(pc->classLevels5e, Levels({ { FIGHTER, 5 }, { MAGE, 1 } }));
	EXPECT_EQ(pc->GetBase(IE_CLASS), FIGHTER) << "the first class stays the class";
	EXPECT_EQ(pc->GetBase(IE_LEVEL), 6u) << "IE_LEVEL is the character level";
	EXPECT_EQ(pc->GetBase(IE_MAXHITPOINTS), 44u);
	EXPECT_EQ(pc->GetBase(IE_HITPOINTS), 44u);

	// class levels for scripts (LevelInClass) and the engine (caster levels, ...)
	EXPECT_EQ(pc->GetLevelInClass(FIGHTER), 5u);
	EXPECT_EQ(pc->GetLevelInClass(MAGE), 1u);
	EXPECT_EQ(pc->GetLevelInClass(THIEF), 0u);
	EXPECT_EQ(pc->GetFighterLevel(), 5u);
	EXPECT_EQ(pc->GetMageLevel(), 1u);
	EXPECT_EQ(pc->GetBarbarianLevel(), 0u);
	EXPECT_EQ(pc->GetBaseCasterLevel(IE_SPL_WIZARD), 1u);
	EXPECT_TRUE(pc->IsWarrior());
	// the character level for Level(), LevelGT() and the XP level
	EXPECT_EQ(pc->GetXPLevel(false), 6u);
	EXPECT_EQ(pc->GetHighestLevel(), 6u);

	// back to the fighter: d10 average, no prerequisites again
	pc->SetBase(IE_INT, 8);
	ASSERT_EQ(pc->TakeClassLevel5e(FIGHTER), Result::Ok);
	EXPECT_EQ(pc->classLevels5e, Levels({ { FIGHTER, 6 }, { MAGE, 1 } }));
	EXPECT_EQ(pc->GetBase(IE_LEVEL), 7u);
	EXPECT_EQ(pc->GetBase(IE_MAXHITPOINTS), 50u);
	EXPECT_EQ(pc->CheckClassLevelUp5e(MAGE), Result::Ok) << "a class taken has no prerequisites again";
	EXPECT_EQ(pc->CheckClassLevelUp5e(THIEF), Result::Prerequisites) << "but new ones need those of the classes taken";

	// the character level cap
	game->rules5e.characterLevelCap = 7;
	EXPECT_EQ(pc->CheckClassLevelUp5e(MAGE), Result::CharacterCap);
}

// the level-up's player command (fork/ARCHITECTURE.md S3): applied, predicted and checked for peers
TEST_F(PerClass5eTest, TakeClassLevelCommand)
{
	auto take = [this](ieDword classID) {
		Command cmd(CommandVerb::TakeClassLevel);
		cmd.actors.push_back(pc->GetGlobalID());
		cmd.ints[0] = int32_t(classID);
		return cmd;
	};
	const int ok = int(Result::Ok);

	// predicted from the rules without changing anything
	EXPECT_EQ(PredictCommand(*game, take(MAGE)), ok);
	EXPECT_EQ(PredictCommand(*game, take(CLERIC)), int(Result::Prerequisites));
	EXPECT_TRUE(pc->classLevels5e.Empty());

	// the round trip of the serialised form
	std::vector<uint8_t> bytes;
	SerializeCommand(take(MAGE), bytes);
	size_t offset = 0;
	Command read;
	ASSERT_TRUE(DeserializeCommand(bytes, offset, read));
	EXPECT_EQ(read, take(MAGE));

	// applied: the level, a refused one changes nothing
	int value = -1;
	EXPECT_FALSE(ApplyCommand(*game, take(CLERIC), &value));
	EXPECT_EQ(value, int(Result::Prerequisites));
	EXPECT_TRUE(pc->classLevels5e.Empty());
	EXPECT_TRUE(ApplyCommand(*game, take(MAGE), &value));
	EXPECT_EQ(value, ok);
	EXPECT_EQ(pc->classLevels5e, Levels({ { FIGHTER, 5 }, { MAGE, 1 } }));
	EXPECT_EQ(pc->GetBase(IE_LEVEL), 6u);

	// in a batch, as LevelUpDonePress sends it
	Command batch(CommandVerb::Batch);
	Command lore(CommandVerb::SetStat);
	lore.actors.push_back(pc->GetGlobalID());
	lore.ints = { int32_t(IE_LORE), 30, 0, 0 };
	bytes = SerializeCommands({ lore, take(FIGHTER) });
	batch.text.assign(bytes.begin(), bytes.end());
	EXPECT_TRUE(ApplyCommand(*game, batch, &value));
	EXPECT_EQ(value, ok);
	EXPECT_EQ(pc->classLevels5e, Levels({ { FIGHTER, 6 }, { MAGE, 1 } }));
	EXPECT_EQ(pc->GetBase(IE_LORE), 30u);

	// a peer: only per-class classes of commandable actors; the rules are checked when applied
	auto peer = [](Command cmd) {
		cmd.seat = 1;
		return cmd;
	};
	std::string reason;
	EXPECT_FALSE(CheckPeerCommand(*game, peer(take(7)), &reason)) << "a multiclass ID";
	EXPECT_FALSE(CheckPeerCommand(*game, peer(take(0)), &reason));
	EXPECT_FALSE(CheckPeerCommand(*game, peer(take(1000)), &reason));
	Command nobody = take(MAGE);
	nobody.actors = { 0xDEADBEEF };
	EXPECT_FALSE(CheckPeerCommand(*game, peer(nobody), &reason));
	EXPECT_TRUE(CheckPeerCommand(*game, peer(take(MAGE)), &reason)) << reason;
	game->rules5e.perClassLevels = false;
	EXPECT_FALSE(ApplyCommand(*game, peer(take(MAGE)), &value));
	EXPECT_EQ(value, int(Result::SwitchOff));
	EXPECT_EQ(pc->classLevels5e, Levels({ { FIGHTER, 6 }, { MAGE, 1 } }));
}

TEST_F(PerClass5eTest, ProficiencyAndSaves)
{
	FifthEditionRules& rules = game->rules5e;
	rules.saves = true;
	rules.classes[FIGHTER].saveProficiencies = 4; // death
	rules.classes[MAGE].saveProficiencies = 1; // spell
	rules.classes[MAGE].castingStat = IE_INT;
	ASSERT_EQ(pc->TakeClassLevel5e(MAGE), Result::Ok);
	pc->SetBase(IE_LEVEL, 9); // fighter 8 / mage 1, as far as proficiency goes
	pc->classLevels5e = Levels({ { FIGHTER, 8 }, { MAGE, 1 } });

	// proficiency from the character level (+4 at 9), saves of the first class only
	auto effects = [this](unsigned int stat) { return int(pc->GetBase(stat)) - int(pc->GetStat(stat)); };
	const int con = FifthEditionRules::AbilityModifier(int(pc->GetStat(IE_CON))) + effects(IE_SAVEVSDEATH);
	const int wis = FifthEditionRules::AbilityModifier(int(pc->GetStat(IE_WIS))) + effects(IE_SAVEVSSPELL);
	EXPECT_EQ(rules.SaveModifier(*pc, 2), con + 4);
	EXPECT_EQ(rules.SaveModifier(*pc, 0), wis) << "the mage's spell save proficiency doesn't come along";
	// spell DC: the casting ability of a class taken (the fighter has none)
	EXPECT_EQ(rules.SaveDC(pc, nullptr), 8 + 4 + FifthEditionRules::AbilityModifier(int(pc->GetStat(IE_INT))));
}

TEST_F(PerClass5eTest, StateHashCoversTheLevels)
{
	FreshGame();
	const uint64_t before = ComputeStateHash(*game);
	ASSERT_EQ(pc->TakeClassLevel5e(MAGE), Result::Ok);
	const uint64_t mage = ComputeStateHash(*game);
	EXPECT_NE(before, mage);

	// the same stats with other class levels hash differently
	pc->classLevels5e = Levels({ { FIGHTER, 4 }, { MAGE, 2 } });
	EXPECT_NE(ComputeStateHash(*game), mage);
	pc->classLevels5e = Levels({ { FIGHTER, 5 }, { MAGE, 1 } });
	EXPECT_EQ(ComputeStateHash(*game), mage) << "deterministic";
}

TEST_F(PerClass5eTest, SidecarKeepsTheLevels)
{
	Actor* second = game->GetPC(1, false);
	ASSERT_NE(second, nullptr);
	MakeFighter(second, 2);
	second->SetBase(IE_XP, 9000);
	ASSERT_EQ(pc->TakeClassLevel5e(MAGE), Result::Ok);
	ASSERT_EQ(second->TakeClassLevel5e(MAGE), Result::Ok);
	ASSERT_EQ(second->TakeClassLevel5e(MAGE), Result::Ok);
	const ClassLevels5e first = pc->classLevels5e;
	const ClassLevels5e other = second->classLevels5e;
	ASSERT_EQ(other, Levels({ { FIGHTER, 2 }, { MAGE, 2 } }));

	path_t folder = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-perclass-{}", getpid()));
	ASSERT_TRUE(DirExists(folder) || MakeDirectories(folder));
	ASSERT_TRUE(SimulationSave::Write(folder, *game));

	// in every mode, not only the deterministic one
	core->SetDeterministicMode(false, Determinism::DefaultSeed);
	pc->classLevels5e = ClassLevels5e();
	second->classLevels5e = ClassLevels5e();
	EXPECT_EQ(SimulationSave::Apply(folder, *game), SimulationSave::LoadResult::Disabled);
	core->SetDeterministicMode(true, Determinism::DefaultSeed);
	EXPECT_EQ(pc->classLevels5e, first);
	EXPECT_EQ(second->classLevels5e, other);

	// a character changed elsewhere (here: other XP) keeps its CRE class and level
	pc->classLevels5e = ClassLevels5e();
	second->classLevels5e = ClassLevels5e();
	pc->SetBase(IE_XP, 12345);
	EXPECT_EQ(SimulationSave::ApplyRulesState(folder, *game), 1u);
	EXPECT_TRUE(pc->classLevels5e.Empty());
	EXPECT_EQ(second->classLevels5e, other);

	// a reordered party: found by its name, class, level and XP
	second->classLevels5e = ClassLevels5e();
	game->SwapPCs(0, 1);
	EXPECT_EQ(SimulationSave::ApplyRulesState(folder, *game), 1u);
	EXPECT_EQ(second->classLevels5e, other);
	game->SwapPCs(0, 1);

	DelTree(folder, false);
	RemoveDirectory(folder);
}

// a real save and load: the CRE keeps IE_CLASS and IE_LEVEL, the sidecar the class levels
TEST_F(PerClass5eTest, SaveAndLoad)
{
	if (!core->GetWorldMapArray()) {
		core->LoadGame(nullptr, GAMVersion::GemRB);
		ASSERT_NE(core->GetWorldMapArray(), nullptr);
	}
	FreshGame();
	Actor* actor = pc;
	ASSERT_EQ(actor->TakeClassLevel5e(MAGE), Result::Ok);
	ASSERT_EQ(actor->TakeClassLevel5e(MAGE), Result::Ok);
	const ClassLevels5e levels = actor->classLevels5e;

	path_t root = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-perclass-save-{}", getpid()));
	ASSERT_TRUE(DirExists(root) || MakeDirectories(root));
	core->config.SavePath = root;
	ASSERT_EQ(core->GetSaveGameIterator()->CreateSaveGame(Holder<SaveGame>(), StringView("perclass"), nullptr, true), GEM_OK);
	path_t folder;
	DirectoryIterator dir(PathJoin(root, "save"));
	dir.SetFlags(DirectoryIterator::Directories);
	ASSERT_TRUE(dir);
	do {
		if (dir.GetName().find("perclass") != path_t::npos) folder = dir.GetFullPath();
	} while (++dir);
	ASSERT_FALSE(folder.empty());

	core->SetDeterministicMode(false, Determinism::DefaultSeed); // also outside deterministic mode
	core->LoadGame(std::make_shared<SaveGame>(folder, "perclass", core->GameNameResRef, "perclass", 0, 0), GAMVersion::GemRB);
	core->SetDeterministicMode(true, Determinism::DefaultSeed);
	Game* loaded = core->GetGame();
	ASSERT_NE(loaded, nullptr);
	const Actor* back = loaded->GetPC(0, false);
	ASSERT_NE(back, nullptr);
	EXPECT_EQ(back->GetBase(IE_CLASS), FIGHTER);
	EXPECT_EQ(back->GetBase(IE_LEVEL), 7u);
	EXPECT_EQ(back->classLevels5e, levels);
	EXPECT_EQ(back->GetLevelInClass(MAGE), 2u);
	EXPECT_TRUE(loaded->GetPC(1, false)->classLevels5e.Empty());

	DelTree(PathJoin(root, "save"), false);
}

// the sample tables of fork/5e/override
class PerClass5eSampleTablesTest : public LiveGameTest {
public:
	static void SetUpTestSuite()
	{
		LiveGameTest::SetUpTestSuite();
		path_t dir = "perclass5e-samples";
		if (DirExists(dir) || MakeDirectory(dir)) {
			WriteTestData(dir);
			gamedata->AddSource(dir, "5e per-class test data", PLUGIN_RESOURCE_DIRECTORY);
		}
		gamedata->AddSource(PathJoin(core->config.GemRBPath, "..", "fork", "5e", "override"), "5e samples", PLUGIN_RESOURCE_DIRECTORY);
	}
};

TEST_F(PerClass5eSampleTablesTest, SamplesParse)
{
	const FifthEditionRules rules = FifthEditionRules::Load();
	EXPECT_TRUE(rules.perClassLevels);
	EXPECT_EQ(rules.characterLevelCap, 20);
	EXPECT_EQ(rules.xpPerLevelAbove20, 0);

	auto prerequisites = [&rules](ieDword cls) {
		std::vector<std::vector<std::pair<ieDword, int>>> list;
		for (const auto& alternative : rules.GetClass(cls)->prerequisites) {
			list.emplace_back();
			for (const auto& minimum : alternative) {
				list.back().emplace_back(minimum.stat, minimum.score);
			}
		}
		return list;
	};
	using List = std::vector<std::vector<std::pair<ieDword, int>>>;
	EXPECT_EQ(prerequisites(MAGE), List({ { { IE_INT, 13 } } }));
	EXPECT_EQ(prerequisites(FIGHTER), List({ { { IE_STR, 13 } }, { { IE_DEX, 13 } } }));
	EXPECT_EQ(prerequisites(PALADIN), List({ { { IE_STR, 13 }, { IE_CHR, 13 } } }));
	EXPECT_EQ(prerequisites(MONK), List({ { { IE_DEX, 13 }, { IE_WIS, 13 } } }));
	EXPECT_TRUE(rules.GetClass(FIGHTER_MAGE)->prerequisites.empty());
	EXPECT_TRUE(rules.MeetsPrerequisites(FIGHTER, Scores));
	EXPECT_FALSE(rules.MeetsPrerequisites(CLERIC, Scores));
}

}

#endif
