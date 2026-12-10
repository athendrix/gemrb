// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Optional D&D 5th edition rules, switched on by game data (fork/5e/README.md).
// Without the tables every switch is off and the engine plays by the game's own rules.

#ifndef RULES5E_H
#define RULES5E_H

#include "exports.h"
#include "ie_types.h"

#include <array>
#include <map>

namespace GemRB {

class Actor;
struct Effect;

/**
 * The 5e rule switches of a game: read once from 5erules.2da (switches), 5eclass.2da (per class
 * data) and 5esavedc.2da (DCs of casters without a casting class) when the game is created, and
 * kept with the game, so every peer of a game plays by the same rules.
 */
struct GEM_EXPORT FifthEditionRules {
	struct ClassRules {
		int bookType = -1; // replaces the BOOKTYPE of clskills.2da (with CLASS_BOOKTYPES); -1 keeps it
		ieDword castingStat = 0; // IE_INT, IE_WIS, IE_CHA, ...: the spell save DC ability; 0 for none
		ieDword saveProficiencies = 0; // saving throw types, bits as in the effect's save field (1 spell ... 16 polymorph)
	};

	// SAVES: d20 + ability modifier + proficiency against 8 + proficiency + casting modifier
	bool saves = false;
	// CON_BONUS_LEVEL: the last level with a constitution hit point bonus; 0 keeps CONBONLVL of classes.2da
	int conBonusMaxLevel = 0;
	// NO_SPECIALIST_SLOT: specialist wizards get no extra spell slot per level (GUI scripts)
	bool noSpecialistSlot = false;
	// NO_OPPOSITION: specialist wizards can learn every school and learn their own no more easily
	bool noOppositionSchools = false;
	// CLASS_BOOKTYPES: the BOOKTYPE column of 5eclass.2da replaces the one of clskills.2da
	bool classBookTypes = false;
	// PREPARED_PRIESTS: spontaneous priest books choose their spells at level up (GUI scripts)
	bool preparedPriests = false;
	// SPONTANEOUS_SCROLLS: spontaneous arcane casters can learn spells from scrolls (GUI scripts)
	bool spontaneousScrolls = false;

	// spell states (SPLSTATE.IDS values) for advantage and disadvantage; -1 for none
	int advantageAttackState = -1; // ADV_ATTACK: the actor's attack rolls
	int disadvantageAttackState = -1; // DISADV_ATTACK
	int advantageAgainstState = -1; // ADV_AGAINST: attack rolls against the actor
	int disadvantageAgainstState = -1; // DISADV_AGAINST
	int advantageSaveState = -1; // ADV_SAVE: the actor's saving throws
	int disadvantageSaveState = -1; // DISADV_SAVE

	// DC by spell level (0-9) for effects whose caster has no casting class (items, traps, monsters)
	std::array<int, 10> fallbackSaveDC { 12, 13, 14, 15, 16, 17, 18, 18, 19, 19 };

	std::map<ieDword, ClassRules> classes; // by class ID (CLASS.IDS)

	/** Reads the tables; every switch stays off when 5erules.2da is missing. */
	static FifthEditionRules Load();
	/** The rules of the newest game: the one being loaded, or else the current one. All off without a game. */
	static const FifthEditionRules& Active();
	/** Game uses these to make its rules the active ones while it is the newest game. */
	static void SetActive(const FifthEditionRules* rules);
	static const FifthEditionRules* GetRegisteredActive();

	const ClassRules* GetClass(ieDword classID) const;
	/** The book type for this class with CLASS_BOOKTYPES on, else the given one from clskills.2da. */
	int BookType(ieDword classID, int tableBookType) const;
	/** The last level with a constitution hit point bonus, given the one of classes.2da. */
	int ConBonusLevelCap(int tableCap) const;

	/** +2 at levels 1-4, rising by one every 4 levels to +6 at 17 and later. */
	static int ProficiencyBonus(int level);
	/** floor((score - 10) / 2) */
	static int AbilityModifier(int score);
	/** The ability a 5e save of this engine save type (0 spell ... 4 polymorph) uses. */
	static ieDword SaveAbility(ieDword type, const Actor& actor);

	/** d20 + this is the 5e save: ability modifier, proficiency if proficient, effect bonuses on the save stat. */
	int SaveModifier(const Actor& target, ieDword type) const;
	/** 8 + proficiency + casting modifier of the caster, or the fallback for the spell level. */
	int SaveDC(const Actor* caster, const Effect* fx) const;

	/** 1 for advantage, -1 for disadvantage, 0 for neither or both. */
	static int Combine(bool advantage, bool disadvantage);
	int AttackAdvantage(const Actor& attacker, const Actor* target) const;
	int SaveAdvantage(const Actor& actor) const;
	bool HasSaveAdvantageStates() const;
};

}

#endif
