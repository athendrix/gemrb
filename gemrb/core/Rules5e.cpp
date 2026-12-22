// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Rules5e.h"

#include "globals.h"
#include "ie_stats.h"

#include "Effect.h"
#include "GameData.h"
#include "Interface.h"
#include "Map.h"
#include "SymbolMgr.h"
#include "TableMgr.h"

#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Strings/String.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <limits>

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

// ADV_SAVE_SPELL, ... : the engine save type (0 spell ... 4 polymorph) of a per-type row; -1 for other rows
static int SaveTypeRow(const std::string& name, const std::string& prefix)
{
	static const std::array<std::string, 5> types = { "SPELL", "BREATH", "DEATH", "WANDS", "POLY" };
	if (name.compare(0, prefix.size(), prefix) != 0) return -1;
	const std::string type = name.substr(prefix.size());
	for (size_t i = 0; i < types.size(); ++i) {
		if (type == types[i]) return int(i);
	}
	return -1;
}

// 5ekit.2da: kits' own slot and known spell tables, Pact Magic, unarmoured defence, a spell on kills; rows are
// kitlist.2da ROWNAMEs (kits added by mods get their row numbers at install time)
static void LoadKitRules(FifthEditionRules& rules)
{
	AutoTable table = gamedata->LoadTable("5ekit", true);
	AutoTable kitlist = table ? gamedata->LoadTable("kitlist", true) : nullptr;
	if (!table || !kitlist) return;
	const auto rowNameColumn = kitlist->GetColumnIndex("ROWNAME");
	if (rowNameColumn == TableMgr::npos) return;
	auto column = [&table](const char* name) { return table->GetColumnIndex(TableMgr::key_t(name)); };
	const auto slotColumn = column("MAGESPELL");
	const auto knownColumn = column("KNOWN");
	const auto casterColumn = column("CASTER");
	const auto unarmoredColumn = column("UNARMORED");
	const auto killColumn = column("ONKILL");
	const auto unarmoredLevelColumn = column("UNARMOREDLV");
	auto field = [&table](TableMgr::index_t row, TableMgr::index_t col) -> std::string {
		if (col == TableMgr::npos) return "";
		std::string value = table->QueryField(row, col);
		std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return char(toupper(c)); });
		return value == "*" ? "" : value;
	};
	for (TableMgr::index_t kit = 0; kit < kitlist->GetRowCount(); ++kit) {
		std::string name = kitlist->QueryField(kit, rowNameColumn);
		std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(toupper(c)); });
		const TableMgr::index_t row = table->GetRowIndex(name);
		if (row == TableMgr::npos) continue;
		FifthEditionRules::KitRules& rulesOfKit = rules.kits[ieDword(kit)];
		rulesOfKit.rowName = name;
		rulesOfKit.slotTable = field(row, slotColumn);
		rulesOfKit.knownTable = field(row, knownColumn);
		rulesOfKit.pact = field(row, casterColumn) == "PACT";
		rulesOfKit.unarmoredStat = AbilityStat(field(row, unarmoredColumn));
		const std::string kill = field(row, killColumn);
		if (!kill.empty() && kill.size() <= 8) rulesOfKit.onKill = ResRef(kill);
		const std::string unarmoredLevel = field(row, unarmoredLevelColumn);
		if (IsNumber(unarmoredLevel)) rulesOfKit.unarmoredLevel = Clamp(atoi(unarmoredLevel.c_str()), 1, 40);
	}
}

// 5epools.2da: class resource pools (Focus, Sorcery Points); rows are pool names
static void LoadPoolRules(FifthEditionRules& rules)
{
	AutoTable table = gamedata->LoadTable("5epools", true);
	if (!table) return;
	int classSymbols = core->LoadSymbol("class");
	auto classIDs = classSymbols >= 0 ? core->GetSymbol(classSymbols) : nullptr;
	auto column = [&table](const char* name) { return table->GetColumnIndex(TableMgr::key_t(name)); };
	const auto classColumn = column("CLASS");
	const auto kitColumn = column("KIT");
	const auto fromColumn = column("FROM");
	const auto maxColumn = column("MAX");
	const auto restColumn = column("REST");
	const auto needsColumn = column("NEEDS");
	auto field = [&table](TableMgr::index_t row, TableMgr::index_t col) -> std::string {
		if (col == TableMgr::npos) return "*";
		std::string value = table->QueryField(row, col);
		std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return char(toupper(c)); });
		return value;
	};
	for (TableMgr::index_t row = 0; row < table->GetRowCount(); ++row) {
		const std::string& name = table->GetRowName(row);
		const std::string className = field(row, classColumn);
		const int classID = IsNumber(className) ? atoi(className.c_str()) : (classIDs ? classIDs->GetValue(className) : -1);
		if (name.empty() || name.size() > 8 || classID <= 0) {
			Log(WARNING, "Rules5e", "Bad pool '{}' (class '{}') in 5epools.2da", name, className);
			continue;
		}
		FifthEditionRules::PoolRules pool;
		pool.name = ResRef(name);
		pool.classID = ieDword(classID);
		const std::string kit = field(row, kitColumn);
		pool.kit = kit == "*" || kit == "0" ? "" : kit; // "*" can read as the default value
		const std::string from = field(row, fromColumn);
		pool.fromLevel = IsNumber(from) ? std::max(1, atoi(from.c_str())) : 1;
		const std::string max = field(row, maxColumn);
		pool.perLevel = max == "LEVEL" || max.compare(0, 6, "LEVEL*") == 0;
		if (max.compare(0, 6, "LEVEL*") == 0 && IsNumber(max.substr(6))) pool.perLevelTimes = Clamp(atoi(max.substr(6).c_str()), 1, 20);
		pool.fixed = IsNumber(max) ? std::max(0, atoi(max.c_str())) : 0;
		pool.abilityStat = max.size() == 3 ? AbilityStat(max) : 0;
		if (max.find(',') != std::string::npos) {
			for (const std::string& count : Explode<std::string, std::string>(max, ',')) {
				pool.byLevel.push_back(IsNumber(count) ? Clamp(atoi(count.c_str()), 0, 255) : 0);
			}
		}
		const std::string rest = field(row, restColumn);
		pool.shortRest = rest == "SHORT" || rest.compare(0, 6, "SHORT:") == 0;
		if (rest.compare(0, 6, "SHORT:") == 0 && IsNumber(rest.substr(6))) pool.shortFrom = Clamp(atoi(rest.substr(6).c_str()), 0, 40);
		pool.shortOne = rest == "ONE";
		const std::string needs = field(row, needsColumn);
		if (needs != "*" && !needs.empty() && needs.size() <= 8) pool.needs = ResRef(needs);
		const std::string recover = field(row, column("RECOVER"));
		if (recover == "WIZARD") pool.recoverBook = 1;
		if (recover == "PRIEST") pool.recoverBook = 0;
		rules.pools.push_back(pool);
	}
}

// 5egrant.2da: class features given at a class level (rows: the spells; CLASS, KIT, LEVEL, NEEDS)
static void LoadGrantRules(FifthEditionRules& rules)
{
	AutoTable table = gamedata->LoadTable("5egrant", true);
	if (!table) return;
	int classSymbols = core->LoadSymbol("class");
	auto classIDs = classSymbols >= 0 ? core->GetSymbol(classSymbols) : nullptr;
	auto field = [&table](TableMgr::index_t row, const char* name) -> std::string {
		const auto col = table->GetColumnIndex(TableMgr::key_t(name));
		if (col == TableMgr::npos) return "*";
		std::string value = table->QueryField(row, col);
		std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return char(toupper(c)); });
		return value;
	};
	for (TableMgr::index_t row = 0; row < table->GetRowCount(); ++row) {
		const std::string& name = table->GetRowName(row);
		const std::string className = field(row, "CLASS");
		const int classID = IsNumber(className) ? atoi(className.c_str()) : (classIDs ? classIDs->GetValue(className) : -1);
		if (name.empty() || name.size() > 8 || classID <= 0) {
			Log(WARNING, "Rules5e", "Bad grant '{}' (class '{}') in 5egrant.2da", name, className);
			continue;
		}
		FifthEditionRules::Grant grant;
		grant.spell = ResRef(name);
		grant.classID = ieDword(classID);
		const std::string kit = field(row, "KIT");
		grant.kit = kit == "*" || kit == "0" ? "" : kit;
		const std::string level = field(row, "LEVEL");
		grant.level = IsNumber(level) ? Clamp(atoi(level.c_str()), 1, 100) : 1;
		const std::string needs = field(row, "NEEDS");
		if (needs != "*" && !needs.empty() && needs.size() <= 8) grant.needs = ResRef(needs);
		rules.grants.push_back(grant);
	}
}

// 5ecomp.2da (rows: companions' script names; OPTION): the choices companions make by themselves
static void LoadCompanionRules(FifthEditionRules& rules)
{
	AutoTable table = gamedata->LoadTable("5ecomp", true);
	if (!table) return;
	const auto col = table->GetColumnIndex("OPTION");
	if (col == TableMgr::npos) return;
	for (TableMgr::index_t row = 0; row < table->GetRowCount(); ++row) {
		const std::string& name = table->GetRowName(row);
		const std::string option = table->QueryField(row, col);
		if (name.empty() || name.size() >= sizeof(ieVariable) || option.empty() || option.size() > 8 || option == "*") continue;
		rules.companionOptions.emplace_back(ieVariable(name), ResRef(option));
	}
}

// 5epicks.2da (rows: choice groups; CLASS, KIT, then the count at each class level) and 5echoice.2da (rows: the
// options; GROUP, HOW, LEVEL, ONKILL): class features chosen on the level-up screen
static void LoadChoiceRules(FifthEditionRules& rules)
{
	AutoTable picks = gamedata->LoadTable("5epicks", true);
	AutoTable choices = gamedata->LoadTable("5echoice", true);
	if (!picks || !choices) return;
	int classSymbols = core->LoadSymbol("class");
	auto classIDs = classSymbols >= 0 ? core->GetSymbol(classSymbols) : nullptr;
	auto upper = [](std::string value) {
		std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return char(toupper(c)); });
		return value;
	};
	const auto classColumn = picks->GetColumnIndex("CLASS");
	const auto kitColumn = picks->GetColumnIndex("KIT");
	const auto familyColumn = picks->GetColumnIndex("FAMILY");
	const auto raceColumn = picks->GetColumnIndex("RACE");
	const auto needsColumn = picks->GetColumnIndex("NEEDS");
	int raceSymbols = core->LoadSymbol("race");
	auto raceIDs = raceSymbols >= 0 ? core->GetSymbol(raceSymbols) : nullptr;
	for (TableMgr::index_t row = 0; row < picks->GetRowCount(); ++row) {
		const std::string name = upper(picks->GetRowName(row));
		const std::string className = classColumn == TableMgr::npos ? "" : upper(picks->QueryField(row, classColumn));
		const int classID = IsNumber(className) ? atoi(className.c_str()) : (classIDs ? classIDs->GetValue(className) : -1);
		const std::string raceName = raceColumn == TableMgr::npos ? "*" : upper(picks->QueryField(row, raceColumn));
		const int raceID = raceName == "*" ? 0 : IsNumber(raceName) ? atoi(raceName.c_str()) :
									      (raceIDs ? raceIDs->GetValue(raceName) : -1);
		if (name.empty() || (classID <= 0 && raceID <= 0) || raceID < 0 || rules.GetChoiceGroup(name)) {
			Log(WARNING, "Rules5e", "Bad choice group '{}' (class '{}') in 5epicks.2da", name, className);
			continue;
		}
		FifthEditionRules::ChoiceGroup group;
		group.name = name;
		group.classID = ieDword(std::max(0, classID));
		group.raceID = ieDword(raceID);
		const std::string kit = kitColumn == TableMgr::npos ? "*" : upper(picks->QueryField(row, kitColumn));
		group.kit = kit == "*" || kit == "0" ? "" : kit;
		const std::string family = familyColumn == TableMgr::npos ? "*" : upper(picks->QueryField(row, familyColumn));
		group.family = family == "*" || family == "0" || family.empty() ? name : family;
		const std::string needs = needsColumn == TableMgr::npos ? "*" : upper(picks->QueryField(row, needsColumn));
		if (needs != "*" && needs != "0" && !needs.empty() && needs.size() <= 8) group.needs = ResRef(needs);
		for (int level = 1; level <= 100; ++level) {
			const auto column = picks->GetColumnIndex(fmt::format("{}", level));
			if (column == TableMgr::npos) break;
			const std::string count = picks->QueryField(row, column);
			group.picks.push_back(IsNumber(count) ? Clamp(atoi(count.c_str()), 0, 100) : 0);
		}
		rules.choiceGroups.push_back(group);
	}
	const auto groupColumn = choices->GetColumnIndex("GROUP");
	const auto howColumn = choices->GetColumnIndex("HOW");
	const auto levelColumn = choices->GetColumnIndex("LEVEL");
	const auto killColumn = choices->GetColumnIndex("ONKILL");
	auto field = [&choices, &upper](TableMgr::index_t row, TableMgr::index_t col) -> std::string {
		return col == TableMgr::npos ? "*" : upper(choices->QueryField(row, col));
	};
	for (TableMgr::index_t row = 0; row < choices->GetRowCount(); ++row) {
		const std::string& name = choices->GetRowName(row);
		const std::string group = field(row, groupColumn);
		const bool family = std::any_of(rules.choiceGroups.begin(), rules.choiceGroups.end(), [&group](const FifthEditionRules::ChoiceGroup& g) { return g.Family() == group; });
		if (name.empty() || name.size() > 8 || !family || rules.GetChoice(ResRef(name))) {
			Log(WARNING, "Rules5e", "Bad option '{}' (group '{}') in 5echoice.2da", name, group);
			continue;
		}
		FifthEditionRules::ChoiceOption option;
		option.option = ResRef(name);
		option.group = group;
		option.innate = field(row, howColumn) == "INNATE";
		const std::string level = field(row, levelColumn);
		option.level = IsNumber(level) ? Clamp(atoi(level.c_str()), 1, 100) : 1;
		const std::string kill = field(row, killColumn);
		if (kill != "*" && !kill.empty() && kill.size() <= 8) option.onKill = ResRef(kill);
		rules.choiceOptions.push_back(option);
	}
}

// 5estone.2da (rows: item resrefs; FORM, BENEFIT: 5echoice.2da options): the Transmuter's Stones
static void LoadStoneRules(FifthEditionRules& rules)
{
	AutoTable table = gamedata->LoadTable("5estone", true);
	if (!table) return;
	const auto formColumn = table->GetColumnIndex("FORM");
	const auto benefitColumn = table->GetColumnIndex("BENEFIT");
	if (formColumn == TableMgr::npos || benefitColumn == TableMgr::npos) return;
	for (TableMgr::index_t row = 0; row < table->GetRowCount(); ++row) {
		const std::string& item = table->GetRowName(row);
		const std::string form = table->QueryField(row, formColumn);
		const std::string benefit = table->QueryField(row, benefitColumn);
		FifthEditionRules::Stone stone;
		if (item.empty() || item.size() > 8 || form.size() > 8 || benefit.size() > 8) {
			Log(WARNING, "Rules5e", "Bad stone '{}' in 5estone.2da", item);
			continue;
		}
		stone.item = ResRef(item);
		stone.form = ResRef(form);
		stone.benefit = ResRef(benefit);
		const auto* formChoice = rules.GetChoice(stone.form);
		const auto* benefitChoice = rules.GetChoice(stone.benefit);
		// two different options of two different groups, and no stone twice
		const bool known = std::any_of(rules.stones.begin(), rules.stones.end(), [&stone](const FifthEditionRules::Stone& other) {
			return other.item == stone.item || (other.form == stone.form && other.benefit == stone.benefit);
		});
		if (!formChoice || !benefitChoice || formChoice->group == benefitChoice->group || known) {
			Log(WARNING, "Rules5e", "Bad stone '{}' (form '{}', benefit '{}') in 5estone.2da", item, form, benefit);
			continue;
		}
		rules.stones.push_back(stone);
	}
}

// 5eunique.2da (rows: item resrefs; ALIASES, NAMES, SCRIPTS, TIERS, RUNES, PROFICIENT, START): items of which only
// one exists (core/Unique5e.h). Bad cells leave the row out (or the cell empty) with a warning.
static void LoadUniqueRules(FifthEditionRules& rules)
{
	AutoTable table = gamedata->LoadTable("5eunique", true);
	if (table) rules.ReadUniques(*table);
}

void FifthEditionRules::ReadUniques(const TableMgr& source)
{
	FifthEditionRules& rules = *this;
	const TableMgr* table = &source;
	auto upper = [](std::string text) {
		std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(toupper(c)); });
		return text;
	};
	auto column = [&table, &upper](TableMgr::index_t row, const char* name) -> std::string {
		const auto col = table->GetColumnIndex(TableMgr::key_t(name));
		if (col == TableMgr::npos) return "";
		std::string cell = upper(table->QueryField(row, col));
		return cell == "*" ? "" : cell;
	};
	auto split = [](const std::string& text, char by) {
		std::vector<std::string> parts;
		size_t from = 0;
		while (from <= text.size() && !text.empty()) {
			const size_t to = text.find(by, from);
			parts.push_back(text.substr(from, to == std::string::npos ? std::string::npos : to - from));
			if (to == std::string::npos) break;
			from = to + 1;
		}
		return parts;
	};
	auto resref = [](const std::string& name) { return !name.empty() && name.size() <= 8; };
	for (TableMgr::index_t row = 0; row < table->GetRowCount() && rules.uniques.size() < 16; ++row) {
		const std::string item = upper(table->GetRowName(row));
		if (!resref(item) || rules.GetUnique(ResRef(item))) {
			Log(WARNING, "Rules5e", "Bad item '{}' in 5eunique.2da", item);
			continue;
		}
		FifthEditionRules::Unique unique;
		unique.item = ResRef(item);
		bool bad = false;
		for (const auto& alias : split(column(row, "ALIASES"), '|')) {
			if (!resref(alias) || rules.GetUnique(ResRef(alias)) || unique.Matches(ResRef(alias)) || unique.aliases.size() >= 16) {
				bad = true;
				continue;
			}
			unique.aliases.emplace_back(alias);
		}
		for (const auto& name : split(column(row, "NAMES"), '|')) {
			if (name.empty() || name.size() > 32 || unique.names.size() >= 8) {
				bad = true;
				continue;
			}
			unique.names.push_back(name);
		}
		for (const auto& name : split(column(row, "SCRIPTS"), '|')) {
			if (name.empty() || name.size() > 32 || unique.scripts.size() >= 8) {
				bad = true;
				continue;
			}
			unique.scripts.push_back(name);
		}
		int last = 0;
		for (const auto& level : split(column(row, "TIERS"), ',')) {
			const int value = IsNumber(level) ? atoi(level.c_str()) : 0;
			if (value <= last || value > 100 || unique.tiers.size() >= 10) {
				bad = true;
				break;
			}
			unique.tiers.push_back(value);
			last = value;
		}
		for (const auto& entry : split(column(row, "RUNES"), '|')) {
			const auto parts = split(entry, ':');
			FifthEditionRules::Unique::Rune rune;
			const bool good = (parts.size() == 2 || parts.size() == 3) && resref(parts[0]) && IsNumber(parts[1]) &&
				(parts.size() == 2 || IsNumber(parts[2]));
			if (!good || unique.runes.size() >= 8) {
				bad = true;
				continue;
			}
			rune.spell = ResRef(parts[0]);
			rune.level = Clamp(atoi(parts[1].c_str()), 1, 100);
			rune.uses = parts.size() == 3 ? Clamp(atoi(parts[2].c_str()), 1, 9) : 1;
			unique.runes.push_back(rune);
		}
		unique.proficient = column(row, "PROFICIENT") == "1";
		unique.start = column(row, "START") == "1";
		if (bad) Log(WARNING, "Rules5e", "Bad cells of '{}' in 5eunique.2da were left out", item);
		rules.uniques.push_back(unique);
	}
}

bool FifthEditionRules::Unique::Matches(const ResRef& resref) const
{
	return resref == item || std::find(aliases.begin(), aliases.end(), resref) != aliases.end();
}

int FifthEditionRules::Unique::TierAt(int level) const
{
	return int(std::count_if(tiers.begin(), tiers.end(), [level](int from) { return level >= from; }));
}

const FifthEditionRules::Unique* FifthEditionRules::GetUnique(const ResRef& item) const
{
	if (item.IsEmpty()) return nullptr;
	for (const auto& unique : uniques) {
		if (unique.Matches(item)) return &unique;
	}
	return nullptr;
}

// ABILITIES of 5eback.2da (STR+DEX+CON) and ABILITY of 5efeats.2da (STR2, STR1+DEX1): ability indices 0 (STR) .. 5 (CHA)
static int AbilityIndex(const std::string& name)
{
	static const std::array<const char*, 6> names = { "STR", "DEX", "CON", "INT", "WIS", "CHA" };
	for (size_t i = 0; i < names.size(); ++i) {
		if (name == names[i]) return int(i);
	}
	return -1;
}

static std::vector<std::string> SplitOn(const std::string& text, char by)
{
	std::vector<std::string> parts;
	size_t at = 0;
	while (at <= text.size()) {
		size_t next = text.find(by, at);
		if (next == std::string::npos) next = text.size();
		parts.push_back(text.substr(at, next - at));
		at = next + 1;
	}
	return parts;
}

static std::string Upper(std::string value)
{
	std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return char(toupper(c)); });
	return value;
}

static ieStrRef StrRefField(const std::string& value)
{
	if (!IsNumber(value)) return ieStrRef(-1);
	return ieStrRef(atoi(value.c_str()));
}

// 5eback.2da (rows: backgrounds; ABILITIES, FEAT, SPELL, SKILLS, NAME, DESC), 5efeats.2da (rows: feat spells; TYPE,
// ABILITY, REPEAT, LEVEL, PREREQ, SAVES), 5emastry.2da (rows: mastery options; PROF, PROPERTY), 5emprops.2da (rows:
// properties; SPELL, TARGET, SAVE) and 5erace.2da (rows: races; SCALE, CARRY): character creation and its choices
static void LoadCharacterRules(FifthEditionRules& rules)
{
	if (AutoTable table = gamedata->LoadTable("5efeats", true)) {
		const auto type = table->GetColumnIndex("TYPE");
		const auto ability = table->GetColumnIndex("ABILITY");
		const auto repeat = table->GetColumnIndex("REPEAT");
		const auto level = table->GetColumnIndex("LEVEL");
		const auto prereq = table->GetColumnIndex("PREREQ");
		const auto saves = table->GetColumnIndex("SAVES");
		auto field = [&table](TableMgr::index_t row, TableMgr::index_t col) -> std::string {
			return col == TableMgr::npos ? "*" : Upper(table->QueryField(row, col));
		};
		for (TableMgr::index_t row = 0; row < table->GetRowCount(); ++row) {
			const std::string name = Upper(table->GetRowName(row));
			if (name.empty() || name.size() > 8 || rules.GetFeat(ResRef(name))) {
				Log(WARNING, "Rules5e", "Bad feat '{}' in 5efeats.2da", name);
				continue;
			}
			FifthEditionRules::Feat feat;
			feat.spell = ResRef(name);
			const std::string kind = field(row, type);
			feat.type = kind == "ORIGIN" ? FifthEditionRules::Feat::Type::Origin : kind == "ASI" ? FifthEditionRules::Feat::Type::Increase :
													       FifthEditionRules::Feat::Type::General;
			const std::string increases = field(row, ability);
			bool bad = false;
			if (increases != "*" && !increases.empty()) {
				for (const std::string& term : SplitOn(increases, '+')) {
					const int index = term.size() == 4 ? AbilityIndex(term.substr(0, 3)) : -1;
					const int amount = term.size() == 4 ? term[3] - '0' : 0;
					if (index < 0 || amount < 1 || amount > 2) {
						bad = true;
						break;
					}
					feat.increases.emplace_back(index, amount);
				}
			}
			if (bad) {
				Log(WARNING, "Rules5e", "Bad ABILITY '{}' of feat '{}' in 5efeats.2da", increases, name);
				continue;
			}
			feat.repeatable = field(row, repeat) == "1";
			const std::string minLevel = field(row, level);
			feat.level = IsNumber(minLevel) ? Clamp(atoi(minLevel.c_str()), 1, 100) : 1;
			const std::string prerequisites = field(row, prereq);
			if (prerequisites != "*") feat.prerequisites = Prerequisites(prerequisites);
			const std::string saveList = field(row, saves);
			if (saveList != "*") feat.saves = SaveBits(saveList);
			rules.feats.push_back(feat);
		}
	}

	if (AutoTable table = gamedata->LoadTable("5eback", true)) {
		const auto abilities = table->GetColumnIndex("ABILITIES");
		const auto feat = table->GetColumnIndex("FEAT");
		const auto spell = table->GetColumnIndex("SPELL");
		const auto skills = table->GetColumnIndex("SKILLS");
		const auto nameColumn = table->GetColumnIndex("NAME");
		const auto descColumn = table->GetColumnIndex("DESC");
		auto field = [&table](TableMgr::index_t row, TableMgr::index_t col) -> std::string {
			return col == TableMgr::npos ? "*" : Upper(table->QueryField(row, col));
		};
		for (TableMgr::index_t row = 0; row < table->GetRowCount(); ++row) {
			FifthEditionRules::Background background;
			background.name = Upper(table->GetRowName(row));
			const std::vector<std::string> three = SplitOn(field(row, abilities), '+');
			bool bad = background.name.empty() || background.name.size() > 32 || three.size() != 3 || rules.GetBackground(background.name);
			for (size_t i = 0; !bad && i < 3; ++i) {
				background.abilities[i] = AbilityIndex(three[i]);
				bad = background.abilities[i] < 0 || std::count(background.abilities.begin(), background.abilities.begin() + long(i), background.abilities[i]) > 0;
			}
			const std::string featName = field(row, feat);
			const std::string marker = field(row, spell);
			if (!bad && featName != "*") {
				bad = featName.size() > 8 || !rules.GetFeat(ResRef(featName));
				if (!bad) background.feat = ResRef(featName);
			}
			if (!bad && marker != "*") {
				bad = marker.size() > 8;
				if (!bad) background.marker = ResRef(marker);
			}
			if (bad) {
				Log(WARNING, "Rules5e", "Bad background '{}' in 5eback.2da", background.name);
				continue;
			}
			const std::string skillList = field(row, skills);
			if (skillList != "*") background.skills = SplitOn(skillList, '+');
			background.nameRef = StrRefField(field(row, nameColumn));
			background.descRef = StrRefField(field(row, descColumn));
			rules.backgrounds.push_back(background);
		}
	}

	if (AutoTable table = gamedata->LoadTable("5emastry", true)) {
		const auto prof = table->GetColumnIndex("PROF");
		const auto property = table->GetColumnIndex("PROPERTY");
		for (TableMgr::index_t row = 0; row < table->GetRowCount(); ++row) {
			const std::string name = Upper(table->GetRowName(row));
			const std::string profValue = prof == TableMgr::npos ? "" : table->QueryField(row, prof);
			FifthEditionRules::Mastery mastery;
			mastery.property = property == TableMgr::npos ? "" : Upper(table->QueryField(row, property));
			if (name.empty() || name.size() > 8 || !IsNumber(profValue) || mastery.property.empty() || mastery.property == "*") {
				Log(WARNING, "Rules5e", "Bad mastery '{}' in 5emastry.2da", name);
				continue;
			}
			mastery.option = ResRef(name);
			mastery.proficiency = atoi(profValue.c_str());
			rules.masteries.push_back(mastery);
		}
	}
	if (AutoTable table = gamedata->LoadTable("5emprops", true)) {
		const auto spell = table->GetColumnIndex("SPELL");
		const auto target = table->GetColumnIndex("TARGET");
		const auto save = table->GetColumnIndex("SAVE");
		for (TableMgr::index_t row = 0; row < table->GetRowCount(); ++row) {
			const std::string name = Upper(table->GetRowName(row));
			FifthEditionRules::MasteryProperty prop;
			const std::string ref = spell == TableMgr::npos ? "*" : Upper(table->QueryField(row, spell));
			if (ref != "*" && ref.size() <= 8) prop.spell = ResRef(ref);
			prop.self = target != TableMgr::npos && Upper(table->QueryField(row, target)) == "SELF";
			prop.save = save != TableMgr::npos && Upper(table->QueryField(row, save)) == "CON";
			rules.masteryProperties[name] = prop;
		}
	}

	if (AutoTable table = gamedata->LoadTable("5erace", true)) {
		int raceSymbols = core->LoadSymbol("race");
		auto raceIDs = raceSymbols >= 0 ? core->GetSymbol(raceSymbols) : nullptr;
		const auto scale = table->GetColumnIndex("SCALE");
		const auto carry = table->GetColumnIndex("CARRY");
		for (TableMgr::index_t row = 0; row < table->GetRowCount(); ++row) {
			const std::string name = Upper(table->GetRowName(row));
			const int raceID = IsNumber(name) ? atoi(name.c_str()) : (raceIDs ? raceIDs->GetValue(name) : -1);
			if (raceID <= 0) {
				Log(WARNING, "Rules5e", "Unknown race '{}' in 5erace.2da", name);
				continue;
			}
			FifthEditionRules::Species& entry = rules.species[ieDword(raceID)];
			const std::string value = scale == TableMgr::npos ? "" : table->QueryField(row, scale);
			if (IsNumber(value)) entry.scale = Clamp(atoi(value.c_str()), 50, 200);
			const std::string load = carry == TableMgr::npos ? "" : table->QueryField(row, carry);
			if (IsNumber(load)) entry.carry = Clamp(atoi(load.c_str()), 50, 400);
		}
	}
}

const FifthEditionRules::Background* FifthEditionRules::GetBackground(const std::string& name) const
{
	const std::string upper = Upper(name);
	for (const auto& background : backgrounds) {
		if (background.name == upper) return &background;
	}
	return nullptr;
}

const FifthEditionRules::Background* FifthEditionRules::BackgroundOf(const Actor& actor) const
{
	for (const auto& background : backgrounds) {
		if (!background.marker.IsEmpty() && actor.fxqueue.HasSource(background.marker)) return &background;
	}
	return nullptr;
}

const FifthEditionRules::Feat* FifthEditionRules::GetFeat(const ResRef& spell) const
{
	for (const auto& feat : feats) {
		if (feat.spell == spell) return &feat;
	}
	return nullptr;
}

int FifthEditionRules::RaceScale(ieDword race) const
{
	const auto it = species.find(race);
	return it == species.end() ? 100 : it->second.scale;
}

int FifthEditionRules::RaceCarry(ieDword race) const
{
	const auto it = species.find(race);
	return it == species.end() ? 100 : it->second.carry;
}

const FifthEditionRules::ChoiceOption* FifthEditionRules::GetChoice(const ResRef& option) const
{
	for (const auto& choice : choiceOptions) {
		if (choice.option == option) return &choice;
	}
	return nullptr;
}

const FifthEditionRules::ChoiceGroup* FifthEditionRules::GetChoiceGroup(const std::string& group) const
{
	for (const auto& entry : choiceGroups) {
		if (entry.name == group) return &entry;
	}
	return nullptr;
}

const FifthEditionRules::KitRules* FifthEditionRules::GetKit(ieDword kitIndex) const
{
	const auto it = kits.find(kitIndex);
	return it == kits.end() ? nullptr : &it->second;
}

std::string FifthEditionRules::KitSlotTable(ieDword kitIndex) const
{
	const KitRules* kit = GetKit(kitIndex);
	return kit ? kit->slotTable : "";
}

std::string FifthEditionRules::KitKnownTable(const std::string& slotTable) const
{
	if (slotTable.empty()) return "";
	std::string upper = slotTable;
	std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return char(toupper(c)); });
	for (const auto& kit : kits) {
		if (kit.second.slotTable == upper) return kit.second.knownTable;
	}
	return "";
}

// 5espells.2da: the 5e rules of the spells (rules-spec 7a, 6): rows are SPL resrefs
static void LoadSpellRules(FifthEditionRules& rules)
{
	AutoTable table = gamedata->LoadTable("5espells", true);
	if (!table) return;
	using SpellRules = FifthEditionRules::SpellRules;
	auto column = [&table](const char* name) { return table->GetColumnIndex(TableMgr::key_t(name)); };
	const auto actionColumn = column("ACTION");
	const auto triggerColumn = column("TRIGGER");
	const auto hitACColumn = column("HITAC");
	const auto concColumn = column("CONC");
	const auto attackColumn = column("ATTACK");
	const auto diceColumn = column("UPDICE");
	const auto repeatColumn = column("UPREPEAT");
	const auto beamsColumn = column("BEAMS");
	const auto addModColumn = column("ADDMOD");
	const auto pushColumn = column("PUSH");
	const auto markColumn = column("MARK");
	const auto disengageColumn = column("DISENGAGE");
	const auto costColumn = column("COST");
	const auto gainColumn = column("GAIN");
	const auto metamagicColumn = column("METAMAGIC");
	const auto restColumn = column("REST");
	const auto nextHitColumn = column("NEXTHIT");
	const auto healColumn = column("HEAL");
	const auto stoneColumn = column("STONE");
	const auto levelColumn = column("LEVEL");
	const auto removedColumn = column("REMOVED");
	const auto dispelColumn = column("DISPEL");
	const auto upcastColumn = column("UPCAST");
	// a STATE_ row of 5erules.2da by name
	auto namedState = [&rules](const std::string& value, const std::string& spell) {
		if (value == "*" || value.empty()) return -1;
		const auto it = rules.namedStates.find(value);
		if (it != rules.namedStates.end()) return it->second;
		Log(WARNING, "Rules5e", "Unknown state '{}' of '{}' in 5espells.2da (5erules.2da has no STATE_{})", value, spell, value);
		return -1;
	};
	// XdY
	auto parseDice = [](const std::string& value, int& count, int& sides) {
		const size_t d = value.find('D');
		if (d == std::string::npos || !IsNumber(value.substr(0, d)) || !IsNumber(value.substr(d + 1))) return false;
		count = Clamp(atoi(value.substr(0, d).c_str()), 0, 20);
		sides = Clamp(atoi(value.substr(d + 1).c_str()), 0, 100);
		return true;
	};
	// POOL:N, SLOT:N or PSLOT:N (a priest slot; priest is set for it)
	auto price = [](const std::string& value, ResRef& pool, int& amount, int& slot, bool* priest = nullptr) {
		const size_t colon = value.find(':');
		if (colon == std::string::npos || colon == 0 || colon > 8 || !IsNumber(value.substr(colon + 1))) return false;
		const int n = Clamp(atoi(value.substr(colon + 1).c_str()), 0, 99);
		if (value.substr(0, colon) == "SLOT" || (priest && value.substr(0, colon) == "PSLOT")) {
			slot = Clamp(n, 1, 9);
			if (priest) *priest = value.substr(0, colon) == "PSLOT";
		} else {
			pool = ResRef(value.substr(0, colon));
			amount = n;
		}
		return true;
	};
	auto field = [&table](TableMgr::index_t row, TableMgr::index_t col) -> std::string {
		if (col == TableMgr::npos) return "*";
		std::string value = table->QueryField(row, col);
		std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return char(toupper(c)); });
		return value;
	};
	auto number = [&field](TableMgr::index_t row, TableMgr::index_t col) {
		const std::string value = field(row, col);
		return IsNumber(value) ? atoi(value.c_str()) : 0;
	};
	for (TableMgr::index_t row = 0; row < table->GetRowCount(); ++row) {
		const std::string& name = table->GetRowName(row);
		if (name.empty() || name.size() > 8) {
			Log(WARNING, "Rules5e", "Bad spell '{}' in 5espells.2da", name);
			continue;
		}
		SpellRules spell;
		const std::string action = field(row, actionColumn);
		if (action == "B") {
			spell.action = SpellRules::Action::Bonus;
		} else if (action == "R") {
			spell.action = SpellRules::Action::Reaction;
		}
		const std::string trigger = field(row, triggerColumn);
		if (trigger == "HIT") {
			spell.trigger = SpellRules::Trigger::Hit;
		} else if (trigger == "DAMAGED") {
			spell.trigger = SpellRules::Trigger::Damaged;
		} else if (trigger == "SPELL") {
			spell.trigger = SpellRules::Trigger::EnemySpell;
		}
		if (spell.action == SpellRules::Action::Reaction && spell.trigger == SpellRules::Trigger::None) {
			Log(WARNING, "Rules5e", "Reaction spell '{}' in 5espells.2da has no TRIGGER", name);
		}
		spell.reactionAC = std::max(0, number(row, hitACColumn));
		spell.concentration = number(row, concColumn) != 0;
		const std::string attack = field(row, attackColumn);
		if (attack == "MELEE") {
			spell.attack = SpellRules::Attack::Melee;
		} else if (attack == "RANGED") {
			spell.attack = SpellRules::Attack::Ranged;
		}
		const std::string dice = field(row, diceColumn);
		if (dice != "*" && !dice.empty() && !parseDice(dice, spell.upcastDice, spell.upcastSides)) {
			Log(WARNING, "Rules5e", "Bad UPDICE '{}' of '{}' in 5espells.2da", dice, name);
		}
		spell.upcastRepeat = Clamp(number(row, repeatColumn), 0, 10);
		const std::string beams = field(row, beamsColumn);
		if (beams != "*" && !beams.empty()) {
			for (const std::string& level : Explode<std::string, std::string>(beams, ',')) {
				if (IsNumber(level)) spell.beamLevels.push_back(Clamp(atoi(level.c_str()), 1, 40));
			}
		}
		spell.addModState = namedState(field(row, addModColumn), name);
		spell.pushState = namedState(field(row, pushColumn), name);
		const std::string mark = field(row, markColumn);
		if (mark != "*" && !mark.empty() && !parseDice(mark, spell.markDice, spell.markSides)) {
			Log(WARNING, "Rules5e", "Bad MARK '{}' of '{}' in 5espells.2da", mark, name);
		}
		spell.disengage = number(row, disengageColumn) != 0;
		const std::string cost = field(row, costColumn);
		if (cost != "*" && !cost.empty() && !price(cost, spell.costPool, spell.cost, spell.costSlot, &spell.costPriestSlot)) {
			Log(WARNING, "Rules5e", "Bad COST '{}' of '{}' in 5espells.2da", cost, name);
		}
		const std::string gain = field(row, gainColumn);
		if (gain != "*" && !gain.empty() && !price(gain, spell.gainPool, spell.gain, spell.gainSlot)) {
			Log(WARNING, "Rules5e", "Bad GAIN '{}' of '{}' in 5espells.2da", gain, name);
		}
		const std::string metamagic = field(row, metamagicColumn);
		if (metamagic == "Q") {
			spell.metamagic = FifthEditionRules::Quickened;
		} else if (metamagic == "T") {
			spell.metamagic = FifthEditionRules::Twinned;
		} else if (metamagic == "E") {
			spell.metamagic = FifthEditionRules::Empowered;
		} else if (metamagic == "C") {
			spell.metamagic = FifthEditionRules::Careful;
		}
		spell.shortRest = field(row, restColumn) == "SHORT";
		spell.atWill = field(row, restColumn) == "WILL";
		const std::string nextHit = field(row, nextHitColumn);
		if (nextHit != "*" && !nextHit.empty() && !parseDice(nextHit, spell.nextHitDice, spell.nextHitSides)) {
			Log(WARNING, "Rules5e", "Bad NEXTHIT '{}' of '{}' in 5espells.2da", nextHit, name);
		}
		spell.poolHeal = field(row, healColumn) == "POOL" && !spell.costPool.IsEmpty();
		const std::string stone = field(row, stoneColumn);
		if (stone == "MAKE") {
			spell.stone = SpellRules::StoneUse::Make;
		} else if (stone == "USE") {
			spell.stone = SpellRules::StoneUse::Use;
		}
		spell.level = Clamp(number(row, levelColumn), 0, 9);
		spell.removed = number(row, removedColumn) != 0;
		spell.dispel = number(row, dispelColumn) != 0;
		spell.upcast = number(row, upcastColumn) != 0;
		rules.spells[ResRef(name)] = spell;
	}
}

FifthEditionRules FifthEditionRules::Load()
{
	FifthEditionRules rules;
	AutoTable switches = gamedata->LoadTable("5erules", true);
	if (!switches) return rules;
	rules.loaded = true;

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
		} else if (name == "MULTICLASS_TOGETHER") {
			rules.multiclassTogether = value != 0;
		} else if (name == "MULTICLASS_XP_PERCENT") {
			if (value > 0) {
				rules.multiclassXPPercent = value;
			} else {
				Log(WARNING, "Rules5e", "MULTICLASS_XP_PERCENT must be positive, keeping {}", rules.multiclassXPPercent);
			}
		} else if (name == "DUALCLASS_5E") {
			rules.dualClass5e = value != 0;
		} else if (name == "CHARACTER_LEVEL_CAP") {
			rules.characterLevelCap = std::max(0, value);
		} else if (name == "MULTICLASS_TRIPLE_CAP") {
			rules.multiclassTripleCap = std::max(0, value);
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
		} else if (SaveTypeRow(name, "ADV_SAVE_") >= 0) {
			rules.advantageSaveTypeState[size_t(SaveTypeRow(name, "ADV_SAVE_"))] = value;
		} else if (SaveTypeRow(name, "DISADV_SAVE_") >= 0) {
			rules.disadvantageSaveTypeState[size_t(SaveTypeRow(name, "DISADV_SAVE_"))] = value;
		} else if (name == "CONDITION_ADVANTAGE") {
			rules.conditionAdvantage = value != 0;
		} else if (name == "ACTION_ECONOMY") {
			rules.actionEconomy = value != 0;
		} else if (name == "OFFHAND_BONUS_ACTION") {
			rules.offhandBonusAction = value != 0;
		} else if (name == "CONCENTRATION") {
			rules.concentration = value != 0;
		} else if (name == "UPCASTING") {
			rules.upcasting = value != 0;
		} else if (name == "FREE_PREPARATION") {
			rules.freePreparation = value != 0;
		} else if (name == "DISPEL_5E") {
			rules.dispel5e = value != 0;
		} else if (name == "ONE_SLOTTED_SPELL") {
			rules.oneSlottedSpell = value != 0;
		} else if (name == "OPPORTUNITY_ATTACKS") {
			rules.opportunityAttacks = value != 0;
		} else if (name == "TURN_BASED") {
			rules.turnBased = value != 0;
		} else if (name == "TURN_TIMEOUT") {
			rules.turnTimeout = FifthEditionRules::ValidTurnTimeout(value) ? value : 0;
		} else if (name == "ABILITY_SCORES") {
			rules.abilityScoreMethod = Clamp(value, 0, 2);
		} else if (name == "LEVELUP_HP") {
			rules.levelUpHPRolled = value != 0 ? 1 : 0;
		} else if (name == "FEAT_MARKER") {
			rules.featMarkerState = value;
		} else if (name == "ABILITY_CAP") {
			rules.abilityCap = Clamp(value, 1, 25);
		} else if (name == "HIT_DICE") {
			rules.hitDice = value != 0;
		} else if (name == "SPELL_ADV_ATTACK") {
			rules.spellAdvantageState = value;
		} else if (name == "SPELL_DC_BONUS") {
			rules.spellDCBonusState = value;
		} else if (name.compare(0, 6, "STATE_") == 0 && name.size() > 6) {
			rules.namedStates[name.substr(6)] = value;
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
		auto unarmoredColumn = classTable->GetColumnIndex("UNARMORED");
		auto martialColumn = classTable->GetColumnIndex("MARTIAL");
		auto deflectColumn = classTable->GetColumnIndex("DEFLECT");
		auto level = [&classTable](TableMgr::index_t row, const char* name) {
			const auto col = classTable->GetColumnIndex(TableMgr::key_t(name));
			return col == TableMgr::npos ? 0 : Clamp(atoi(classTable->QueryField(row, col).c_str()), 0, 100);
		};
		auto pool = [&classTable](TableMgr::index_t row, const char* name) {
			const auto col = classTable->GetColumnIndex(TableMgr::key_t(name));
			std::string value = col == TableMgr::npos ? "*" : classTable->QueryField(row, col);
			std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return char(toupper(c)); });
			return value == "*" || value.empty() || value.size() > 8 ? ResRef() : ResRef(value);
		};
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
			if (unarmoredColumn != TableMgr::npos) cls.unarmoredStat = AbilityStat(classTable->QueryField(row, unarmoredColumn));
			if (martialColumn != TableMgr::npos) cls.martialArtsLevel = std::max(0, atoi(classTable->QueryField(row, martialColumn).c_str()));
			if (deflectColumn != TableMgr::npos) cls.deflectLevel = std::max(0, atoi(classTable->QueryField(row, deflectColumn).c_str()));
			cls.sneakLevel = level(row, "SNEAK");
			cls.uncannyLevel = level(row, "UNCANNY");
			cls.evasionLevel = level(row, "EVASION");
			cls.rageLevel = level(row, "RAGE");
			cls.inspireLevel = level(row, "INSPIRE");
			cls.rerollPool = pool(row, "REROLL");
		}
	}

	LoadKitRules(rules);
	LoadPoolRules(rules);
	LoadGrantRules(rules);
	LoadChoiceRules(rules);
	LoadStoneRules(rules);
	LoadUniqueRules(rules);
	LoadCompanionRules(rules);
	LoadCharacterRules(rules);
	LoadSpellRules(rules);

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

bool FifthEditionRules::IsStoneItem(const ResRef& item) const
{
	return std::any_of(stones.begin(), stones.end(), [&item](const Stone& stone) { return stone.item == item; });
}

bool FifthEditionRules::KeepsCharges(const ResRef& item) const
{
	return IsStoneItem(item) || GetUnique(item);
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
		return size_t(characterLevel) > xpTable.size() ? -1 : xpTable[characterLevel - 1];
	}
	// above 20 XPLEVEL.2DA is unreachable on purpose: a fixed increment per level
	if (xpTable.size() < size_t(MaxClassLevel)) return -1;
	int64_t step = xpPerLevelAbove20 > 0 ? xpPerLevelAbove20 : int64_t(xpTable[MaxClassLevel - 1]) - xpTable[MaxClassLevel - 2];
	int64_t xp = xpTable[MaxClassLevel - 1] + std::max<int64_t>(step, 0) * (characterLevel - MaxClassLevel);
	return int(std::min<int64_t>(xp, std::numeric_limits<int>::max()));
}

bool FifthEditionRules::CharacterLevelAllowed(int characterLevel) const
{
	return characterLevelCap <= 0 || characterLevel <= characterLevelCap;
}

int FifthEditionRules::MaxClassLevelOf(int classCount) const
{
	classCount = std::max(1, classCount);
	if (characterLevelCap <= 0) return MaxClassLevel;
	if (classCount == 3 && multiclassTripleCap > 0) return std::min(multiclassTripleCap, int(MaxClassLevel));
	return std::min(characterLevelCap / classCount, int(MaxClassLevel));
}

int FifthEditionRules::LevelUpXP(const std::vector<int>& xpTable, int characterLevel) const
{
	if (!CharacterLevelAllowed(characterLevel)) return -1;
	return CharacterLevelXP(xpTable, characterLevel);
}

int FifthEditionRules::MulticlassXP(const std::vector<int>& xpTable, int classCount, int classLevel) const
{
	classCount = std::max(1, classCount);
	if (classLevel <= 1) return 0;
	if (classLevel > MaxClassLevelOf(classCount)) return -1;
	int full = CharacterLevelXP(xpTable, classCount * classLevel);
	if (full < 0) return -1;
	// ceil(percent * full / 100) in 64 bits: thresholds reach millions
	int64_t scaled = int64_t(full) * multiclassXPPercent;
	return int(std::min<int64_t>((scaled + 99) / 100, std::numeric_limits<int>::max()));
}

int FifthEditionRules::MulticlassLevelForXP(const std::vector<int>& xpTable, int classCount, int xp) const
{
	int level = 1;
	while (true) {
		int needed = MulticlassXP(xpTable, classCount, level + 1);
		if (needed < 0 || xp < needed) break;
		++level;
	}
	return level;
}

int FifthEditionRules::DualClassXP(const std::vector<int>& xpTable, int oldLevel, int newLevel) const
{
	if (newLevel > MaxClassLevel) return -1;
	return LevelUpXP(xpTable, oldLevel + newLevel);
}

int FifthEditionRules::DualClassLevelForXP(const std::vector<int>& xpTable, int oldLevel, int currentLevel, int xp) const
{
	int level = currentLevel;
	while (true) {
		int needed = DualClassXP(xpTable, oldLevel, level + 1);
		if (needed < 0 || xp < needed) break;
		++level;
	}
	return level;
}

bool FifthEditionRules::WizardSchoolLater() const
{
	constexpr ieDword MageClass = 1; // CLASS.IDS MAGE
	return std::any_of(choiceGroups.begin(), choiceGroups.end(), [](const ChoiceGroup& group) { return group.classID == MageClass && !group.raceID; });
}

bool FifthEditionRules::IgnoresXPCap() const
{
	return characterLevelCap <= 0;
}

int FifthEditionRules::LevelHitPoints(const HitDie& die, bool maximum)
{
	if (die.rolls <= 0 || die.sides <= 0) return die.bonus;
	if (maximum) return die.rolls * die.sides + die.bonus;
	// die / 2 + 1 per die, as 5e's fixed hit points: the average rounded up
	return die.rolls * (die.sides / 2 + 1) + die.bonus;
}

int FifthEditionRules::MulticlassHitPoints(const std::vector<ClassLevelGain>& classes, const HitDieRoll& roll)
{
	bool firstCharacterLevel = std::all_of(classes.begin(), classes.end(), [](const ClassLevelGain& gain) {
		return gain.fromLevel <= 0;
	});
	int hp = 0;
	for (size_t i = 0; i < classes.size(); ++i) {
		const ClassLevelGain& gain = classes[i];
		if (!gain.table || gain.table->empty()) continue;
		int lastRow = int(gain.table->size()) - 1;
		for (int level = std::max(0, gain.fromLevel); level < gain.toLevel; ++level) {
			bool maximum = firstCharacterLevel && i == 0 && level == 0;
			// rows from 0; only the very first character level uses row 0 (the first level's die)
			int row = maximum ? 0 : std::min(std::max(level, 1), lastRow);
			const HitDie& die = (*gain.table)[row];
			// LEVELUP_HP: a later level's die rolled instead of its average
			const int gained = !maximum && roll && die.rolls > 0 && die.sides > 0 ? roll(die.rolls, die.sides, die.bonus) : LevelHitPoints(die, maximum);
			hp += std::max(1, gained);
		}
	}
	return hp;
}

int FifthEditionRules::ConBonusLevels(int classLevel, int cap)
{
	return Clamp(classLevel, 0, std::max(0, cap));
}

bool FifthEditionRules::DualClassInactive(int oldLevel, int averageLevel) const
{
	if (dualClass5e) return false;
	return oldLevel >= averageLevel;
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

int FifthEditionRules::CharacterLevel(const Actor& actor) const
{
	if (multiclassTogether && actor.IsMultiClassed()) {
		int classes = std::min(3, int(CountBits(actor.multiclass)));
		static const std::array<unsigned int, 3> levelStats = { IE_LEVEL, IE_LEVEL2, IE_LEVEL3 };
		int total = 0;
		for (int i = 0; i < classes; ++i) {
			total += int(actor.GetBase(levelStats[i]));
		}
		return total;
	}
	if (dualClass5e && actor.IsDualClassed()) {
		return int(actor.GetBase(IE_LEVEL) + actor.GetBase(IE_LEVEL2));
	}
	return 0;
}

int FifthEditionRules::ProficiencyLevel(const Actor& actor) const
{
	int level = CharacterLevel(actor);
	return level > 0 ? level : int(actor.GetHighestLevel());
}

ieDword FifthEditionRules::SaveClass(const Actor& actor) const
{
	if (dualClass5e) {
		ieDword oldClass = actor.GetDualClassOldClass();
		if (oldClass) return oldClass;
	}
	return actor.GetBase(IE_CLASS);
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
	const ClassRules* cls = GetClass(SaveClass(target));
	bool proficient = cls && cls->saveProficiencies & (1 << type);
	// feats (Resilient): their SAVES while the character has them
	for (const Feat& feat : feats) {
		if (proficient) break;
		if (feat.saves & (1 << type) && target.fxqueue.HasSource(feat.spell)) proficient = true;
	}
	// a Transmuter's Stone of Constitution (STATE_SAVE_PROF_CON, while worn): proficiency in Constitution (death) saves
	constexpr ieDword deathSave = 2;
	if (!proficient && type == deathSave && HasNamedState(target, "SAVE_PROF_CON")) proficient = true;
	if (proficient) {
		modifier += ProficiencyBonus(ProficiencyLevel(target));
	}
	// effects (items, spells) improve 2e saves by lowering the save stat
	unsigned int stat = saveStats[std::min<size_t>(type, saveStats.size() - 1)];
	modifier += int(target.GetBase(stat)) - int(target.GetStat(stat));
	return modifier;
}

ieDword FifthEditionRules::CastingAbility(const Actor& caster) const
{
	const ClassRules* cls = GetClass(caster.GetBase(IE_CLASS));
	ieDword castingStat = cls ? cls->castingStat : 0;
	// per-class levels: the best casting ability of the classes taken (the spell's class isn't known here)
	if (!caster.classLevels5e.Empty()) {
		for (const auto& taken : caster.classLevels5e.Taken()) {
			const ClassRules* other = GetClass(taken.first);
			if (!other || !other->castingStat) continue;
			if (!castingStat || caster.GetStat(other->castingStat) > caster.GetStat(castingStat)) {
				castingStat = other->castingStat;
			}
		}
	}
	return castingStat;
}

int FifthEditionRules::SaveDC(const Actor* caster, const Effect* fx) const
{
	const ieDword castingStat = caster ? CastingAbility(*caster) : 0;
	if (castingStat) {
		// Innate Sorcery (SPELL_DC_BONUS): one higher
		const int bonus = spellDCBonusState >= 0 && caster->HasSpellState(ieDword(spellDCBonusState)) ? 1 : 0;
		return 8 + ProficiencyBonus(ProficiencyLevel(*caster)) + AbilityModifier(int(caster->GetStat(castingStat))) + bonus;
	}
	size_t level = fx ? std::min<size_t>(fx->SpellLevel, fallbackSaveDC.size() - 1) : 0;
	return fallbackSaveDC[level];
}

int FifthEditionRules::SpellAttackBonus(const Actor& caster, int spellLevel) const
{
	const ieDword castingStat = CastingAbility(caster);
	if (castingStat) {
		return ProficiencyBonus(ProficiencyLevel(caster)) + AbilityModifier(int(caster.GetStat(castingStat)));
	}
	// a monster's (or item's) attack spell: the bonus of a caster with the fallback DC
	return fallbackSaveDC[size_t(Clamp<int>(spellLevel, 0, int(fallbackSaveDC.size()) - 1))] - 8;
}

const FifthEditionRules::SpellRules* FifthEditionRules::GetSpell(const ResRef& spell) const
{
	if (spells.empty() || spell.IsEmpty()) return nullptr;
	auto it = spells.find(spell);
	return it == spells.end() ? nullptr : &it->second;
}

// a list spell name: SPWI or SPPR, its level digit, two digits; the level (0 if not one)
static int ListNameLevel(const ResRef& name, bool& wizard)
{
	const std::string text = name.c_str();
	if (text.size() != 7 || !isdigit(static_cast<unsigned char>(text[4])) || !isdigit(static_cast<unsigned char>(text[5])) ||
	    !isdigit(static_cast<unsigned char>(text[6]))) {
		return 0;
	}
	std::string prefix = text.substr(0, 4);
	std::transform(prefix.begin(), prefix.end(), prefix.begin(), [](unsigned char c) { return char(toupper(c)); });
	if (prefix != "SPWI" && prefix != "SPPR") return 0;
	wizard = prefix == "SPWI";
	return text[4] - '0';
}

bool FifthEditionRules::ListedAtNameLevel(const ResRef& name) const
{
	const SpellRules* spell = GetSpell(name);
	if (!spell) return true;
	bool wizard = false;
	return !spell->removed && (!spell->level || spell->level == ListNameLevel(name, wizard));
}

std::vector<ResRef> FifthEditionRules::MovedTo(bool wizard, int level) const
{
	std::vector<ResRef> moved;
	for (const auto& entry : spells) {
		const ResRef& name = entry.first;
		const SpellRules& spell = entry.second;
		bool isWizard = false;
		const int nameLevel = ListNameLevel(name, isWizard);
		if (nameLevel && isWizard == wizard && spell.level == level && nameLevel != level && !spell.removed) moved.push_back(name);
	}
	return moved;
}

bool FifthEditionRules::SpellRemoved(const ResRef& name) const
{
	const SpellRules* spell = GetSpell(name);
	return spell && spell->removed;
}

FifthEditionRules::HostOptions FifthEditionRules::GetHostOptions() const
{
	HostOptions options;
	options.oneSlottedSpell = oneSlottedSpell;
	options.opportunityAttacks = opportunityAttacks;
	options.turnBased = turnBased;
	options.turnTimeout = turnTimeout;
	options.characterLevelCap = characterLevelCap;
	options.xpPerLevelAbove20 = xpPerLevelAbove20;
	options.multiclassXPPercent = multiclassXPPercent;
	options.abilityScores = abilityScoreMethod;
	options.levelUpHP = levelUpHPRolled;
	return options;
}

void FifthEditionRules::ApplyHostOptions(const HostOptions& options)
{
	oneSlottedSpell = options.oneSlottedSpell;
	opportunityAttacks = options.opportunityAttacks;
	turnBased = options.turnBased;
	turnTimeout = options.turnTimeout;
	characterLevelCap = options.characterLevelCap;
	xpPerLevelAbove20 = options.xpPerLevelAbove20;
	multiclassXPPercent = options.multiclassXPPercent;
	abilityScoreMethod = options.abilityScores;
	levelUpHPRolled = options.levelUpHP;
}

const std::vector<std::string>& FifthEditionRules::HostOptions::Names()
{
	static const std::vector<std::string> names = { "ONE_SLOTTED_SPELL", "OPPORTUNITY_ATTACKS", "TURN_BASED", "CHARACTER_LEVEL_CAP",
							"XP_PER_LEVEL_ABOVE_20", "MULTICLASS_XP_PERCENT", "ABILITY_SCORES", "LEVELUP_HP",
							"TURN_TIMEOUT" };
	return names;
}

bool FifthEditionRules::HostOptions::Set(const std::string& name, int value)
{
	if (name == "ONE_SLOTTED_SPELL" && (value == 0 || value == 1)) {
		oneSlottedSpell = value != 0;
	} else if (name == "OPPORTUNITY_ATTACKS" && (value == 0 || value == 1)) {
		opportunityAttacks = value != 0;
	} else if (name == "TURN_BASED" && (value == 0 || value == 1)) {
		turnBased = value != 0;
	} else if (name == "CHARACTER_LEVEL_CAP" && value >= 0 && value <= 60) {
		characterLevelCap = value;
	} else if (name == "XP_PER_LEVEL_ABOVE_20" && value >= 0 && value <= 100000000) {
		xpPerLevelAbove20 = value;
	} else if (name == "MULTICLASS_XP_PERCENT" && value >= 1 && value <= 1000) {
		multiclassXPPercent = value;
	} else if (name == "ABILITY_SCORES" && value >= 0 && value <= 2) {
		abilityScores = value;
	} else if (name == "LEVELUP_HP" && (value == 0 || value == 1)) {
		levelUpHP = value;
	} else if (name == "TURN_TIMEOUT" && ValidTurnTimeout(value)) {
		turnTimeout = value;
	} else {
		return false;
	}
	return true;
}

std::string FifthEditionRules::HostOptions::Encode() const
{
	std::string text;
	for (const std::string& name : Names()) {
		int value = 0;
		Get(name, value);
		if (!text.empty()) text += ';';
		text += name + "=" + std::to_string(value);
	}
	return text;
}

bool FifthEditionRules::HostOptions::Decode(const std::string& text)
{
	HostOptions decoded = *this;
	if (text.empty()) return true;
	for (const std::string& part : Explode<std::string, std::string>(text, ';')) {
		const size_t eq = part.find('=');
		if (eq == std::string::npos || !IsNumber(part.substr(eq + 1))) return false;
		if (!decoded.Set(part.substr(0, eq), atoi(part.substr(eq + 1).c_str()))) return false;
	}
	*this = decoded;
	return true;
}

bool FifthEditionRules::HostOptions::Get(const std::string& name, int& value) const
{
	const std::array<int, 9> values = { oneSlottedSpell, opportunityAttacks, turnBased, characterLevelCap,
					    xpPerLevelAbove20, multiclassXPPercent, abilityScores, levelUpHP, turnTimeout };
	const auto& names = Names();
	for (size_t i = 0; i < names.size(); ++i) {
		if (names[i] == name) {
			value = values[i];
			return true;
		}
	}
	return false;
}

bool FifthEditionRules::ValidTurnTimeout(int seconds)
{
	return seconds == 0 || seconds == 30 || seconds == 60 || seconds == 120;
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

// a hostile creature next to the actor (5 feet): ranged attacks have disadvantage
static bool HostileInReach(const Actor& actor)
{
	const Map* area = actor.GetCurrentArea();
	if (!area) return false;
	for (const Actor* other : area->GetAllActors()) {
		if (other == &actor || !other->ValidTarget(GA_NO_DEAD | GA_NO_UNSCHEDULED | GA_NO_HIDDEN)) continue;
		if (EARelation(&actor, other) != EAR_HOSTILE) continue;
		if (other->GetStat(IE_STATE_ID) & (STATE_HELPLESS | STATE_SLEEP)) continue;
		if (WithinPersonalRange(other, &actor, 5)) return true;
	}
	return false;
}

bool FifthEditionRules::HasNamedState(const Actor& actor, const std::string& name) const
{
	const auto it = namedStates.find(name);
	return it != namedStates.end() && InState(&actor, it->second);
}

int FifthEditionRules::AttackAdvantage(const Actor& attacker, const Actor* target, bool ranged) const
{
	bool advantage = InState(&attacker, advantageAttackState) || InState(target, advantageAgainstState);
	bool disadvantage = InState(&attacker, disadvantageAttackState) || InState(target, disadvantageAgainstState);
	if (conditionAdvantage) {
		const ieDword attackerState = attacker.GetStat(IE_STATE_ID);
		// blinded: own attacks at disadvantage, attacks against at advantage
		if (attackerState & STATE_BLIND) disadvantage = true;
		if (target) {
			const ieDword targetState = target->GetStat(IE_STATE_ID);
			if (targetState & STATE_BLIND) advantage = true;
			// unconscious, paralysed, stunned, held
			if (targetState & (STATE_HELPLESS | STATE_SLEEP)) advantage = true;
			// an unseen attacker
			if (attacker.IsInvisibleTo(target)) advantage = true;
		}
		// Sharpshooter: no disadvantage for shooting in melee
		if (ranged && HostileInReach(attacker) && !HasNamedState(attacker, "SHARPSHOOTER")) disadvantage = true;
	}
	return Combine(advantage, disadvantage);
}

int FifthEditionRules::SaveAdvantage(const Actor& actor) const
{
	return Combine(InState(&actor, advantageSaveState), InState(&actor, disadvantageSaveState));
}

int FifthEditionRules::SaveAdvantage(const Actor& actor, ieDword type) const
{
	bool advantage = InState(&actor, advantageSaveState);
	bool disadvantage = InState(&actor, disadvantageSaveState);
	if (type < advantageSaveTypeState.size()) {
		advantage = advantage || InState(&actor, advantageSaveTypeState[type]);
		disadvantage = disadvantage || InState(&actor, disadvantageSaveTypeState[type]);
	}
	return Combine(advantage, disadvantage);
}

bool FifthEditionRules::HasSaveAdvantageStates() const
{
	auto any = [](const std::array<int, 5>& states) {
		return std::any_of(states.begin(), states.end(), [](int state) { return state >= 0; });
	};
	return advantageSaveState >= 0 || disadvantageSaveState >= 0 || any(advantageSaveTypeState) || any(disadvantageSaveTypeState);
}

}
