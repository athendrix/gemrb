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
	#include "../../core/System/VFS.h"
	#include "../../includes/SClassID.h"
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
		target->SetBase(IE_LEVEL2, 0);
		target->ResetMC();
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
	EXPECT_FALSE(loaded.multiclassTogether);
	EXPECT_EQ(loaded.multiclassXPPercent, 75);
	EXPECT_FALSE(loaded.dualClass5e);
	EXPECT_EQ(loaded.characterLevelCap, 20);
	EXPECT_EQ(loaded.multiclassTripleCap, 7);
	EXPECT_EQ(loaded.xpPerLevelAbove20, 0);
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

TEST_F(Rules5eTest, SaveAbilities)
{
	SetUpDuel();
	EXPECT_EQ(FifthEditionRules::SaveAbility(0, *target), ieDword(IE_WIS));
	EXPECT_EQ(FifthEditionRules::SaveAbility(1, *target), ieDword(IE_DEX));
	EXPECT_EQ(FifthEditionRules::SaveAbility(2, *target), ieDword(IE_CON));
	EXPECT_EQ(FifthEditionRules::SaveAbility(4, *target), ieDword(IE_STR));
	EXPECT_EQ(FifthEditionRules::SaveAbility(3, *target), ieDword(IE_INT));
	target->SetBase(IE_CHR, 14);
	EXPECT_EQ(FifthEditionRules::SaveAbility(3, *target), ieDword(IE_CHR)) << "wands use the better of INT and CHA";
}

TEST_F(Rules5eTest, SaveModifierAndDC)
{
	SwitchOn();
	SetUpDuel();
	const FifthEditionRules& rules = game->rules5e;

	// WIS 16 (+3) and proficiency at level 5 (+3)
	EXPECT_EQ(rules.SaveModifier(*target, 0), 6 + EffectSaveBonus(IE_SAVEVSSPELL));
	// not proficient in breath saves: just the DEX modifier
	int dexMod = FifthEditionRules::AbilityModifier(int(target->GetStat(IE_DEX)));
	EXPECT_EQ(rules.SaveModifier(*target, 1), dexMod + EffectSaveBonus(IE_SAVEVSBREATH));

	// 8 + proficiency at level 9 (+4) + INT 18 (+4)
	Effect fx = SpellFrom(caster, 3);
	EXPECT_EQ(rules.SaveDC(caster, &fx), 16);
	// casters without a casting class (traps, items) use the spell level table
	EXPECT_EQ(rules.SaveDC(nullptr, &fx), 15);
	EXPECT_EQ(rules.SaveDC(nullptr, nullptr), 12);
}

// the demo has no class tables, so the multiclass bits are set by hand: a fighter/mage 3/3
TEST_F(Rules5eTest, MulticlassProficiencyFromTheCharacterLevel)
{
	SwitchOn();
	SetUpDuel();
	target->SetBase(IE_LEVEL, 3);
	target->SetBase(IE_LEVEL2, 3);
	target->multiclass = 3;
	ASSERT_TRUE(target->IsMultiClassed());
	FifthEditionRules& rules = game->rules5e;
	const int wis = 3; // WIS 16

	// switch off: proficiency of the highest class level (+2 at 3), no character level
	EXPECT_EQ(rules.CharacterLevel(*target), 0);
	EXPECT_EQ(rules.ProficiencyLevel(*target), 3);
	EXPECT_EQ(rules.SaveModifier(*target, 0), wis + 2 + EffectSaveBonus(IE_SAVEVSSPELL));

	// MULTICLASS_TOGETHER: character level 6, +3
	rules.multiclassTogether = true;
	EXPECT_EQ(rules.CharacterLevel(*target), 6);
	EXPECT_EQ(rules.ProficiencyLevel(*target), 6);
	EXPECT_EQ(rules.SaveModifier(*target, 0), wis + 3 + EffectSaveBonus(IE_SAVEVSSPELL));

	// a three class 3/3/3 is at 9: +4, for its spell DCs too (INT 18: 8 + 4 + 4)
	target->SetBase(IE_LEVEL3, 3);
	target->multiclass = 7;
	target->SetBase(IE_INT, 18);
	EXPECT_EQ(rules.ProficiencyLevel(*target), 9);
	Effect fx = SpellFrom(target, 3);
	FifthEditionRules::ClassRules& cls = rules.classes[target->GetBase(IE_CLASS)];
	cls.castingStat = IE_INT;
	EXPECT_EQ(rules.SaveDC(target, &fx), 16);
	target->SetBase(IE_LEVEL3, 0);
}

TEST_F(Rules5eTest, SingleClassesKeepTheirLevel)
{
	SwitchOn();
	SetUpDuel();
	FifthEditionRules& rules = game->rules5e;
	rules.multiclassTogether = true;
	rules.dualClass5e = true;
	ASSERT_FALSE(target->IsMultiClassed());
	ASSERT_FALSE(target->IsDualClassed());
	EXPECT_EQ(rules.CharacterLevel(*target), 0);
	EXPECT_EQ(rules.ProficiencyLevel(*target), 5);
	EXPECT_EQ(rules.SaveClass(*target), target->GetBase(IE_CLASS));
	EXPECT_FALSE(target->IsDualInactive());
	EXPECT_EQ(target->GetDualClassOldClass(), 0u);
	// the demo has no XPLEVEL.2DA rows
	EXPECT_TRUE(FifthEditionRules::LoadXPTable("FIGHTER").empty());
}

TEST_F(Rules5eTest, SavingThrowAgainstTheCastersDC)
{
	SwitchOn();
	SetUpDuel();
	Effect fx = SpellFrom(caster, 3);
	const int dc = 16;
	const int modifier = 6 + EffectSaveBonus(IE_SAVEVSSPELL);

	const int roll = FreshSpellSave();
	ASSERT_GE(roll, 1);
	ASSERT_LE(roll, 20);
	// the effect's save bonus stays additive: just enough, then one short
	const int bonus = dc - (roll + modifier);
	EXPECT_TRUE(target->GetSavingThrow(0, bonus, &fx)) << "roll " << roll;
	EXPECT_FALSE(target->GetSavingThrow(0, bonus - 1, &fx)) << "roll " << roll;

	// a natural 20 does not save by itself
	const int nat20Bonus = dc - (20 + modifier) - 1;
	int rolls = 0;
	while (FreshSpellSave() != 20 && rolls++ < 1000) {}
	ASSERT_EQ(target->GetLastSave().savingThrow[0], 20);
	EXPECT_FALSE(target->GetSavingThrow(0, nat20Bonus, &fx));
}

TEST_F(Rules5eTest, SavingThrowWithTheSwitchOffIsUnchanged)
{
	SetUpDuel();
	Effect fx = SpellFrom(caster, 3);
	const int roll = FreshSpellSave();
	// 2e: d20 + bonuses against the save stat
	const int needed = int(target->GetStat(IE_SAVEVSSPELL)) - roll - int(target->GetStat(IE_LUCK));
	EXPECT_TRUE(target->GetSavingThrow(0, needed, &fx));
	EXPECT_FALSE(target->GetSavingThrow(0, needed - 1, &fx));
}

TEST_F(Rules5eTest, SaveAdvantageKeepsTheBetterDie)
{
	SwitchOn();
	SetUpDuel();
	FifthEditionRules& rules = game->rules5e;
	rules.advantageSaveState = int(advantageState);
	rules.disadvantageSaveState = int(disadvantageState);
	Effect fx = SpellFrom(caster, 3);
	const int dc = 16;
	const int modifier = 6 + EffectSaveBonus(IE_SAVEVSSPELL);

	// both dice come from the simulation RNG; find a pair where the second die is higher
	int rolls = 0;
	while (FreshSpellSave() >= target->GetLastSave().secondThrow[0] && rolls++ < 1000) {}
	const int low = target->GetLastSave().savingThrow[0];
	const int high = target->GetLastSave().secondThrow[0];
	ASSERT_LT(low, high);

	// just enough with the higher die
	const int bonus = dc - (high + modifier);
	EXPECT_FALSE(target->GetSavingThrow(0, bonus, &fx)) << "no advantage: the first die only";

	target->SetSpellState(disadvantageState);
	EXPECT_EQ(rules.SaveAdvantage(*target), -1);
	target->RefreshEffects();

	target->SetSpellState(advantageState);
	EXPECT_EQ(rules.SaveAdvantage(*target), 1);
	EXPECT_TRUE(target->GetSavingThrow(0, bonus, &fx)) << "advantage keeps " << high << " over " << low;

	target->SetSpellState(disadvantageState);
	EXPECT_EQ(rules.SaveAdvantage(*target), 0) << "advantage and disadvantage cancel";
}

TEST_F(Rules5eTest, AttackAdvantageFromBothSides)
{
	FifthEditionRules& rules = game->rules5e;
	EXPECT_EQ(rules.AttackAdvantage(*caster, target), 0);

	rules.advantageAttackState = int(advantageState);
	rules.disadvantageAgainstState = int(disadvantageState);
	EXPECT_EQ(rules.AttackAdvantage(*caster, target), 0);

	caster->SetSpellState(advantageState);
	EXPECT_EQ(rules.AttackAdvantage(*caster, target), 1);
	target->SetSpellState(disadvantageState); // eg. a dodging target
	EXPECT_EQ(rules.AttackAdvantage(*caster, target), 0);
}
// the sample tables of fork/5e/override, with a bg2 CLASS.IDS
class Rules5eSampleTablesTest : public LiveGameTest {
public:
	static void SetUpTestSuite()
	{
		LiveGameTest::SetUpTestSuite();
		path_t ids = "rules5e-classids";
		if (!DirExists(ids) && !MakeDirectory(ids)) return;
		FILE* file = fopen(PathJoin(ids, "class.ids").c_str(), "w");
		if (!file) return;
		fputs("IDS V1.0\n1 MAGE\n2 FIGHTER\n3 CLERIC\n4 THIEF\n5 BARD\n6 PALADIN\n7 FIGHTER_MAGE\n8 FIGHTER_CLERIC\n"
		      "9 FIGHTER_THIEF\n10 FIGHTER_MAGE_THIEF\n11 DRUID\n12 RANGER\n13 MAGE_THIEF\n14 CLERIC_MAGE\n15 CLERIC_THIEF\n"
		      "16 FIGHTER_DRUID\n17 FIGHTER_MAGE_CLERIC\n18 CLERIC_RANGER\n19 SORCERER\n20 MONK\n21 SHAMAN\n",
		      file);
		fclose(file);
		gamedata->AddSource(ids, "5e test class.ids", PLUGIN_RESOURCE_DIRECTORY);
		gamedata->AddSource(PathJoin(core->config.GemRBPath, "..", "fork", "5e", "override"), "5e samples", PLUGIN_RESOURCE_DIRECTORY);
	}
};

TEST_F(Rules5eSampleTablesTest, SamplesParse)
{
	const FifthEditionRules rules = FifthEditionRules::Load();
	EXPECT_TRUE(rules.saves);
	EXPECT_EQ(rules.conBonusMaxLevel, 20);
	EXPECT_TRUE(rules.noSpecialistSlot);
	EXPECT_TRUE(rules.noOppositionSchools);
	EXPECT_TRUE(rules.classBookTypes);
	EXPECT_TRUE(rules.preparedPriests);
	EXPECT_TRUE(rules.spontaneousScrolls);
	EXPECT_TRUE(rules.multiclassTogether);
	EXPECT_EQ(rules.multiclassXPPercent, 75);
	EXPECT_TRUE(rules.dualClass5e);
	EXPECT_EQ(rules.characterLevelCap, 20);
	EXPECT_EQ(rules.multiclassTripleCap, 7);
	EXPECT_EQ(rules.xpPerLevelAbove20, 0);
	EXPECT_FALSE(rules.HasSaveAdvantageStates()) << "the mod fills in its spell states";
	EXPECT_EQ(rules.advantageAttackState, -1);
	EXPECT_EQ(rules.fallbackSaveDC[3], 15);
	EXPECT_EQ(rules.fallbackSaveDC[9], 19);

	ASSERT_EQ(rules.classes.size(), 21u);
	// the bard casts spontaneously; the prepared casters keep clskills.2da's memorising books, which
	// free preparation (FREE_PREPARATION) turns into a hotlist
	EXPECT_EQ(rules.BookType(5, 1), 2); // bard
	EXPECT_EQ(rules.BookType(1, 1), 1); // mage
	EXPECT_EQ(rules.BookType(3, 1), 1); // cleric
	EXPECT_EQ(rules.BookType(6, 1), 1); // paladin
	EXPECT_EQ(rules.BookType(11, 1), 1); // druid
	EXPECT_EQ(rules.BookType(12, 1), 1); // ranger
	EXPECT_EQ(rules.BookType(2, 0), 0); // fighter: no book
	EXPECT_EQ(rules.BookType(14, 1), 1); // cleric/mage: keeps clskills.2da
	// casting abilities and save proficiencies (ClassFeatures.SaveProficiencies)
	EXPECT_EQ(rules.GetClass(1)->castingStat, ieDword(IE_INT));
	EXPECT_EQ(rules.GetClass(3)->castingStat, ieDword(IE_WIS));
	EXPECT_EQ(rules.GetClass(19)->castingStat, ieDword(IE_CHR));
	EXPECT_EQ(rules.GetClass(2)->castingStat, 0u);
	EXPECT_EQ(rules.GetClass(1)->saveProficiencies, 8u | 1u); // wands, spell
	EXPECT_EQ(rules.GetClass(2)->saveProficiencies, 16u | 4u); // poly, death
	EXPECT_EQ(rules.GetClass(12)->saveProficiencies, 16u | 2u); // poly, breath
	EXPECT_EQ(rules.GetClass(19)->saveProficiencies, 4u | 8u); // death, wands

	// the combat rules (core/Combat5e.h) and the host options
	EXPECT_TRUE(rules.conditionAdvantage);
	EXPECT_TRUE(rules.actionEconomy);
	EXPECT_TRUE(rules.offhandBonusAction);
	EXPECT_TRUE(rules.concentration);
	EXPECT_TRUE(rules.upcasting);
	EXPECT_TRUE(rules.oneSlottedSpell);
	EXPECT_TRUE(rules.opportunityAttacks);
	EXPECT_FALSE(rules.turnBased);
	EXPECT_EQ(rules.abilityScoreMethod, 1);
	EXPECT_EQ(rules.levelUpHPRolled, 0);
	EXPECT_EQ(rules.advantageSaveTypeState[2], -1);
	const FifthEditionRules::HostOptions options = rules.GetHostOptions();
	EXPECT_TRUE(options.oneSlottedSpell);
	EXPECT_EQ(options.characterLevelCap, 20);
	EXPECT_EQ(options.multiclassXPPercent, 75);

	// 5espells.2da
	using SpellRules = FifthEditionRules::SpellRules;
	const SpellRules* shield = rules.GetSpell(ResRef("SPWI114"));
	ASSERT_NE(shield, nullptr);
	EXPECT_EQ(shield->action, SpellRules::Action::Reaction);
	EXPECT_EQ(shield->trigger, SpellRules::Trigger::Hit);
	EXPECT_EQ(shield->reactionAC, 5);
	const SpellRules* burningHands = rules.GetSpell(ResRef("SPWI103"));
	ASSERT_NE(burningHands, nullptr);
	EXPECT_EQ(burningHands->action, SpellRules::Action::Action);
	EXPECT_EQ(burningHands->upcastDice, 1);
	EXPECT_EQ(burningHands->upcastSides, 6);
	EXPECT_EQ(rules.GetSpell(ResRef("SPWI112"))->upcastRepeat, 1);
	EXPECT_EQ(rules.GetSpell(ResRef("SPWI118"))->attack, SpellRules::Attack::Ranged);
	EXPECT_EQ(rules.GetSpell(ResRef("SPWI115"))->attack, SpellRules::Attack::Melee);
	EXPECT_TRUE(rules.GetSpell(ResRef("SPPR101"))->concentration);
	EXPECT_EQ(rules.GetSpell(ResRef("SPWI101")), nullptr);
}
}

#endif
