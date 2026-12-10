// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Rules5e.h"

#include "globals.h"
#include "ie_stats.h"

#include "Effect.h"
#include "GameData.h"
#include "Interface.h"
#include "SymbolMgr.h"
#include "TableMgr.h"

#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Strings/String.h"

#include <algorithm>
#include <cstdlib>

namespace GemRB {

static const FifthEditionRules* activeRules = nullptr;

static bool IsNumber(const std::string& text)
{
	if (text.empty()) return false;
	size_t start = text[0] == '-' ? 1 : 0;
	return start < text.size() && std::all_of(text.begin() + start, text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// STR, DEX, CON, INT, WIS, CHA; 0 for anything else ('*')
static ieDword AbilityStat(const std::string& name)
{
	static const std::map<std::string, ieDword> abilities = {
		{ "STR", IE_STR }, { "DEX", IE_DEX }, { "CON", IE_CON }, { "INT", IE_INT }, { "WIS", IE_WIS }, { "CHA", IE_CHR }
	};
	std::string upper = name;
	std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return char(toupper(c)); });
	auto it = abilities.find(upper);
	return it == abilities.end() ? 0 : it->second;
}

// SPELL, BREATH, DEATH, WANDS, POLY (the engine's save types) as a comma separated list
static ieDword SaveBits(const std::string& list)
{
	static const std::map<std::string, ieDword> saves = {
		{ "SPELL", 1 }, { "BREATH", 2 }, { "DEATH", 4 }, { "WANDS", 8 }, { "POLY", 16 }
	};
	ieDword bits = 0;
	for (std::string name : Explode<std::string, std::string>(list, ',')) {
		std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(toupper(c)); });
		auto it = saves.find(name);
		if (it != saves.end()) {
			bits |= it->second;
		} else if (name != "*") {
			Log(WARNING, "Rules5e", "Unknown saving throw '{}' in 5eclass.2da", name);
		}
	}
	return bits;
}

FifthEditionRules FifthEditionRules::Load()
{
	FifthEditionRules rules;
	AutoTable switches = gamedata->LoadTable("5erules", true);
	if (!switches) return rules;

	for (TableMgr::index_t row = 0; row < switches->GetRowCount(); ++row) {
		const std::string& name = switches->GetRowName(row);
		int value = switches->QueryFieldSigned<int>(row, TableMgr::index_t(0));
		if (name == "SAVES") {
			rules.saves = value != 0;
		} else if (name == "CON_BONUS_LEVEL") {
			rules.conBonusMaxLevel = std::max(0, value);
		} else if (name == "NO_SPECIALIST_SLOT") {
			rules.noSpecialistSlot = value != 0;
		} else if (name == "NO_OPPOSITION") {
			rules.noOppositionSchools = value != 0;
		} else if (name == "CLASS_BOOKTYPES") {
			rules.classBookTypes = value != 0;
		} else if (name == "PREPARED_PRIESTS") {
			rules.preparedPriests = value != 0;
		} else if (name == "SPONTANEOUS_SCROLLS") {
			rules.spontaneousScrolls = value != 0;
		} else if (name == "ADV_ATTACK") {
			rules.advantageAttackState = value;
		} else if (name == "DISADV_ATTACK") {
			rules.disadvantageAttackState = value;
		} else if (name == "ADV_AGAINST") {
			rules.advantageAgainstState = value;
		} else if (name == "DISADV_AGAINST") {
			rules.disadvantageAgainstState = value;
		} else if (name == "ADV_SAVE") {
			rules.advantageSaveState = value;
		} else if (name == "DISADV_SAVE") {
			rules.disadvantageSaveState = value;
		} else {
			Log(WARNING, "Rules5e", "Unknown switch '{}' in 5erules.2da", name);
		}
	}

	AutoTable classTable = gamedata->LoadTable("5eclass", true);
	if (classTable) {
		int classSymbols = core->LoadSymbol("class");
		auto classIDs = classSymbols >= 0 ? core->GetSymbol(classSymbols) : nullptr;
		auto bookColumn = classTable->GetColumnIndex("BOOKTYPE");
		auto castingColumn = classTable->GetColumnIndex("CASTING");
		auto savesColumn = classTable->GetColumnIndex("SAVES");
		for (TableMgr::index_t row = 0; row < classTable->GetRowCount(); ++row) {
			const std::string& name = classTable->GetRowName(row);
			int classID = IsNumber(name) ? atoi(name.c_str()) : (classIDs ? classIDs->GetValue(name) : -1);
			if (classID <= 0) {
				Log(WARNING, "Rules5e", "Unknown class '{}' in 5eclass.2da", name);
				continue;
			}
			ClassRules& cls = rules.classes[ieDword(classID)];
			const std::string& bookType = classTable->QueryField(row, bookColumn);
			if (IsNumber(bookType)) cls.bookType = atoi(bookType.c_str());
			cls.castingStat = AbilityStat(classTable->QueryField(row, castingColumn));
			cls.saveProficiencies = SaveBits(classTable->QueryField(row, savesColumn));
		}
	}

	AutoTable dcTable = gamedata->LoadTable("5esavedc", true);
	if (dcTable) {
		for (size_t level = 0; level < rules.fallbackSaveDC.size(); ++level) {
			auto row = dcTable->GetRowIndex(std::to_string(level));
			if (row == TableMgr::npos) continue;
			rules.fallbackSaveDC[level] = dcTable->QueryFieldSigned<int>(row, TableMgr::index_t(0));
		}
	}
	return rules;
}

const FifthEditionRules& FifthEditionRules::Active()
{
	static const FifthEditionRules off;
	return activeRules ? *activeRules : off;
}

void FifthEditionRules::SetActive(const FifthEditionRules* rules)
{
	activeRules = rules;
}

const FifthEditionRules* FifthEditionRules::GetRegisteredActive()
{
	return activeRules;
}

const FifthEditionRules::ClassRules* FifthEditionRules::GetClass(ieDword classID) const
{
	auto it = classes.find(classID);
	return it == classes.end() ? nullptr : &it->second;
}

int FifthEditionRules::BookType(ieDword classID, int tableBookType) const
{
	if (!classBookTypes) return tableBookType;
	const ClassRules* cls = GetClass(classID);
	return cls && cls->bookType >= 0 ? cls->bookType : tableBookType;
}

int FifthEditionRules::ConBonusLevelCap(int tableCap) const
{
	return conBonusMaxLevel > 0 ? conBonusMaxLevel : tableCap;
}

int FifthEditionRules::ProficiencyBonus(int level)
{
	level = Clamp(level, 1, 17);
	return 2 + (level - 1) / 4;
}

int FifthEditionRules::AbilityModifier(int score)
{
	// floor, also for scores below 10
	int diff = score - 10;
	return diff >= 0 ? diff / 2 : -((1 - diff) / 2);
}

ieDword FifthEditionRules::SaveAbility(ieDword type, const Actor& actor)
{
	switch (type) {
		case 0: // spell
			return IE_WIS;
		case 1: // breath
			return IE_DEX;
		case 2: // death
			return IE_CON;
		case 3: // wands: the better of the two
			return actor.GetStat(IE_CHR) > actor.GetStat(IE_INT) ? IE_CHR : IE_INT;
		default: // polymorph
			return IE_STR;
	}
}

// the engine's save stats, in save type order
static const std::array<unsigned int, 5> saveStats = { IE_SAVEVSSPELL, IE_SAVEVSBREATH, IE_SAVEVSDEATH, IE_SAVEVSWANDS, IE_SAVEVSPOLY };

int FifthEditionRules::SaveModifier(const Actor& target, ieDword type) const
{
	int modifier = AbilityModifier(int(target.GetStat(SaveAbility(type, target))));
	const ClassRules* cls = GetClass(target.GetBase(IE_CLASS));
	if (cls && cls->saveProficiencies & (1 << type)) {
		modifier += ProficiencyBonus(int(target.GetHighestLevel()));
	}
	// effects (items, spells) improve 2e saves by lowering the save stat
	unsigned int stat = saveStats[std::min<size_t>(type, saveStats.size() - 1)];
	modifier += int(target.GetBase(stat)) - int(target.GetStat(stat));
	return modifier;
}

int FifthEditionRules::SaveDC(const Actor* caster, const Effect* fx) const
{
	const ClassRules* cls = caster ? GetClass(caster->GetBase(IE_CLASS)) : nullptr;
	if (cls && cls->castingStat) {
		return 8 + ProficiencyBonus(int(caster->GetHighestLevel())) + AbilityModifier(int(caster->GetStat(cls->castingStat)));
	}
	size_t level = fx ? std::min<size_t>(fx->SpellLevel, fallbackSaveDC.size() - 1) : 0;
	return fallbackSaveDC[level];
}

int FifthEditionRules::Combine(bool advantage, bool disadvantage)
{
	if (advantage == disadvantage) return 0;
	return advantage ? 1 : -1;
}

static bool InState(const Actor* actor, int state)
{
	return actor && state >= 0 && actor->HasSpellState(ieDword(state));
}

int FifthEditionRules::AttackAdvantage(const Actor& attacker, const Actor* target) const
{
	bool advantage = InState(&attacker, advantageAttackState) || InState(target, advantageAgainstState);
	bool disadvantage = InState(&attacker, disadvantageAttackState) || InState(target, disadvantageAgainstState);
	return Combine(advantage, disadvantage);
}

int FifthEditionRules::SaveAdvantage(const Actor& actor) const
{
	return Combine(InState(&actor, advantageSaveState), InState(&actor, disadvantageSaveState));
}

bool FifthEditionRules::HasSaveAdvantageStates() const
{
	return advantageSaveState >= 0 || disadvantageSaveState >= 0;
}

}
