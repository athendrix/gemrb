// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// 5e multiclassing (core/Rules5e.h; 5erules.2da MULTICLASS_TOGETHER, MULTICLASS_XP_PERCENT,
// DUALCLASS_5E): XP thresholds, hit points and the dual-class lockout. GUIScripts/Multiclass5e.py
// has the same formulas, checked with the same numbers in GUIScripts/demo/Tests.py.

#include "../../core/Rules5e.h"

#include <gtest/gtest.h>

namespace GemRB {

using Rules = FifthEditionRules;

// the BG5e mod's XPLEVEL.2DA row (rules-spec section 10): X(1) .. X(20), then unreachable levels
static const std::vector<int> modXP = {
	0, 1500, 4000, 9000, 18000, 35000, 60000, 110000, 175000, 275000,
	425000, 650000, 950000, 1350000, 1850000, 2500000, 3250000, 4100000, 5000000, 6000000,
	100000000, 101000000
};

// hit point tables as the mod writes them (value d1: SIDES 1, ROLLS value): level 1 the maximum, then the average
static std::vector<Rules::HitDie> ModHPTable(int first, int later)
{
	std::vector<Rules::HitDie> table(20, Rules::HitDie { 1, later, 0 });
	table[0].rolls = first;
	return table;
}

static const std::vector<Rules::HitDie> fighterHP = ModHPTable(10, 6); // d10
static const std::vector<Rules::HitDie> mageHP = ModHPTable(6, 4); // d6
static const std::vector<Rules::HitDie> thiefHP = ModHPTable(8, 5); // d8

TEST(Multiclass5e, CharacterLevelXP)
{
	EXPECT_EQ(Rules::CharacterLevelXP(modXP, 0), 0);
	EXPECT_EQ(Rules::CharacterLevelXP(modXP, 1), 0);
	EXPECT_EQ(Rules::CharacterLevelXP(modXP, 2), 1500);
	EXPECT_EQ(Rules::CharacterLevelXP(modXP, 20), 6000000);
	EXPECT_EQ(Rules::CharacterLevelXP(modXP, 23), -1) << "beyond the table";
	EXPECT_EQ(Rules::CharacterLevelXP({}, 2), -1);
}

TEST(Multiclass5e, TwoClassThresholds)
{
	// F/M 1/1 is character level 2 at creation, with no XP
	EXPECT_EQ(Rules::MulticlassXP(modXP, 2, 1, 75), 0);
	// 2/2 = character level 4: 75% of 9000
	EXPECT_EQ(Rules::MulticlassXP(modXP, 2, 2, 75), 6750);
	// 3/3 = 75% of X(6), the spec's example
	EXPECT_EQ(Rules::MulticlassXP(modXP, 2, 3, 75), 26250);
	EXPECT_EQ(Rules::MulticlassXP(modXP, 2, 10, 75), 4500000);
	EXPECT_EQ(Rules::MulticlassXP(modXP, 2, 11, 75), -1) << "capped at 10/10";

	EXPECT_EQ(Rules::MulticlassLevelForXP(modXP, 2, 0, 75), 1);
	EXPECT_EQ(Rules::MulticlassLevelForXP(modXP, 2, 6749, 75), 1);
	EXPECT_EQ(Rules::MulticlassLevelForXP(modXP, 2, 6750, 75), 2);
	EXPECT_EQ(Rules::MulticlassLevelForXP(modXP, 2, 26250, 75), 3);
	EXPECT_EQ(Rules::MulticlassLevelForXP(modXP, 2, 99999999, 75), 10);
}

TEST(Multiclass5e, ThreeClassThresholds)
{
	EXPECT_EQ(Rules::MulticlassXP(modXP, 3, 1, 75), 0);
	// 2/2/2 = character level 6
	EXPECT_EQ(Rules::MulticlassXP(modXP, 3, 2, 75), 26250);
	EXPECT_EQ(Rules::MulticlassXP(modXP, 3, 3, 75), 131250); // 75% of X(9) = 175000
	EXPECT_EQ(Rules::MulticlassXP(modXP, 3, 6, 75), 3075000); // 75% of X(18)
	EXPECT_EQ(Rules::MulticlassXP(modXP, 3, 7, 75), -1) << "capped at 6/6/6";

	EXPECT_EQ(Rules::MulticlassLevelForXP(modXP, 3, 26249, 75), 1);
	EXPECT_EQ(Rules::MulticlassLevelForXP(modXP, 3, 26250, 75), 2);
	EXPECT_EQ(Rules::MulticlassLevelForXP(modXP, 3, 99999999, 75), 6);
}

TEST(Multiclass5e, ThresholdPercent)
{
	EXPECT_EQ(Rules::MulticlassXP(modXP, 2, 2, 100), 9000);
	EXPECT_EQ(Rules::MulticlassXP(modXP, 2, 2, 50), 4500);
	// rounded up
	EXPECT_EQ(Rules::MulticlassXP({ 0, 1001 }, 2, 1, 75), 0);
	EXPECT_EQ(Rules::MulticlassXP({ 0, 1001 }, 1, 2, 75), 751);
	// no overflow with large thresholds
	EXPECT_EQ(Rules::MulticlassXP({ 0, 2000000000 }, 1, 2, 75), 1500000000);
}

TEST(Multiclass5e, DualClassThresholds)
{
	// dual-classed at level 5: new class level n needs X(5 + n), no discount
	EXPECT_EQ(Rules::DualClassXP(modXP, 5, 1), 35000);
	EXPECT_EQ(Rules::DualClassXP(modXP, 5, 2), 60000);
	EXPECT_EQ(Rules::DualClassXP(modXP, 5, 15), 6000000);
	EXPECT_EQ(Rules::DualClassXP(modXP, 5, 16), -1) << "capped at character level 20";

	EXPECT_EQ(Rules::DualClassLevelForXP(modXP, 5, 1, 59999), 1);
	EXPECT_EQ(Rules::DualClassLevelForXP(modXP, 5, 1, 60000), 2);
	EXPECT_EQ(Rules::DualClassLevelForXP(modXP, 5, 1, 99999999), 15);
	EXPECT_EQ(Rules::DualClassLevelForXP(modXP, 5, 3, 0), 3) << "never down";
}

TEST(Multiclass5e, LevelHitPoints)
{
	// the mod's value d1 rows
	EXPECT_EQ(Rules::LevelHitPoints({ 1, 10, 0 }, true), 10);
	EXPECT_EQ(Rules::LevelHitPoints({ 1, 6, 0 }, false), 6);
	// 2e style dice: the maximum, or die / 2 + 1 per die
	EXPECT_EQ(Rules::LevelHitPoints({ 10, 1, 0 }, true), 10);
	EXPECT_EQ(Rules::LevelHitPoints({ 10, 1, 0 }, false), 6);
	EXPECT_EQ(Rules::LevelHitPoints({ 6, 1, 0 }, false), 4);
	EXPECT_EQ(Rules::LevelHitPoints({ 8, 1, 0 }, false), 5);
	EXPECT_EQ(Rules::LevelHitPoints({ 12, 1, 0 }, false), 7);
	EXPECT_EQ(Rules::LevelHitPoints({ 4, 2, 1 }, false), 7);
	// no roll: just the bonus
	EXPECT_EQ(Rules::LevelHitPoints({ 0, 0, 3 }, false), 3);
}

TEST(Multiclass5e, FighterMageHitPoints)
{
	const int con = 2; // CON 14
	// creation: fighter maximum + mage average, CON for both class levels
	int dice = Rules::MulticlassHitPoints({ { &fighterHP, 0, 1 }, { &mageHP, 0, 1 } });
	EXPECT_EQ(dice, 10 + 4);
	EXPECT_EQ(dice + con * Rules::ConBonusLevels(2, 20), 18);

	// 1/1 -> 2/2: both averages
	EXPECT_EQ(Rules::MulticlassHitPoints({ { &fighterHP, 1, 2 }, { &mageHP, 1, 2 } }), 6 + 4);
	// started at 3/3 (with XP): one maximum, everything else average
	EXPECT_EQ(Rules::MulticlassHitPoints({ { &fighterHP, 0, 3 }, { &mageHP, 0, 3 } }), 10 + 6 + 6 + 4 * 3);

	// the mage first: its maximum, the fighter's average
	EXPECT_EQ(Rules::MulticlassHitPoints({ { &mageHP, 0, 1 }, { &fighterHP, 0, 1 } }), 6 + 6);
}

TEST(Multiclass5e, FighterMageThiefHitPoints)
{
	const int con = 3;
	int dice = Rules::MulticlassHitPoints({ { &fighterHP, 0, 1 }, { &mageHP, 0, 1 }, { &thiefHP, 0, 1 } });
	EXPECT_EQ(dice, 10 + 4 + 5);
	EXPECT_EQ(dice + con * Rules::ConBonusLevels(3, 20), 28);
	// 1/1/1 -> 2/2/2
	dice = Rules::MulticlassHitPoints({ { &fighterHP, 1, 2 }, { &mageHP, 1, 2 }, { &thiefHP, 1, 2 } });
	EXPECT_EQ(dice, 6 + 4 + 5);
	EXPECT_EQ(Rules::ConBonusLevels(6, 20) - Rules::ConBonusLevels(3, 20), 3) << "CON per class level";
}

TEST(Multiclass5e, DualClassHitPoints)
{
	// a level 5 fighter takes mage level 1: the average, not the maximum
	EXPECT_EQ(Rules::MulticlassHitPoints({ { &mageHP, 0, 1 }, { nullptr, 5, 5 } }), 4);
	EXPECT_EQ(Rules::MulticlassHitPoints({ { &mageHP, 1, 3 }, { nullptr, 5, 5 } }), 8);
	// at least 1 per level
	const std::vector<Rules::HitDie> none(3);
	EXPECT_EQ(Rules::MulticlassHitPoints({ { &none, 1, 3 } }), 2);
}

TEST(Multiclass5e, ConBonusLevels)
{
	EXPECT_EQ(Rules::ConBonusLevels(6, 20), 6);
	EXPECT_EQ(Rules::ConBonusLevels(20, 20), 20);
	EXPECT_EQ(Rules::ConBonusLevels(24, 20), 20);
	// with the bg2 CONBONLVL (CON_BONUS_LEVEL off): capped per character level
	EXPECT_EQ(Rules::ConBonusLevels(12, 9), 9);
	EXPECT_EQ(Rules::ConBonusLevels(-1, 9), 0);
}

TEST(Multiclass5e, DualClassLockout)
{
	Rules rules;
	// 2e: a fighter 7 that dual-classed is locked out until the new class passes it
	// (the average of 7 and 1..7 is at most 7; of 7 and 8, 8)
	EXPECT_TRUE(rules.DualClassInactive(7, 4));
	EXPECT_TRUE(rules.DualClassInactive(7, 7));
	EXPECT_FALSE(rules.DualClassInactive(7, 8));
	rules.dualClass5e = true;
	EXPECT_FALSE(rules.DualClassInactive(7, 4));
	EXPECT_FALSE(rules.DualClassInactive(7, 7));
}

}
