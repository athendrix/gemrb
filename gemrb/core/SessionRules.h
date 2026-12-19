// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// What the session's chargen and level-up rules (SessionCharGen.cpp, SessionLevelUp.cpp) share: the
// GUI scripts' table lookups (GemRB.Table, GUICommon, Spellbook) and their commands, applied at
// once with the session's trust. Internal to the core.

#ifndef SESSIONRULES_H
#define SESSIONRULES_H

#include "ie_stats.h"

#include "Command.h"
#include "CommandVerbs.h"
#include "Effect.h"
#include "Game.h"
#include "GameData.h"
#include "Interface.h"
#include "Rules5e.h"
#include "Spell.h"
#include "Spellbook.h"
#include "TableMgr.h"

#include "Scriptable/Actor.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <vector>

namespace GemRB {
namespace SessionRules {

	constexpr std::array<unsigned int, 6> AbilityStats { IE_STR, IE_DEX, IE_CON, IE_INT, IE_WIS, IE_CHR };
	constexpr unsigned int ProfsTableOffset = 8; // weapprof.2da: bg1's rows first
	constexpr int LUSkillsMax = 250;
	constexpr unsigned int CustomBio = 62016; // ieStrRef::BIO_START, one per party slot
	constexpr unsigned int DefaultBio = 33347;

	inline bool Fail(std::string* why, std::string text)
	{
		if (why) *why = std::move(text);
		return false;
	}

	// GemRB.Table.GetValue (..., GTV_INT): a number of any base, 0 when it is none
	inline long Num(const std::string& value)
	{
		long n = 0;
		valid_signednumber(value.c_str(), n);
		return n;
	}

	inline bool IsStar(const std::string& value)
	{
		return value.empty() || value == "*";
	}

	// a table, as CommonTables and GemRB.LoadTable give them (missing: every lookup fails)
	class Table {
	public:
		explicit Table(const char* name)
			: table(gamedata->LoadTable(ResRef(name), true)) {}
		explicit Table(const ResRef& name)
			: table(gamedata->LoadTable(name, true)) {}
		// a name longer than a resref names no table
		explicit Table(const std::string& name)
			: table(name.empty() || name.size() > 8 ? nullptr : gamedata->LoadTable(ResRef(name), true)) {}
		explicit operator bool() const { return bool(table); }
		const std::string& Get(TableMgr::index_t row, TableMgr::index_t col) const { return table ? table->QueryField(row, col) : Empty(); }
		const std::string& Get(const std::string& row, const std::string& col) const { return table ? table->QueryField(Row(row), Col(col)) : Empty(); }
		const std::string& Get(const std::string& row, TableMgr::index_t col) const { return table ? table->QueryField(Row(row), col) : Empty(); }
		const std::string& Get(TableMgr::index_t row, const std::string& col) const { return table ? table->QueryField(row, Col(col)) : Empty(); }
		template<typename R, typename C>
		long Int(const R& row, const C& col) const
		{
			return Num(Get(row, col));
		}
		TableMgr::index_t Row(const std::string& name) const { return table ? table->GetRowIndex(name) : TableMgr::npos; }
		TableMgr::index_t Col(const std::string& name) const { return table ? table->GetColumnIndex(name) : TableMgr::npos; }
		bool HasRow(const std::string& name) const { return Row(name) != TableMgr::npos; }
		TableMgr::index_t Rows() const { return table ? table->GetRowCount() : 0; }
		TableMgr::index_t Cols() const { return table ? table->GetColumnCount() : 0; }
		TableMgr::index_t ColNames() const { return table ? table->GetColNamesCount() : 0; }
		const std::string& RowName(TableMgr::index_t i) const { return table ? table->GetRowName(i) : Empty(); }
		const std::string& ColName(TableMgr::index_t i) const { return table ? table->GetColumnName(i) : Empty(); }
		// Table.FindValue (column, value): the first row whose field is the number value
		TableMgr::index_t Find(const std::string& col, long value) const
		{
			const TableMgr::index_t c = Col(col);
			for (TableMgr::index_t r = 0; table && c != TableMgr::npos && r < Rows(); ++r) {
				if (Int(r, c) == value) return r;
			}
			return TableMgr::npos;
		}
		TableMgr::index_t Find(TableMgr::index_t c, long value) const
		{
			for (TableMgr::index_t r = 0; table && r < Rows(); ++r) {
				if (Int(r, c) == value) return r;
			}
			return TableMgr::npos;
		}
		TableMgr::index_t FindText(const std::string& col, const std::string& value) const
		{
			const TableMgr::index_t c = Col(col);
			for (TableMgr::index_t r = 0; table && c != TableMgr::npos && r < Rows(); ++r) {
				if (Get(r, c) == value) return r;
			}
			return TableMgr::npos;
		}

	private:
		static const std::string& Empty()
		{
			static const std::string empty;
			return empty;
		}
		AutoTable table;
	};

	inline bool HasTable(const std::string& name)
	{
		return !IsStar(name) && name.size() <= 8 && gamedata->Exists(ResRef(name), IE_2DA_CLASS_ID, true);
	}

	inline const FifthEditionRules& Rules()
	{
		return FifthEditionRules::Active();
	}

	/** LEVELUP_HP: rolled hit points with the simulation's dice (core->Roll), else none (the average). */
	inline FifthEditionRules::HitDieRoll HitDieRoll()
	{
		if (!Rules().levelUpHPRolled) return {};
		return [](int dice, int sides, int bonus) { return core->Roll(dice, sides, bonus); };
	}

	// 5eclass.2da field of a class (Rules5e.ClassValue)
	inline std::string ClassValue5e(const std::string& className, const char* column)
	{
		Table table("5eclass");
		if (!table || className.empty() || !table.HasRow(className)) return "*";
		return table.Get(className, column);
	}

	// GUICommon.GetClassRowName (id, "class"): clastext's first row of that CLASSID
	inline std::string ClassRowName(long classID)
	{
		Table clastext("clastext");
		const TableMgr::index_t row = clastext.Find("CLASSID", classID);
		return row == TableMgr::npos ? std::string() : clastext.RowName(row);
	}

	inline std::string RaceRowName(long raceID)
	{
		Table races("racetext");
		const TableMgr::index_t row = races.Find("ID", raceID);
		return row == TableMgr::npos ? std::string() : races.RowName(row);
	}

	// GUICommon.GetKitIndex
	inline int KitIndexOf(ieDword kit)
	{
		int index = 0;
		if ((kit & 0xc000) == 0x4000) index = int(kit & 0xfff);
		if (index == 0 && kit != 0x4000) {
			Table kitlist("kitlist");
			const TableMgr::index_t row = kitlist.Find("UNUSABLE", long(kit));
			index = row == TableMgr::npos ? 0 : int(row);
		}
		return index;
	}

	// GUICommon.IsMultiClassed (actor, 1)'s classes (by CLASS.IDS), in the class name's order
	inline std::vector<long> MultiClasses(long classID)
	{
		const std::string name = ClassRowName(classID);
		Table classes("classes");
		const long bits = classes.Int(name, "MULTI");
		if (!bits) return {};
		std::vector<std::string> names;
		size_t at = 0;
		while (at <= name.size()) {
			size_t bar = name.find('_', at);
			if (bar == std::string::npos) bar = name.size();
			names.push_back(name.substr(at, bar - at));
			at = bar + 1;
		}
		std::vector<long> out(3, 0);
		int count = 0;
		long mask = 1;
		for (TableMgr::index_t i = 1; i < classes.Rows(); ++i) {
			if (!(bits & mask)) {
				mask = 1L << i;
				continue;
			}
			const std::string current = ClassRowName(long(i));
			if (current == "*") break;
			for (size_t j = 0; j < names.size() && j < 3; ++j) {
				if (names[j] == current) out[j] = long(i);
			}
			++count;
			mask = 1L << i;
		}
		if (count < 2) return {};
		out.resize(size_t(std::min(count, 3)));
		return out;
	}

	// what a GUI step reads back from the actor (GemRB.GetPlayerStat (pc, stat, 1))
	inline long Base(const Actor& actor, unsigned int stat)
	{
		return long(actor.GetBase(stat));
	}

	// --- the GUI's commands, applied at once with the session's trust ----------------------

	class Steps {
	public:
		Steps(Game& game, Actor& actor)
			: game(game), actor(actor) {}

		int Apply(Command cmd)
		{
			cmd.seat = game.GetCommandQueue().hostSeat;
			cmd.tick = game.RealTime;
			if (cmd.actors.empty()) cmd.actors.push_back(actor.GetGlobalID());
			int value = 0;
			ApplyCommand(game, cmd, &value);
			return value;
		}
		Command Make(CommandVerb verb, int32_t a = 0, int32_t b = 0, int32_t c = 0, int32_t d = 0) const
		{
			Command cmd(verb);
			cmd.actors.push_back(actor.GetGlobalID());
			cmd.ints[0] = a;
			cmd.ints[1] = b;
			cmd.ints[2] = c;
			cmd.ints[3] = d;
			return cmd;
		}
		// GemRB.SetPlayerStat (pc, stat, value)
		void Stat(unsigned int stat, long value)
		{
			Apply(Make(CommandVerb::SetStat, int32_t(stat), int32_t(value), 0));
		}
		// GemRB.SetMemorizableSpellsCount (pc, value, type, level)
		void Slots(int type, int level, int value)
		{
			Apply(Make(CommandVerb::SetStat, int32_t(CommandDetail::MemorizableSlotsStat | unsigned(type) << 4 | unsigned(level)), value, 1));
		}
		// GemRB.LearnSpell (pc, ref, flags, booktype)
		int Learn(const ResRef& ref, int flags = 0, int bookType = -1)
		{
			Command cmd = Make(CommandVerb::LearnSpell, flags, bookType, -1);
			cmd.resref = ref;
			return Apply(std::move(cmd));
		}
		void Memorize(int type, int level, int index, int enabled)
		{
			Apply(Make(CommandVerb::MemorizeSpell, type, level, index, enabled));
		}
		void RemoveSpell(const ResRef& ref)
		{
			Command cmd = Make(CommandVerb::RemoveSpell);
			cmd.resref = ref;
			Apply(std::move(cmd));
		}
		void ApplySpell(const ResRef& ref)
		{
			Command cmd = Make(CommandVerb::ApplySpell);
			cmd.resref = ref;
			Apply(std::move(cmd));
		}
		// GemRB.ApplyEffect (pc, opcode, param1, param2) and GemRB.DispelEffect (pc, opcode, param2)
		void Effect(const char* opcode, int param1, int param2)
		{
			Command cmd = Make(CommandVerb::ApplyEffect, int32_t(EffectOp::Apply), param1, param2, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES);
			cmd.text = CommandDetail::MakeEffectText(opcode, ResRef(), ResRef(), ResRef());
			Apply(std::move(cmd));
		}
		void Dispel(const char* opcode, int param2)
		{
			Command cmd = Make(CommandVerb::ApplyEffect, int32_t(EffectOp::Dispel), 0, param2);
			cmd.text = opcode;
			Apply(std::move(cmd));
		}
		void Sound(const std::string& folder)
		{
			Command cmd = Make(CommandVerb::PlayerSetting, 1);
			cmd.text = folder;
			Apply(std::move(cmd));
		}
		void Execute(const std::string& action)
		{
			Command cmd(CommandVerb::Script);
			cmd.ints[0] = int32_t(ScriptOp::ExecuteString);
			cmd.target = actor.GetGlobalID();
			cmd.actors.push_back(actor.GetGlobalID());
			cmd.text = action;
			Apply(std::move(cmd));
		}
		// GemRB.ChangeItemFlag (pc, slot, flags, OP_OR)
		void ItemFlag(int slot, int flags)
		{
			Apply(Make(CommandVerb::InventoryItem, int32_t(core->QuerySlot(slot)), flags, int32_t(BitOp::OR), 0));
		}

		Game& game;
		Actor& actor;
	};

	// Spellbook.GetPriestSpellTable
	inline std::string PriestSpellTable(const std::string& name)
	{
		if (name == "MXSPLDRU" && !HasTable(name)) return "MXSPLPRS";
		return name;
	}

	// Spellbook.GetSpellLearningTable
	inline std::string SpellLearningTable(const std::string& table, const std::string& className)
	{
		const std::string known = ClassValue5e(className, "KNOWN");
		if (!IsStar(known) && HasTable(known)) return known;
		if (table == "MXSPLSOR" || table == "MXSPLSRC") return "SPLSRCKN";
		if (table == "MXSPLBRD") return "SPLBRDKN";
		if (table == "MXSPLSHM") return "SPLSHMKN";
		if (table == "MXSPLWIZ") return "SPLWIZKN";
		return table;
	}

	// Spellbook.GetClassFlag
	inline long ClassFlag(const std::string& table)
	{
		if (table == "MXSPLPRS" || table == "MXSPLPAL") return 0x4000;
		if (table == "MXSPLDRU" || table == "MXSPLRAN" || table == "MXSPLSHM") return 0x8000;
		return 0;
	}

	// the wizard spells GUICG7 offers (Spellbook.GetMageSpells): those it lets the player pick
	inline std::vector<ResRef> MageSpells(long kitMask, long alignment, int level)
	{
		Table aligns("aligns");
		const TableMgr::index_t v = aligns.Find(3, alignment);
		long usability = aligns.Int(v, 5);
		if (Rules().noOppositionSchools) kitMask &= ~0x3FC0L;
		usability |= kitMask;
		Table spells("spells");
		Table hidden("hidespl");
		long count = spells.Int("MAGE", std::to_string(level));
		if (hidden) count = 99;
		std::vector<ResRef> out;
		// 5espells.2da LEVEL and REMOVED (FifthEditionRules::ListedAtNameLevel): the 5e levels
		std::vector<ResRef> names;
		for (long i = 0; i < count; ++i) {
			const ResRef name(fmt::format("SPWI{}{:02d}", level, i + 1));
			if (FifthEditionRules::Active().ListedAtNameLevel(name)) names.push_back(name);
		}
		for (const ResRef& name : FifthEditionRules::Active().MovedTo(true, level)) names.push_back(name);
		for (const ResRef& name : names) {
			if (hidden && hidden.Int(name.c_str(), "IS_HIDDEN")) continue;
			const Spell* spell = gamedata->GetSpell(name, true);
			if (!spell) continue;
			const bool excluded = (usability & spell->ExclusionSchool) != 0;
			gamedata->FreeSpell(spell, name, false);
			if (!excluded) out.push_back(name);
		}
		return out;
	}

	// Spellbook.GetLearnablePriestSpells
	inline std::vector<ResRef> PriestSpells(long mask, long alignment, int level)
	{
		Table aligns("aligns");
		const TableMgr::index_t v = aligns.Find(3, alignment);
		const long usability = aligns.Int(v, 5);
		Table spells("spells");
		Table hidden("hidespl");
		long count = spells.Int("PRIEST", std::to_string(level));
		if (hidden) count = 99;
		std::vector<ResRef> out;
		std::vector<ResRef> names;
		for (long i = 0; i < count; ++i) {
			const ResRef name(fmt::format("SPPR{}{:02d}", level, i + 1));
			if (FifthEditionRules::Active().ListedAtNameLevel(name)) names.push_back(name);
		}
		for (const ResRef& name : FifthEditionRules::Active().MovedTo(false, level)) names.push_back(name);
		for (const ResRef& name : names) {
			if (hidden && hidden.Int(name.c_str(), "IS_HIDDEN")) continue;
			const Spell* spell = gamedata->GetSpell(name, true);
			if (!spell) continue;
			const bool skip = (mask & spell->PriestType) || (usability & spell->ExclusionSchool);
			gamedata->FreeSpell(spell, name, false);
			if (!skip) out.push_back(name);
		}
		return out;
	}

}
}

#endif
