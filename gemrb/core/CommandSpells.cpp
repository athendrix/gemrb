// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// LearnSpell from a peer (fork/CLIENT.md §10): only what a GUI flow teaches. The host keeps full
// rights (its console and debug windows); a non-host seat may have its party member learn
//  - a scroll it carries, in a batch whose next part destroys that scroll (Spellbook.LearnFromScroll
//    scribes and consumes in one command), as a caster that may learn from scrolls;
//  - the innate of a sequencer or contingency it stored (GUIMG.ContingencyOk: the source + "D");
//  - an innate class ability (GUICommon.AddClassAbility "GA_", the clab tables of its classes and
//    kit at its level) or an HLA it may take (LUHLASelection, the lu<abbr>.2da tables);
//  - a level-up pick: a spell of the class lists (SPWIxyy / SPPRxyy as Spellbook.GetMageSpells and
//    GetLearnablePriestSpells build them) of a class that casts from that book, as many as the
//    spells-known tables give: in a level-up batch, table(new level) - table(old level) per spell
//    level (SPLSRCKN, SPLBRDKN, SPLSHMKN, SPLWIZKN, or the class's KNOWN table of 5eclass.2da),
//    for spontaneous books (sorcerers, 5erules.2da CLASS_BOOKTYPES, PREPARED_PRIESTS); outside a
//    level-up, up to the table at the class's level (a new dual-class at level 1, a re-sent
//    pick); memorising priests learn their whole list up to the highest level they have slots for.

#include "ie_stats.h"

#include "CommandVerbs.h"
#include "EffectQueue.h"
#include "Game.h"
#include "GameData.h"
#include "Interface.h"
#include "Item.h"
#include "Rules5e.h"
#include "SessionLevelUp.h"
#include "Spell.h"
#include "Spellbook.h"
#include "TableMgr.h"

#include "Scriptable/Actor.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace GemRB {

namespace {

	using CommandDetail::FindCommandable;
	using CommandDetail::PlainResRef;

	bool Refuse(std::string* reason, std::string why)
	{
		if (reason) *reason = std::move(why);
		return false;
	}

	bool SameName(const std::string& a, const std::string& b)
	{
		return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
			       return tolower(static_cast<unsigned char>(x)) == tolower(static_cast<unsigned char>(y));
		       });
	}

	std::string Upper(std::string text)
	{
		for (char& c : text) c = char(toupper(static_cast<unsigned char>(c)));
		return text;
	}

	std::string RefString(const ResRef& ref)
	{
		return std::string(ref.c_str(), ref.length());
	}

	AutoTable Table(const std::string& name)
	{
		if (!PlainResRef(name) || !gamedata->Exists(ResRef(name.c_str()), IE_2DA_CLASS_ID, true)) return nullptr;
		return gamedata->LoadTable(ResRef(name.c_str()), true);
	}

	// a field by row and column name; "*" when either is missing
	std::string Field(const AutoTable& table, const std::string& row, const std::string& column)
	{
		if (!table) return "*";
		const TableMgr::index_t r = table->GetRowIndex(row);
		const TableMgr::index_t c = table->GetColumnIndex(column);
		if (r == TableMgr::npos || c == TableMgr::npos) return "*";
		return table->QueryField(r, c);
	}

	// GemRB's Table.GetValue (row, column, GTV_INT) of a table by names: the default when missing
	int Value(const AutoTable& table, const std::string& row, const std::string& column)
	{
		if (!table) return 0;
		return table->QueryFieldSigned<int>(row, column);
	}

	// --- what a spell is -------------------------------------------------------------------

	struct SpellFacts {
		bool exists = false;
		ieWord type = 0; // IE_SPL_*
		int level = 0; // 1-9
		ieWord exclusion = 0;
		ieWord priestType = 0;
	};

	SpellFacts Facts(const ResRef& ref)
	{
		SpellFacts facts;
		if (ref.IsEmpty() || !PlainResRef(ref) || !gamedata->Exists(ref, IE_SPL_CLASS_ID, true)) return facts;
		const Spell* spell = gamedata->GetSpell(ref, true);
		if (!spell) return facts;
		facts.exists = true;
		facts.type = spell->SpellType;
		facts.level = int(spell->SpellLevel);
		facts.exclusion = spell->ExclusionSchool;
		facts.priestType = spell->PriestType;
		gamedata->FreeSpell(spell, ref, false);
		return facts;
	}

	// the alignment's exclusion bit (aligns.2da, column 5 of the row whose column 3 is the alignment)
	ieDword AlignmentUsability(const Actor* actor)
	{
		AutoTable aligns = Table("aligns");
		if (!aligns || aligns->GetColumnCount() < 6) return 0;
		const TableMgr::index_t row = aligns->FindTableValue(3, long(actor->GetStat(IE_ALIGNMENT)));
		if (row == TableMgr::npos) return 0;
		return aligns->QueryFieldUnsigned<ieDword>(row, 5);
	}

	// whether name is one of the spells the GUI lists for a level (Spellbook.GetMageSpells,
	// GetLearnablePriestSpells: SPWI/SPPR + level + index up to spells.2da's count, hidespl.2da)
	bool InSpellList(const std::string& name, bool wizard, int level)
	{
		const std::string prefix = wizard ? "SPWI" : "SPPR";
		if (name.size() != 7 || !SameName(name.substr(0, 4), prefix)) return false;
		if (!isdigit(static_cast<unsigned char>(name[5])) || !isdigit(static_cast<unsigned char>(name[6]))) return false;
		// 5espells.2da: a spell the lists offer at another level (LEVEL), or not at all (REMOVED)
		const FifthEditionRules& rules = FifthEditionRules::Active();
		const ResRef ref(name.c_str());
		if (rules.SpellRemoved(ref)) return false;
		if (!rules.ListedAtNameLevel(ref)) {
			const auto moved = rules.MovedTo(wizard, level);
			if (std::find(moved.begin(), moved.end(), ref) == moved.end()) return false;
		} else if (name[4] != char('0' + level)) {
			return false;
		}
		const int index = (name[5] - '0') * 10 + (name[6] - '0');
		if (index < 1) return false;
		AutoTable hidden = Table("hidespl");
		int count = 99;
		if (hidden) {
			if (Value(hidden, Upper(name), "IS_HIDDEN")) return false;
		} else {
			AutoTable spells = Table("spells");
			count = Value(spells, wizard ? "MAGE" : "PRIEST", std::to_string(level));
		}
		return index <= count;
	}

	// --- the actor's casting classes ---------------------------------------------------------

	struct CasterClass {
		ieDword classID = 0;
		std::string row; // clskills.2da / CLASS.IDS name
		std::string table; // MXSPLxxx of its book
		int bookType = 0; // BOOKTYPE (5erules.2da CLASS_BOOKTYPES applied): 2, 3 spontaneous
		ieDword levelStat = IE_LEVEL; // 0: a 5e per-class level
	};

	ieDword ClassID(const std::string& row)
	{
		for (const char* name : { "clastext", "classes" }) {
			AutoTable table = Table(name);
			if (!table) continue;
			const TableMgr::index_t r = table->GetRowIndex(row);
			const TableMgr::index_t c = table->GetColumnIndex("CLASSID");
			if (r != TableMgr::npos && c != TableMgr::npos) return table->QueryFieldUnsigned<ieDword>(r, c);
		}
		return 0;
	}

	// GetClassFlag: the priest class flag of a slot table (SpellDivine bits it can't learn)
	ieWord PriestClassFlag(const std::string& table)
	{
		const std::string name = Upper(table);
		if (name == "MXSPLPRS" || name == "MXSPLPAL") return 0x4000;
		if (name == "MXSPLDRU" || name == "MXSPLRAN" || name == "MXSPLSHM") return 0x8000;
		return 0;
	}

	bool TakesClassLevel(const Command& part, ieDword actor)
	{
		return part.verb == CommandVerb::TakeClassLevel && part.actors.size() == 1 && part.actors[0] == actor;
	}

	// the classes of the actor that cast from book (wizard or priest), with their slot tables;
	// with 5e per-class levels (or a batch taking one) also the classes the batch takes
	std::vector<CasterClass> CasterClasses(const Actor* actor, bool wizard, const std::vector<Command>* batch)
	{
		std::vector<CasterClass> casters;
		AutoTable skills = Table("clskills");
		if (!skills) return casters;
		std::vector<std::pair<ieDword, std::string>> classes; // class ID, row
		std::vector<ieDword> stats;
		const bool takes = batch && std::any_of(batch->begin(), batch->end(), [&](const Command& part) { return TakesClassLevel(part, actor->GetGlobalID()); });
		if (!actor->classLevels5e.Empty() || takes) {
			std::set<ieDword> ids;
			for (const auto& taken : actor->CurrentClassLevels5e().Taken()) ids.insert(taken.first);
			if (batch) {
				for (const Command& part : *batch) {
					if (TakesClassLevel(part, actor->GetGlobalID()) && part.ints[0] > 0) ids.insert(ieDword(part.ints[0]));
				}
			}
			for (ieDword id : ids) {
				classes.emplace_back(id, CommandDetail::ClassRowName(id));
				stats.push_back(0);
			}
		} else {
			const std::vector<std::string> rows = CommandDetail::ActorClassRows(actor);
			if (rows.empty()) return casters;
			if (rows.size() == 1) {
				classes.emplace_back(actor->GetBase(IE_CLASS), rows[0]);
				stats.push_back(IE_LEVEL);
			} else {
				// a multi- or dual-class: its parts in name order hold IE_LEVEL, IE_LEVEL2, IE_LEVEL3
				const ieDword levelStats[] = { IE_LEVEL, IE_LEVEL2, IE_LEVEL3 };
				for (size_t i = 1; i < rows.size() && i <= 3; ++i) {
					classes.emplace_back(ClassID(rows[i]), rows[i]);
					stats.push_back(levelStats[i - 1]);
				}
			}
		}
		for (size_t i = 0; i < classes.size(); ++i) {
			const std::string& row = classes[i].second;
			if (row.empty()) continue;
			std::string table;
			if (wizard) {
				table = Field(skills, row, "MAGESPELL");
				const auto kitIndex = actor->ClassKitIndex();
				const std::string kitTable = kitIndex == TableMgr::npos ? "" : FifthEditionRules::Active().KitSlotTable(ieDword(kitIndex));
				if (table != "*" && !kitTable.empty()) table = kitTable;
			} else {
				table = Field(skills, row, "CLERICSPELL");
				if (table == "*") {
					table = Field(skills, row, "DRUIDSPELL");
					// Spellbook.GetPriestSpellTable: no druid table in the originals
					if (SameName(table, "MXSPLDRU") && !Table("mxspldru")) table = "MXSPLPRS";
				}
			}
			if (table == "*" || !PlainResRef(table)) continue;
			CasterClass caster;
			caster.classID = classes[i].first;
			caster.row = row;
			caster.table = table;
			const std::string book = Field(skills, row, "BOOKTYPE");
			const int tableBookType = book == "*" ? 0 : atoi(book.c_str());
			caster.bookType = FifthEditionRules::Active().BookType(caster.classID, tableBookType);
			caster.levelStat = stats[i];
			casters.push_back(caster);
		}
		return casters;
	}

	// Spellbook.GetSpellLearningTable: the spells to choose per class level and spell level
	std::string KnownTable(const CasterClass& caster)
	{
		// 5ekit.2da: a kit's own tables (the Warlock's)
		const std::string kitKnown = FifthEditionRules::Active().KitKnownTable(caster.table);
		if (!kitKnown.empty() && Table(kitKnown)) return kitKnown;
		AutoTable fifth = Table("5eclass");
		const std::string known = Field(fifth, caster.row, "KNOWN");
		if (known != "*" && Table(known)) return known;
		const std::string name = Upper(caster.table);
		if (name == "MXSPLSOR" || name == "MXSPLSRC") return "SPLSRCKN";
		if (name == "MXSPLBRD") return "SPLBRDKN";
		if (name == "MXSPLSHM") return "SPLSHMKN";
		if (name == "MXSPLWIZ") return "SPLWIZKN";
		return caster.table;
	}

	// whether the class chooses its spells of this book (LevelUp.py: a sorcerer-style book with a
	// mage table, or with 5erules.2da PREPARED_PRIESTS a spontaneous priest book)
	bool Chooses(const CasterClass& caster, bool wizard)
	{
		if (wizard) return caster.bookType & 2;
		return FifthEditionRules::Active().preparedPriests && caster.bookType == 3;
	}

	// LevelUp.py's memorising mage (MXSPLWIZ, BG2 and the EEs): it chooses the spells its learning table
	// (SPLWIZKN, or a 5e spellbook: 5eclass.2da KNOWN) gives at the spell levels it can cast
	bool MemorisingMage(const CasterClass& caster)
	{
		const std::string& game = core->config.GameType;
		const bool bg2 = game == "bg2" || game == "bg2ee" || game == "bgee" || game == "pstee"; // GameCheck.IsBG2 or IsAnyEE
		return bg2 && !(caster.bookType & 2) && SameName(caster.table, "MXSPLWIZ");
	}

	int ClassLevel(const Actor* actor, const CasterClass& caster)
	{
		if (!caster.levelStat) return actor->CurrentClassLevels5e().Get(caster.classID);
		return int(actor->GetBase(caster.levelStat));
	}

	// the class's level once the batch applied: its level stat as set, or a TakeClassLevel
	int BatchClassLevel(const Actor* actor, const CasterClass& caster, const std::vector<Command>& batch)
	{
		int level = ClassLevel(actor, caster);
		for (const Command& part : batch) {
			if (part.actors.size() != 1 || part.actors[0] != actor->GetGlobalID()) continue;
			if (caster.levelStat && part.verb == CommandVerb::LevelUp) {
				const std::array<int, 3> after = SessionLevelUp::LevelStatsAfter(*actor);
				if (caster.levelStat >= IE_LEVEL && caster.levelStat <= IE_LEVEL3) {
					level = after[caster.levelStat == IE_LEVEL ? 0 : (caster.levelStat == IE_LEVEL2 ? 1 : 2)];
				}
				continue;
			}
			if (caster.levelStat && part.verb == CommandVerb::SetStat && part.ints[0] == int32_t(caster.levelStat)) {
				level = part.ints[1];
			} else if (!caster.levelStat && part.verb == CommandVerb::TakeClassLevel && part.ints[0] == int32_t(caster.classID)) {
				++level;
			}
		}
		return level;
	}

	bool IsLevelChange(const Command& part, ieDword actor)
	{
		if (part.actors.size() != 1 || part.actors[0] != actor) return false;
		if (part.verb == CommandVerb::TakeClassLevel || part.verb == CommandVerb::LevelUp) return true;
		return part.verb == CommandVerb::SetStat && (part.ints[0] == IE_LEVEL || part.ints[0] == IE_LEVEL2 || part.ints[0] == IE_LEVEL3);
	}

	// the memorisable slots (without bonus) of the book at spell level, after the batch's earlier slot counts
	int Slots(const Actor* actor, int book, int level, const std::vector<Command>* earlier)
	{
		const int32_t stat = int32_t(CommandDetail::MemorizableSlotsStat | unsigned(book) << 4 | unsigned(level - 1));
		if (earlier) {
			for (auto it = earlier->rbegin(); it != earlier->rend(); ++it) {
				if (it->verb == CommandVerb::SetStat && it->ints[0] == stat && it->actors.size() == 1 && it->actors[0] == actor->GetGlobalID()) {
					return it->ints[1];
				}
			}
		}
		return actor->spellbook.GetMemorizableSpellsCount(book, unsigned(level - 1), false);
	}

	bool IsLearn(const Command& part, ieDword actor)
	{
		return part.verb == CommandVerb::LearnSpell && part.actors.size() == 1 && part.actors[0] == actor;
	}

	// --- the paths -----------------------------------------------------------------------------

	EffectRef& LearnSpellRef()
	{
		static EffectRef ref = { "Spell:Learn", -1 };
		return ref;
	}

	// a level-up pick (LUSpellSelection) or a priest's free spell (Spellbook.LearnPriestSpells)
	bool CheckPick(const Actor* actor, const Command& cmd, const SpellFacts& facts, const std::vector<Command>* batch, size_t index, std::string* reason)
	{
		if (cmd.ints[0] != 0) return Refuse(reason, "level-up picks take no flags");
		const bool wizard = facts.type == IE_SPL_WIZARD;
		if (!wizard && facts.type != IE_SPL_PRIEST) return Refuse(reason, "not a wizard or priest spell");
		const int book = wizard ? IE_SPELL_TYPE_WIZARD : IE_SPELL_TYPE_PRIEST;
		const int level = facts.level;
		if (level < 1 || level > (wizard ? 9 : 7)) return Refuse(reason, "spell level");
		if (cmd.ints[1] != -1 && cmd.ints[1] != book) return Refuse(reason, "another book");
		if (actor->spellbook.KnowSpell(cmd.resref)) return Refuse(reason, "spell already known");
		const std::string name = RefString(cmd.resref);
		if (!InSpellList(name, wizard, level)) return Refuse(reason, "not a spell of the class lists");
		// LUSpellSelection lists as a generalist (kit 0x4000) of the actor's alignment
		const ieDword usability = AlignmentUsability(actor) | (wizard ? 0x4000 : 0);
		if (facts.exclusion & usability) return Refuse(reason, "spell excluded for the actor");

		const std::vector<CasterClass> casters = CasterClasses(actor, wizard, batch);
		const std::vector<Command> none;
		const std::vector<Command> before = batch ? std::vector<Command>(batch->begin(), batch->begin() + std::ptrdiff_t(index)) : none;
		const bool levelUp = batch && std::any_of(batch->begin(), batch->end(), [&](const Command& part) { return IsLevelChange(part, actor->GetGlobalID()); });

		// the picks of this spell level in the batch before this one (distinct spells)
		std::set<std::string> picks;
		for (const Command& part : before) {
			if (!IsLearn(part, actor->GetGlobalID()) || part.ints[0] != 0 || part.resref == cmd.resref) continue;
			const SpellFacts other = Facts(part.resref);
			if (other.type == facts.type && other.level == level) picks.insert(Upper(RefString(part.resref)));
		}

		int allowance = 0;
		bool chooser = false;
		for (const CasterClass& caster : casters) {
			if (!wizard && (facts.priestType & PriestClassFlag(caster.table))) continue; // a druid spell for a cleric, ...
			if (wizard && levelUp && MemorisingMage(caster)) {
				// LUSpellSelection: only spell levels the slot table gives at the new level; a level that was
				// castable before gives the table's increase, a newly castable one its whole count
				AutoTable known = Table(KnownTable(caster));
				AutoTable slots = Table(caster.table);
				const int current = ClassLevel(actor, caster);
				const int now = BatchClassLevel(actor, caster, *batch);
				const std::string column = std::to_string(level);
				const auto castable = [&slots, &column](int classLevel) { return classLevel > 0 && Value(slots, std::to_string(classLevel), column) > 0; };
				chooser = true;
				if (now <= current || !castable(now)) continue;
				allowance += Value(known, std::to_string(now), column) - (castable(current) ? Value(known, std::to_string(current), column) : 0);
				continue;
			}
			if (!Chooses(caster, wizard)) {
				// memorising priests learn their whole list up to the highest level they have slots for
				if (!wizard && Slots(actor, book, level, &before) > 0) return true;
				// a new dual-class wizard picks its first spells (DualClass.py, at class level 1)
				if (wizard && actor->IsDualClassed() && ClassLevel(actor, caster) <= 1 && !levelUp) {
					AutoTable known = Table(KnownTable(caster));
					allowance += Value(known, "1", std::to_string(level));
					chooser = true;
				}
				continue;
			}
			chooser = true;
			AutoTable known = Table(KnownTable(caster));
			const int current = ClassLevel(actor, caster);
			if (levelUp) {
				const int now = BatchClassLevel(actor, caster, *batch);
				if (now > current) allowance += Value(known, std::to_string(now), std::to_string(level)) - Value(known, std::to_string(current), std::to_string(level));
			} else {
				allowance += Value(known, std::to_string(current), std::to_string(level));
			}
		}
		if (!chooser) return Refuse(reason, "no class of the actor chooses these spells");
		if (!levelUp) {
			// outside a level-up: up to the table's total for the class's level
			const int known = int(actor->spellbook.GetKnownSpellsCount(book, unsigned(level - 1)));
			if (known + int(picks.size()) + 1 > allowance) return Refuse(reason, "no spell of this level to choose");
			return true;
		}
		if (int(picks.size()) + 1 > allowance) return Refuse(reason, "more spells than the level gives");
		return true;
	}

	// Spellbook.CannotLearnScrolls: sorcerer-style wizard books can't, unless 5erules.2da
	// SPONTANEOUS_SCROLLS and the class has a mage table
	bool CanLearnScrolls(const Actor* actor)
	{
		const std::vector<CasterClass> casters = CasterClasses(actor, true, nullptr);
		if (casters.empty()) return false;
		for (const CasterClass& caster : casters) {
			if (!(caster.bookType & 2)) return true;
			if (FifthEditionRules::Active().spontaneousScrolls) return true;
		}
		return false;
	}

}

namespace CommandDetail {

	ResRef ScrollSpell(const Actor* actor, int slot)
	{
		if (!actor || slot < 0 || slot >= actor->inventory.GetSlotCount()) return {};
		const CREItem* slotItem = actor->inventory.GetSlotItem(unsigned(slot));
		if (!slotItem) return {};
		const Item* item = gamedata->GetItem(slotItem->ItemResRef, true);
		if (!item) return {};
		ResRef spell;
		// GemRB.GetItem's "Spell": a scroll whose second header teaches a spell
		if (core->CheckItemType(item, SLOT_SCROLL) && item->extHeaders.size() >= 2 && !item->extHeaders[1].features.empty()) {
			const Effect* fx = item->extHeaders[1].features[0].get();
			EffectQueue::ResolveEffect(LearnSpellRef());
			if (LearnSpellRef().opcode >= 0 && fx->Opcode == ieDword(LearnSpellRef().opcode)) spell = fx->Resource;
		}
		gamedata->FreeItem(item, slotItem->ItemResRef, false);
		return spell;
	}

	bool CheckPeerLearnSpell(const Game& game, const Command& cmd, const std::vector<Command>* batch, size_t index, std::string* reason)
	{
		const Actor* actor = cmd.actors.size() == 1 ? FindCommandable(game, cmd.actors[0]) : nullptr;
		if (!actor || !actor->InParty) return Refuse(reason, "not a party member under the players' control");
		if (cmd.target) return Refuse(reason, "no target");
		if (!PlainResRef(cmd.resref)) return Refuse(reason, "spell name");
		if (cmd.ints[0] & ~(LS_ADDXP | LS_LEARN | LS_STATS | LS_MEMO)) return Refuse(reason, "learn flags");
		if (cmd.ints[1] < -1 || cmd.ints[1] >= actor->spellbook.GetTypes() || cmd.ints[2] < -1 || cmd.ints[2] > 8 || cmd.ints[3] != 0) {
			return Refuse(reason, "book or level");
		}
		const SpellFacts facts = Facts(cmd.resref);
		if (!facts.exists) return Refuse(reason, "no such spell");
		const ieDword id = actor->GetGlobalID();

		// scribing (Spellbook.LearnFromScroll): the next part of the batch destroys the scroll
		const Command* next = batch && index + 1 < batch->size() ? &(*batch)[index + 1] : nullptr;
		if (next && next->verb == CommandVerb::InventoryItem && next->actors.size() == 1 && next->actors[0] == id && next->ints[3] == 1) {
			if (cmd.ints[0] & ~(LS_ADDXP | LS_STATS | LS_LEARN)) return Refuse(reason, "scroll learn flags");
			if (next->ints[1] != 1) return Refuse(reason, "one scroll is used");
			if (ScrollSpell(actor, next->ints[0]) != cmd.resref) return Refuse(reason, "no scroll of that spell in the slot");
			if (facts.type != IE_SPL_WIZARD || !CanLearnScrolls(actor)) return Refuse(reason, "the actor can't learn from scrolls");
			if (FifthEditionRules::Active().SpellRemoved(cmd.resref)) return Refuse(reason, "a spell the 5e rules removed");
			return true;
		}

		// an HLA innate (LUHLASelection: "learn it or memorize another one"), its HLA effect next
		if (!(cmd.ints[0] & ~(LS_MEMO | LS_LEARN)) && (cmd.ints[0] & LS_MEMO) && IsHLAPick(next, actor, cmd.resref)) {
			std::vector<Command> before;
			if (batch) before.assign(batch->begin(), batch->begin() + std::ptrdiff_t(index));
			std::string why;
			if (HLAEntitledNow(actor, cmd.resref, &before, &why)) return true;
		}

		// innates: learnt once (another use is a memorisation), memorised at once
		const bool known = actor->spellbook.KnowSpell(cmd.resref);
		if (!(cmd.ints[0] & ~(LS_MEMO | LS_LEARN)) && (cmd.ints[0] & LS_MEMO) && !known) {
			// the sequencer's or contingency's own innate (GUIMG.ContingencyOk: source + "D")
			const std::string name = RefString(cmd.resref);
			if (name.size() >= 2 && toupper(static_cast<unsigned char>(name.back())) == 'D') {
				const ResRef source(name.c_str(), name.size() - 1);
				static EffectRef store = { "Sequencer:Store", -1 };
				static EffectRef contingency = { "CastSpellOnCondition", -1 };
				if (actor->fxqueue.HasEffectWithSource(store, source) || actor->fxqueue.HasEffectWithSource(contingency, source)) return true;
			}
			if (ClassAbilityEntitled(actor, cmd.resref, true)) return true;
		}

		if (cmd.ints[0] == 0 && !core->HasFeature(GFFlags::RULES_3ED)) {
			return CheckPick(actor, cmd, facts, batch, index, reason);
		}
		return Refuse(reason, "not a spell the actor may learn now");
	}

}

}
