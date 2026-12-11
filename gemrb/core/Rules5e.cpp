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
#include <cstdint>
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

// PREREQ of 5eclass.2da: alternatives separated by '|', each a '+' separated list of minimums such as
// STR13: "STR13|DEX13" (fighter), "DEX13+WIS13" (monk); '*' for none
static std::vector<std::vector<FifthEditionRules::AbilityMinimum>> Prerequisites(const std::string& text)
{
	std::vector<std::vector<FifthEditionRules::AbilityMinimum>> alternatives;
	if (text.empty() || text == "*") return alternatives;
	for (const std::string& alternative : Explode<std::string, std::string>(text, '|')) {
		std::vector<FifthEditionRules::AbilityMinimum> minimums;
		for (const std::string& term : Explode<std::string, std::string>(alternative, '+')) {
			FifthEditionRules::AbilityMinimum minimum;
			minimum.stat = term.size() > 3 ? AbilityStat(term.substr(0, 3)) : 0;
			const std::string score = term.size() > 3 ? term.substr(3) : std::string();
			if (!minimum.stat || !IsNumber(score)) {
				Log(WARNING, "Rules5e", "Unknown prerequisite '{}' in 5eclass.2da", term);
				continue;
			}
			minimum.score = atoi(score.c_str());
			minimums.push_back(minimum);
		}
		if (!minimums.empty()) alternatives.push_back(std::move(minimums));
	}
	return alternatives;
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
		} else if (name == "PER_CLASS_LEVELS") {
			rules.perClassLevels = value != 0;
		} else if (name == "CHARACTER_LEVEL_CAP") {
			rules.characterLevelCap = std::max(0, value);
		} else if (name == "XP_PER_LEVEL_ABOVE_20") {
			rules.xpPerLevelAbove20 = std::max(0, value);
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
		auto prereqColumn = classTable->GetColumnIndex("PREREQ");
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
			if (prereqColumn != TableMgr::npos) {
				cls.prerequisites = Prerequisites(classTable->QueryField(row, prereqColumn));
			}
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

bool ClassLevels5e::Empty() const
{
	return std::all_of(levels.begin(), levels.end(), [](uint8_t level) { return level == 0; });
}

int ClassLevels5e::Get(ieDword classID) const
{
	return classID < MaxClassID ? levels[classID] : 0;
}

void ClassLevels5e::Set(ieDword classID, int level)
{
	if (classID < MaxClassID) levels[classID] = uint8_t(Clamp(level, 0, 255));
}

int ClassLevels5e::Total() const
{
	int total = 0;
	for (const uint8_t level : levels) {
		total += level;
	}
	return total;
}

std::vector<std::pair<ieDword, int>> ClassLevels5e::Taken() const
{
	std::vector<std::pair<ieDword, int>> taken;
	for (ieDword classID = 0; classID < MaxClassID; ++classID) {
		if (levels[classID]) taken.emplace_back(classID, levels[classID]);
	}
	return taken;
}

int FifthEditionRules::CharacterLevelXP(const std::vector<int>& xpTable, int characterLevel) const
{
	if (characterLevel <= 1) return 0;
	if (characterLevel <= MaxClassLevel) {
		return size_t(characterLevel) <= xpTable.size() ? xpTable[characterLevel - 1] : -1;
	}
	if (xpTable.size() < size_t(MaxClassLevel)) return -1;
	int64_t last = xpTable[MaxClassLevel - 1];
	int64_t step = xpPerLevelAbove20 > 0 ? xpPerLevelAbove20 : last - xpTable[MaxClassLevel - 2];
	int64_t xp = last + std::max<int64_t>(step, 0) * (characterLevel - MaxClassLevel);
	return int(std::min<int64_t>(xp, INT32_MAX));
}

bool FifthEditionRules::CharacterLevelAllowed(int characterLevel) const
{
	return characterLevelCap <= 0 || characterLevel <= characterLevelCap;
}

int FifthEditionRules::LevelUpXP(const std::vector<int>& xpTable, int characterLevel) const
{
	if (!CharacterLevelAllowed(characterLevel)) return -1;
	return CharacterLevelXP(xpTable, characterLevel);
}

std::vector<int> FifthEditionRules::LoadXPTable(const std::string& className)
{
	std::vector<int> xp;
	AutoTable table = gamedata->LoadTable("xplevel", true);
	if (!table) return xp;
	auto row = table->GetRowIndex(className);
	if (row == TableMgr::npos) return xp;
	for (TableMgr::index_t col = 0; col < table->GetColumnCount(row); ++col) {
		xp.push_back(table->QueryFieldSigned<int>(row, col));
	}
	return xp;
}

int FifthEditionRules::LevelHitPoints(const HitDie& die, bool maximum)
{
	if (die.rolls <= 0 || die.sides <= 0) return die.bonus;
	if (maximum) return die.rolls * die.sides + die.bonus;
	// die / 2 + 1 per die, as 5e's fixed hit points: the average rounded up
	return die.rolls * (die.sides / 2 + 1) + die.bonus;
}

std::vector<FifthEditionRules::HitDie> FifthEditionRules::LoadHitDice(const std::string& rowName)
{
	std::vector<HitDie> dice;
	AutoTable hpClass = gamedata->LoadTable("hpclass", true);
	if (!hpClass) return dice;
	auto row = hpClass->GetRowIndex(rowName);
	if (row == TableMgr::npos) return dice;
	AutoTable table = gamedata->LoadTable(ResRef(hpClass->QueryField(row, TableMgr::index_t(0))), true);
	if (!table) return dice;
	for (TableMgr::index_t level = 0; level < table->GetRowCount(); ++level) {
		HitDie die;
		die.sides = table->QueryFieldSigned<int>(level, TableMgr::index_t(0));
		die.rolls = table->QueryFieldSigned<int>(level, TableMgr::index_t(1));
		die.bonus = table->QueryFieldSigned<int>(level, TableMgr::index_t(2));
		dice.push_back(die);
	}
	return dice;
}

bool FifthEditionRules::IsPerClassClass(ieDword classID)
{
	// mage, fighter, cleric, thief, bard, paladin, druid, ranger, sorcerer, monk, shaman;
	// 7-10 and 13-18 are multiclasses (barbarian is a fighter kit)
	switch (classID) {
		case 1:
		case 2:
		case 3:
		case 4:
		case 5:
		case 6:
		case 11:
		case 12:
		case 19:
		case 20:
		case 21:
			return true;
		default:
			return false;
	}
}

bool FifthEditionRules::MeetsPrerequisites(ieDword classID, const std::function<int(ieDword)>& abilityScore) const
{
	const ClassRules* cls = GetClass(classID);
	if (!cls || cls->prerequisites.empty()) return true;
	return std::any_of(cls->prerequisites.begin(), cls->prerequisites.end(), [&](const std::vector<AbilityMinimum>& minimums) {
		return std::all_of(minimums.begin(), minimums.end(), [&](const AbilityMinimum& minimum) {
			return abilityScore(minimum.stat) >= minimum.score;
		});
	});
}

FifthEditionRules::ClassLevelUp FifthEditionRules::CheckClassLevelUp(const ClassLevels5e& levels, ieDword classID,
								     const std::function<int(ieDword)>& abilityScore, int xp, const std::vector<int>& xpTable) const
{
	if (!perClassLevels) return ClassLevelUp::SwitchOff;
	if (!IsPerClassClass(classID) || levels.Empty()) return ClassLevelUp::NotAClass;

	int classLevel = levels.Get(classID);
	if (classLevel == 0) {
		// a new class: the prerequisites of the classes taken and of the new one
		if (!MeetsPrerequisites(classID, abilityScore)) return ClassLevelUp::Prerequisites;
		for (const auto& taken : levels.Taken()) {
			if (!MeetsPrerequisites(taken.first, abilityScore)) return ClassLevelUp::Prerequisites;
		}
	}
	if (classLevel >= MaxClassLevel) return ClassLevelUp::ClassCap;

	int nextLevel = levels.Total() + 1;
	if (!CharacterLevelAllowed(nextLevel)) return ClassLevelUp::CharacterCap;
	if (!xpTable.empty()) {
		int needed = CharacterLevelXP(xpTable, nextLevel);
		if (needed < 0 || xp < needed) return ClassLevelUp::NotEnoughXP;
	}
	return ClassLevelUp::Ok;
}

int FifthEditionRules::ClassLevelHitPoints(const std::vector<HitDie>& table, int classLevel)
{
	if (table.empty() || classLevel <= 0) return 0;
	// rows from 0 (class level 1); only the very first character level uses row 0, its maximum
	int row = std::min(std::max(classLevel - 1, 1), int(table.size()) - 1);
	return std::max(1, LevelHitPoints(table[row], false));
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
	ieDword castingStat = cls ? cls->castingStat : 0;
	// per-class levels: the best casting ability of the classes taken (the spell's class isn't known here)
	if (caster && !caster->classLevels5e.Empty()) {
		for (const auto& taken : caster->classLevels5e.Taken()) {
			const ClassRules* other = GetClass(taken.first);
			if (!other || !other->castingStat) continue;
			if (!castingStat || caster->GetStat(other->castingStat) > caster->GetStat(castingStat)) {
				castingStat = other->castingStat;
			}
		}
	}
	if (castingStat) {
		return 8 + ProficiencyBonus(int(caster->GetHighestLevel())) + AbilityModifier(int(caster->GetStat(castingStat)));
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
