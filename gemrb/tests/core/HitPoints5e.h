// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The 5e maximum hit points the bg5e mod's companions should show in the game (the mod's rules-spec 3.4,
// fork/5e/README.md "Hit points"): an independent reckoning from the creature's class, levels and CON, for the
// real-data tests to hold the engine and the mod's files to.

#ifndef GEMRB_TESTS_HITPOINTS5E_H
#define GEMRB_TESTS_HITPOINTS5E_H

#include "ie_stats.h"

#include "../../core/Rules5e.h"
#include "../../core/Scriptable/Actor.h"
#include "../../core/SessionLevelUp.h"
#include "../../core/Spellbook.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <map>
#include <string>
#include <vector>

namespace GemRB {

/**
	 * Level 1 at the hit die's maximum, every later level its average (die / 2 + 1), the CON modifier at every level
	 * up to 20; a multiclass or dual-class (the fork's rules: its classes level together) counts each class's levels
	 * with that class's die, the first class's first level (a dual-class's original class) at the maximum. -1 for a
	 * class the mod does not convert.
	 */
inline int Expected5eMaxHp(const Actor& actor, int con = -1)
{
	// CLASS.IDS: the 5e hit die (multiclasses: each class's, in the level fields' order), as the mod's Companions
	static const std::map<int, std::vector<int>> dice {
		{ 1, { 6 } }, { 2, { 10 } }, { 3, { 8 } }, { 4, { 8 } }, { 5, { 8 } }, { 6, { 10 } }, { 11, { 8 } }, { 12, { 10 } }, { 19, { 6 } }, { 20, { 8 } }, { 21, { 8 } }, { 7, { 10, 6 } }, { 8, { 10, 8 } }, { 9, { 10, 8 } }, { 10, { 10, 6, 8 } }, { 13, { 6, 8 } }, { 14, { 8, 6 } }, { 15, { 8, 8 } }, { 16, { 10, 8 } }, { 17, { 10, 6, 8 } }, { 18, { 8, 10 } }
	};
	// the original class flag of each level field (MC_WAS_*), for a dual-class's first class
	static const std::map<int, std::vector<ieDword>> parts {
		{ 7, { MC_WAS_FIGHTER, MC_WAS_MAGE } }, { 8, { MC_WAS_FIGHTER, MC_WAS_CLERIC } }, { 9, { MC_WAS_FIGHTER, MC_WAS_THIEF } }, { 13, { MC_WAS_MAGE, MC_WAS_THIEF } }, { 14, { MC_WAS_CLERIC, MC_WAS_MAGE } }, { 15, { MC_WAS_CLERIC, MC_WAS_THIEF } }, { 16, { MC_WAS_FIGHTER, MC_WAS_DRUID } }, { 18, { MC_WAS_CLERIC, MC_WAS_RANGER } }
	};
	const auto die = dice.find(int(actor.GetBase(IE_CLASS)));
	if (die == dice.end()) return -1;
	const std::array<int, 3> levels { int(actor.GetBase(IE_LEVEL)), int(actor.GetBase(IE_LEVEL2)), int(actor.GetBase(IE_LEVEL3)) };
	size_t first = 0;
	const ieDword original = actor.GetBase(IE_MC_FLAGS) & MC_WAS_ANY;
	const auto part = parts.find(int(actor.GetBase(IE_CLASS)));
	if (std::bitset<32>(original).count() == 1 && part != parts.end()) {
		const auto at = std::find(part->second.begin(), part->second.end(), original);
		if (at != part->second.end()) first = size_t(at - part->second.begin());
	}
	int hp = 0;
	int conLevels = 0;
	for (size_t i = 0; i < die->second.size(); ++i) {
		const int sides = die->second[i];
		const int level = std::min(std::max(levels[i], 0), 20);
		if (level == 0) continue;
		conLevels += level;
		hp += i == first ? sides + (level - 1) * (sides / 2 + 1) : level * (sides / 2 + 1);
	}
	const int modifier = FifthEditionRules::AbilityModifier(con < 0 ? int(actor.GetBase(IE_CON)) : con);
	return std::max(1, hp + modifier * conLevels);
}

/** The memorisable slots of the priest and wizard books, e.g. "P433 W433" (trailing empty levels left out). */
inline std::string SpellSlotsText(const Actor& actor)
{
	std::string text;
	for (const auto& book : { std::make_pair('P', IE_SPELL_TYPE_PRIEST), std::make_pair('W', IE_SPELL_TYPE_WIZARD) }) {
		std::string counts;
		size_t used = 0;
		for (unsigned int level = 0; level < actor.spellbook.GetSpellLevelCount(book.second); ++level) {
			const int count = actor.spellbook.GetMemorizableSpellsCount(book.second, level, false);
			counts += std::to_string(count);
			if (count > 0) used = counts.size();
		}
		if (used == 0) continue;
		if (!text.empty()) text += ' ';
		text += book.first + counts.substr(0, used);
	}
	return text;
}

/**
 * Whether a character's class levels are settled by the fork's rules (rules-spec 7.4): no level-up due for its XP, and
 * one due at the next level's XP (an engine multiclass: every class one up, at MULTICLASS_XP_PERCENT of the character
 * level's XP; a dual-class: the new class, at X(old + new); a single class: per-class levels, at X(level + 1)). Empty
 * when it is, else what is wrong. The XP is put back.
 */
inline std::string LevelsSettledProblem(Actor& actor)
{
	const FifthEditionRules& rules = FifthEditionRules::Active();
	const std::vector<int> table = FifthEditionRules::LoadXPTable("FIGHTER");
	const ieDword xp = actor.GetBase(IE_XP);
	const ieDword cls = actor.GetBase(IE_CLASS);
	const std::array<int, 3> levels { int(actor.GetBase(IE_LEVEL)), int(actor.GetBase(IE_LEVEL2)), int(actor.GetBase(IE_LEVEL3)) };
	std::string problem;
	auto fail = [&problem](const std::string& what) {
		if (problem.empty()) problem = what;
	};
	if (actor.IsMultiClassed() || actor.IsDualClassed()) {
		SessionLevelUp::Offer offer;
		std::string why;
		if (SessionLevelUp::Offered(actor, offer, &why))
			fail("a level-up is due at its XP");
		else if (why != "no level is due")
			fail("no level-up: " + why);
		// a dual-class's next level is X(old + new + 1); a multiclass's every class one up
		const int classes = actor.IsDualClassed() ? 1 : (cls == 10 || cls == 17 ? 3 : 2);
		const int next = actor.IsDualClassed() ? rules.LevelUpXP(table, rules.CharacterLevel(actor) + 1) : rules.MulticlassXP(table, classes, levels[0] + 1);
		if (next >= 0 && problem.empty()) {
			actor.SetBase(IE_XP, ieDword(next));
			if (!SessionLevelUp::Offered(actor, offer, &why)) {
				fail("no level-up at the next level's XP: " + why);
			} else if (offer.diffs[0] + offer.diffs[1] + offer.diffs[2] != classes) {
				fail("not one level in each class");
			}
			actor.SetBase(IE_XP, xp);
		}
		return problem;
	}
	ClassLevels5e taken;
	taken.Set(cls, levels[0]);
	const auto score = [&actor](ieDword stat) { return int(actor.GetStat(stat)); };
	if (rules.CheckClassLevelUp(taken, cls, score, int(xp), table) != FifthEditionRules::ClassLevelUp::NotEnoughXP && levels[0] < 20) fail("a level-up is due at its XP");
	const int next = rules.CharacterLevelXP(table, levels[0] + 1);
	if (levels[0] < 20 && rules.CheckClassLevelUp(taken, cls, score, next, table) != FifthEditionRules::ClassLevelUp::Ok) fail("no level-up at the next level's XP");
	return problem;
}

/** A single class's 5e maximum at a level: the die's maximum, then its average, CON at every level. */
inline int Expected5eMaxHp(int sides, int level, int con)
{
	return std::max(1, sides + (level - 1) * (sides / 2 + 1) + level * FifthEditionRules::AbilityModifier(con));
}
}

#endif
