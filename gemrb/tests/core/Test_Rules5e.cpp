// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The optional 5e rules (core/Rules5e.h, fork/5e/README.md): off without the game's tables,
// 5e numbers when switched on.

// FIXME: remove once fixed, this is excluding non-linux build bots
#if defined(USE_OPENGL_BACKEND) || (!defined(__APPLE__) && !defined(WIN32))

	#include "LiveGameFixture.h"

	#include "../../core/Determinism.h"
	#include "../../core/Effect.h"
	#include "../../core/Game.h"
	#include "../../core/Rules5e.h"
	#include "../../core/Scriptable/Actor.h"
	#include "../../includes/ie_stats.h"

	#include <gtest/gtest.h>

namespace GemRB {

class Rules5eTest : public LiveGameTest {
public:
	static void SetUpTestSuite()
	{
		LiveGameTest::SetUpTestSuite();
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
		// a target and a caster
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
	static constexpr ieDword advantageState = 3;
	static constexpr ieDword disadvantageState = 4;

	Game* game = nullptr;
	Actor* target = nullptr;
	Actor* caster = nullptr;

	void SetUp() override
	{
		game = core->GetGame();
		ASSERT_NE(game, nullptr);
		ASSERT_GE(game->GetPartySize(false), 2);
		target = game->GetPC(0, false);
		caster = game->GetPC(1, false);
		ASSERT_NE(target, nullptr);
		ASSERT_NE(caster, nullptr);
		saved = game->rules5e;
		// no spell states left over
		target->RefreshEffects();
		caster->RefreshEffects();
	}

	void TearDown() override
	{
		game->rules5e = saved;
		target->RefreshEffects();
		caster->RefreshEffects();
	}

	// a 5e game: the target's class is proficient in spell saves, its casters use INT
	void SwitchOn() const
	{
		FifthEditionRules& rules = game->rules5e;
		rules.saves = true;
		rules.conBonusMaxLevel = 20;
		rules.classBookTypes = true;
		FifthEditionRules::ClassRules& cls = rules.classes[target->GetBase(IE_CLASS)];
		cls.saveProficiencies = 1; // spell
		cls.castingStat = IE_INT;
		rules.classes[caster->GetBase(IE_CLASS)].castingStat = IE_INT;
	}

	// a level 5 target with WIS 16 against a level 9 caster with INT 18
	void SetUpDuel() const
	{
		target->SetBase(IE_LEVEL, 5);
		target->SetBase(IE_WIS, 16);
		target->SetBase(IE_INT, 10);
		target->SetBase(IE_CHR, 10);
		target->SetBase(IE_LUCK, 0);
		caster->SetBase(IE_LEVEL, 9);
		caster->SetBase(IE_INT, 18);
	}

	Effect SpellFrom(const Actor* source, ieDword spellLevel) const
	{
		Effect fx;
		fx.CasterID = source ? source->GetGlobalID() : 0;
		fx.SpellLevel = spellLevel;
		return fx;
	}

	// the target's save stat bonuses from effects, as the 5e save counts them
	int EffectSaveBonus(unsigned int stat) const
	{
		return int(target->GetBase(stat)) - int(target->GetStat(stat));
	}

	// a fresh roll from the simulation RNG
	int FreshSpellSave() const
	{
		target->GetSavingThrow(0, 0); // marks the dice used
		target->RollSaves();
		return target->GetLastSave().savingThrow[0];
	}

private:
	FifthEditionRules saved;
};

TEST_F(Rules5eTest, OffWithoutTheGameTables)
{
	// the demo ships no 5erules.2da
	const FifthEditionRules loaded = FifthEditionRules::Load();
	EXPECT_FALSE(loaded.saves);
	EXPECT_EQ(loaded.conBonusMaxLevel, 0);
	EXPECT_FALSE(loaded.noSpecialistSlot);
	EXPECT_FALSE(loaded.noOppositionSchools);
	EXPECT_FALSE(loaded.classBookTypes);
	EXPECT_FALSE(loaded.preparedPriests);
	EXPECT_FALSE(loaded.spontaneousScrolls);
	EXPECT_FALSE(loaded.HasSaveAdvantageStates());
	EXPECT_TRUE(loaded.classes.empty());

	// the game's own rules are the active ones
	EXPECT_EQ(&FifthEditionRules::Active(), &game->rules5e);
	EXPECT_FALSE(FifthEditionRules::Active().saves);
}

TEST_F(Rules5eTest, ProficiencyAndAbilityModifiers)
{
	EXPECT_EQ(FifthEditionRules::ProficiencyBonus(1), 2);
	EXPECT_EQ(FifthEditionRules::ProficiencyBonus(4), 2);
	EXPECT_EQ(FifthEditionRules::ProficiencyBonus(5), 3);
	EXPECT_EQ(FifthEditionRules::ProficiencyBonus(9), 4);
	EXPECT_EQ(FifthEditionRules::ProficiencyBonus(13), 5);
	EXPECT_EQ(FifthEditionRules::ProficiencyBonus(17), 6);
	EXPECT_EQ(FifthEditionRules::ProficiencyBonus(30), 6);
	EXPECT_EQ(FifthEditionRules::ProficiencyBonus(0), 2);

	EXPECT_EQ(FifthEditionRules::AbilityModifier(10), 0);
	EXPECT_EQ(FifthEditionRules::AbilityModifier(11), 0);
	EXPECT_EQ(FifthEditionRules::AbilityModifier(9), -1);
	EXPECT_EQ(FifthEditionRules::AbilityModifier(8), -1);
	EXPECT_EQ(FifthEditionRules::AbilityModifier(7), -2);
	EXPECT_EQ(FifthEditionRules::AbilityModifier(1), -5);
	EXPECT_EQ(FifthEditionRules::AbilityModifier(18), 4);
	EXPECT_EQ(FifthEditionRules::AbilityModifier(20), 5);
}

TEST_F(Rules5eTest, ConBonusLevelCap)
{
	// off: CONBONLVL of classes.2da (9 for warriors and priests, 10 for the rest in bg2)
	EXPECT_EQ(game->rules5e.ConBonusLevelCap(9), 9);
	EXPECT_EQ(game->rules5e.ConBonusLevelCap(10), 10);
	SwitchOn();
	EXPECT_EQ(game->rules5e.ConBonusLevelCap(9), 20);
	EXPECT_EQ(game->rules5e.ConBonusLevelCap(10), 20);
}

TEST_F(Rules5eTest, ClassBookTypes)
{
	FifthEditionRules& rules = game->rules5e;
	rules.classes[3].bookType = 3; // a spontaneous cleric
	rules.classes[11].bookType = -1; // the druid row without a BOOKTYPE
	EXPECT_EQ(rules.BookType(3, 1), 1) << "BOOKTYPE needs CLASS_BOOKTYPES";

	rules.classBookTypes = true;
	EXPECT_EQ(rules.BookType(3, 1), 3);
	EXPECT_EQ(rules.BookType(11, 1), 1);
	EXPECT_EQ(rules.BookType(1, 1), 1) << "classes without a row keep clskills.2da";
}

}

#endif
