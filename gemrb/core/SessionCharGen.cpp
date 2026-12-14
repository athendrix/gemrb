// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The chargen GUI's rules and effects in the core (SessionCharGen.h). Each part names the GUI
// script it follows (GUIScripts/bg2/GUICG*.py, CharGen6.py, CharGenEnd.py, Game.py and the shared
// LUCommon.py, LUSkillsSelection.py, LUProfsSelection.py, LUSpellSelection.py, Spellbook.py,
// GUICommon.py); the table lookups are the same, quirks included, so a character made here is
// the one single-player chargen makes for the same choices.

#include "SessionCharGen.h"

#include "ie_stats.h"

#include "Command.h"
#include "CommandVerbs.h"
#include "DisplayMessage.h"
#include "Effect.h"
#include "Game.h"
#include "GameData.h"
#include "Interface.h"
#include "Inventory.h"
#include "Item.h"
#include "Map.h"
#include "Rules5e.h"
#include "Spell.h"
#include "Spellbook.h"
#include "TableMgr.h"
#include "WorldMap.h"

#include "Scriptable/Actor.h"
#include "Strings/StringConversion.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <map>
#include <memory>
#include <set>

namespace GemRB {
namespace SessionCharGen {

	namespace {

		constexpr std::array<unsigned int, 6> AbilityStats { IE_STR, IE_DEX, IE_CON, IE_INT, IE_WIS, IE_CHR };
		constexpr unsigned int ProfsTableOffset = 8; // weapprof.2da: bg1's rows first
		constexpr int LUSkillsMax = 250;
		constexpr unsigned int CustomBio = 62016; // ieStrRef::BIO_START, one per party slot
		constexpr unsigned int DefaultBio = 33347;

		bool Fail(std::string* why, std::string text)
		{
			if (why) *why = std::move(text);
			return false;
		}

		// GemRB.Table.GetValue (..., GTV_INT): a number of any base, 0 when it is none
		long Num(const std::string& value)
		{
			long n = 0;
			valid_signednumber(value.c_str(), n);
			return n;
		}

		bool IsStar(const std::string& value)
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

		bool HasTable(const std::string& name)
		{
			return !IsStar(name) && name.size() <= 8 && gamedata->Exists(ResRef(name), IE_2DA_CLASS_ID, true);
		}

		const FifthEditionRules& Rules()
		{
			return FifthEditionRules::Active();
		}

		// 5eclass.2da field of a class (Rules5e.ClassValue)
		std::string ClassValue5e(const std::string& className, const char* column)
		{
			Table table("5eclass");
			if (!table || className.empty() || !table.HasRow(className)) return "*";
			return table.Get(className, column);
		}

		// GUICommon.GetClassRowName (id, "class"): clastext's first row of that CLASSID
		std::string ClassRowName(long classID)
		{
			Table clastext("clastext");
			const TableMgr::index_t row = clastext.Find("CLASSID", classID);
			return row == TableMgr::npos ? std::string() : clastext.RowName(row);
		}

		std::string RaceRowName(long raceID)
		{
			Table races("racetext");
			const TableMgr::index_t row = races.Find("ID", raceID);
			return row == TableMgr::npos ? std::string() : races.RowName(row);
		}

		// GUICommon.GetKitIndex
		int KitIndexOf(ieDword kit)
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
		std::vector<long> MultiClasses(long classID)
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
		long Base(const Actor& actor, unsigned int stat)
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

		// --- what a description implies ---------------------------------------------------------

		// the choices of a description as the chargen steps see them on the actor
		struct Character {
			long raceID = 0;
			std::string raceName; // GUICommon.GetRaceRowName
			long classID = 0;
			std::string className; // GUICommon.GetClassRowName (pc): by CLASS.IDS
			std::vector<long> multi; // the classes of a multiclass (IsMultiClassed)
			int kitIndex = 0; // kitlist row
			ieDword kitValue = 0; // IE_KIT
			int school = 0; // the MAGESCHOOL variable
			std::string kitName; // GUICommon.GetKitRowName (pc)
			ieDword xp = 0;
			std::array<int, 3> levels { 0, 0, 0 };
			int alignRow = -1; // aligns.2da
			bool sorcererKit = false;
		};

		// classes.2da MULTI != 0
		bool IsMultiRow(const std::string& classRow)
		{
			Table classes("classes");
			return classes.Int(classRow, "MULTI") != 0;
		}

		bool Derive(const Description& d, const Campaign& campaign, Character& c, std::string* why)
		{
			Table races("racetext");
			if (!races || !races.HasRow(d.race)) return Fail(why, "no such race");
			c.raceID = races.Int(d.race, "ID");
			c.raceName = RaceRowName(c.raceID);
			Table classes("classes");
			Table clastext("clastext");
			if (!classes || !classes.HasRow(d.classRow) || !clastext.HasRow(d.classRow)) return Fail(why, "no such class");
			c.classID = clastext.Int(d.classRow, "CLASSID");
			c.className = ClassRowName(c.classID);
			if (c.className.empty()) return Fail(why, "no such class");
			c.multi = MultiClasses(c.classID);

			// the mage school: GUICG2.OnLoad (any class of the race with clsrcreq 2: illusionists,
			// for gnomes), then GUICG22.KitPress for a class that has a kit window
			Table clsrcreq("clsrcreq");
			int school = 0;
			for (TableMgr::index_t i = 0; i < classes.Rows(); ++i) {
				if (clsrcreq.Int(classes.RowName(i), c.raceName) == 2) school = 5;
			}
			Table kitlist("kitlist");
			const bool multiRow = IsMultiRow(d.classRow);
			if (d.kit < 0 || (d.kit && (multiRow || !kitlist.HasRow(std::to_string(d.kit))))) return Fail(why, "no such kit");
			Table magesch("magesch");
			if (!multiRow) {
				// GUICG22.KitPress
				school = d.classRow == "MAGE" && d.kit ? d.kit - 21 : 0;
				if (d.classRow == "MAGE" && d.kit && (school <= 0 || TableMgr::index_t(school) >= magesch.Rows())) return Fail(why, "no such mage school");
			}
			c.school = school;
			c.kitIndex = d.kit;
			// GUICG2.SetClass, then GUICG22.NextPress
			if (multiRow) {
				c.kitValue = school && c.className.find("MAGE") != std::string::npos ? ieDword(magesch.Int(TableMgr::index_t(school), 3)) : 0;
			} else if (school && !d.kit) {
				c.kitValue = ieDword(magesch.Int(TableMgr::index_t(school), 3));
			} else if (d.kit) {
				c.kitValue = ieDword(kitlist.Int(std::to_string(d.kit), "KITIDS"));
			}
			// the stat holds the kit from now on: what GetKitIndex reads back
			c.kitIndex = KitIndexOf(c.kitValue);
			c.kitName = c.kitIndex ? kitlist.Get(TableMgr::index_t(c.kitIndex), "ROWNAME") : c.className;
			c.sorcererKit = c.className == "SORCERER" && c.kitIndex;

			// GUICG2.SetClass: the starting XP and the levels
			Table clskills("clskills");
			const std::string xpClass = d.classRow == "BARBARIAN" ? std::string("FIGHTER") : d.classRow;
			const bool tob = campaign.tob && gamedata->Exists(ResRef("worldm25"), IE_WMP_CLASS_ID, true);
			c.xp = ieDword(std::max<long>(0, clskills.Int(xpClass, tob ? "STARTXP2" : "STARTXP")));
			const std::vector<long> list = c.multi.empty() ? std::vector<long> { c.classID } : c.multi;
			Table xplevel("xplevel");
			const bool multi5e = Rules().multiclassTogether && c.multi.size() > 1;
			for (size_t i = 0; i < list.size(); ++i) {
				int level;
				if (multi5e) {
					const std::vector<int> xpTable = FifthEditionRules::LoadXPTable(ClassRowName(list[0]));
					level = Rules().MulticlassLevelForXP(xpTable, int(list.size()), int(c.xp));
				} else {
					// LUCommon.GetNextLevelFromExp (xp / classes): the first level whose next is more
					const std::string name = ClassRowName(list[i]);
					const TableMgr::index_t row = xplevel.Row(name);
					const TableMgr::index_t cols = xplevel.Cols();
					level = int(cols);
					for (TableMgr::index_t col = 1; col < cols; ++col) {
						if (double(c.xp) / double(list.size()) < double(xplevel.Int(row, col))) {
							level = int(col);
							break;
						}
					}
				}
				c.levels[i] = level;
			}
			Table aligns("aligns");
			const TableMgr::index_t alignRow = aligns.Find("VALUE", d.alignment);
			c.alignRow = alignRow == TableMgr::npos ? -1 : int(alignRow);
			return true;
		}

		// Spellbook.GetPriestSpellTable
		std::string PriestSpellTable(const std::string& name)
		{
			if (name == "MXSPLDRU" && !HasTable(name)) return "MXSPLPRS";
			return name;
		}

		// Spellbook.GetSpellLearningTable
		std::string SpellLearningTable(const std::string& table, const std::string& className)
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
		long ClassFlag(const std::string& table)
		{
			if (table == "MXSPLPRS" || table == "MXSPLPAL") return 0x4000;
			if (table == "MXSPLDRU" || table == "MXSPLRAN" || table == "MXSPLSHM") return 0x8000;
			return 0;
		}

		// the wizard spells GUICG7 offers (Spellbook.GetMageSpells): those it lets the player pick
		std::vector<ResRef> MageSpells(long kitMask, long alignment, int level)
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
			for (long i = 0; i < count; ++i) {
				const ResRef name(fmt::format("SPWI{}{:02d}", level, i + 1));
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
		std::vector<ResRef> PriestSpells(long mask, long alignment, int level)
		{
			Table aligns("aligns");
			const TableMgr::index_t v = aligns.Find(3, alignment);
			const long usability = aligns.Int(v, 5);
			Table spells("spells");
			Table hidden("hidespl");
			long count = spells.Int("PRIEST", std::to_string(level));
			if (hidden) count = 99;
			std::vector<ResRef> out;
			for (long i = 0; i < count; ++i) {
				const ResRef name(fmt::format("SPPR{}{:02d}", level, i + 1));
				if (hidden && hidden.Int(name.c_str(), "IS_HIDDEN")) continue;
				const Spell* spell = gamedata->GetSpell(name, true);
				if (!spell) continue;
				const bool skip = (mask & spell->PriestType) || (usability & spell->ExclusionSchool);
				gamedata->FreeSpell(spell, name, false);
				if (!skip) out.push_back(name);
			}
			return out;
		}

		// Spellbook.HasSorcererBook (pc) == 3 and PREPARED_PRIESTS (Spellbook.HasPreparedPriestBook)
		bool PreparedPriestBook(const std::string& className)
		{
			if (!Rules().preparedPriests) return false;
			Table clskills("clskills");
			const std::string book = clskills.Get(className, "BOOKTYPE");
			if (IsStar(book) || className.empty()) return false;
			long type = Num(book);
			if (Rules().classBookTypes) {
				const std::string value = ClassValue5e(className, "BOOKTYPE");
				if (!value.empty() && std::all_of(value.begin(), value.end(), [](char ch) { return std::isdigit(uint8_t(ch)); })) type = Num(value);
			}
			return (type & 2) && type == 3;
		}

		// the spell picks GUICG7 / CharGen6 give: for each spell level, how many and of what
		struct SpellPicks {
			std::array<int, 9> points {};
			std::array<std::vector<ResRef>, 9> offered;
			bool any = false;
		};

		// LUSpellSelection.OpenSpellsWindow in chargen (known spells: none, CharGen6 removed them)
		SpellPicks Picks(const std::string& table, const std::string& className, int level, long kitMask, bool priest, long priestMask, long alignment)
		{
			SpellPicks picks;
			Table memo(table);
			if (!memo || !memo.Int(std::to_string(level), "1")) return picks;
			Table learn(SpellLearningTable(table, className));
			for (int i = 0; i < 9; ++i) {
				const long previous = learn.Int("0", std::to_string(i + 1));
				long points = learn.Int(std::to_string(level), std::to_string(i + 1)) - previous;
				if (points <= 0) continue;
				// GetBonusSlots: specialists learn one more of each level
				if (kitMask != 0x4000) points += 1;
				picks.points[size_t(i)] = int(points);
				picks.offered[size_t(i)] = priest ? PriestSpells(priestMask, alignment, i + 1) : MageSpells(kitMask, alignment, i + 1);
				picks.any = true;
			}
			return picks;
		}

		// CharGen6/GUICG7: the wizard picks of a character (table, level, kit mask)
		SpellPicks WizardPicks(const Character& c, long alignment)
		{
			Table clskills("clskills");
			std::string table = clskills.Get(c.className, "MAGESPELL");
			if (IsStar(table)) return SpellPicks();
			long kitValue = 0x4000;
			if (c.kitIndex) {
				Table kitlist("kitlist");
				kitValue = kitlist.Int(kitlist.RowName(TableMgr::index_t(c.kitIndex)), "KITIDS");
				if (kitValue == -1) kitValue = 0x4000;
			}
			if (c.sorcererKit) table = "MXSPLDD";
			// GUICG7's level: the first class's, or the second's when the first is a caster (sic)
			int level = c.levels[0];
			if (c.multi.size() > 1 && !IsStar(clskills.Get(ClassRowName(c.multi[1]), "MAGESPELL"))) level = c.levels[1];
			return Picks(table, c.className, level, kitValue, false, 0, alignment);
		}

		struct PriestSetup {
			std::string table; // the slot table, "" for none
			long mask = 0;
			int level = 0;
			bool prepared = false;
		};

		// CharGen6's priest part
		PriestSetup PriestBook(const Character& c)
		{
			PriestSetup out;
			Table clskills("clskills");
			std::string table = clskills.Get(c.className, "CLERICSPELL");
			const std::string druid = clskills.Get(c.className, "DRUIDSPELL");
			if (IsStar(table) && IsStar(druid)) return out;
			long mask = ClassFlag(table);
			if (!IsStar(druid) && IsStar(table)) {
				mask = ClassFlag(druid);
				table = PriestSpellTable(druid);
			} else if (!IsStar(druid) && !IsStar(table)) {
				mask = 0;
			}
			if (IsStar(table)) return out;
			size_t index = 0;
			for (size_t i = 0; i < c.multi.size(); ++i) {
				const std::string name = ClassRowName(c.multi[i]);
				if (!IsStar(clskills.Get(name, "CLERICSPELL")) || !IsStar(clskills.Get(name, "DRUIDSPELL"))) {
					index = i;
					break;
				}
			}
			out.table = table;
			out.mask = mask;
			out.level = c.levels[index];
			out.prepared = PreparedPriestBook(c.className);
			return out;
		}

		// GUICG4.CalcLimits for one ability
		void CalcLimits(const std::string& raceName, const std::string& kitName, size_t ab, int& minimum, int& maximum, int& add)
		{
			Table abracerq("abracerq");
			Table abclasrq("abclasrq");
			Table abracead("abracead");
			Table abclsmod("abclsmod");
			minimum = 3;
			maximum = 18;
			const TableMgr::index_t race = abracerq.Row(raceName);
			long tmp = abracerq.Int(race, TableMgr::index_t(ab * 2));
			if (tmp > minimum) minimum = int(tmp);
			tmp = abracerq.Int(race, TableMgr::index_t(ab * 2 + 1));
			if (tmp > maximum) maximum = int(tmp);
			TableMgr::index_t kit = abclasrq.Row(kitName);
			if (kit == TableMgr::npos) kit = 9999999; // for broken mods / installs
			tmp = abclasrq.Int(kit, TableMgr::index_t(ab));
			if (tmp > minimum) minimum = int(tmp);
			add = int(abracead.Int(abracead.Row(raceName), TableMgr::index_t(ab)));
			minimum += add;
			maximum += add;
			if (abclsmod) {
				tmp = abclsmod.Int(kit, TableMgr::index_t(ab));
				maximum += int(tmp);
				add += int(tmp);
			}
			if (minimum < 1) minimum = 1;
			if (maximum > 25) maximum = 25;
		}

		// the thief skill allowance (LUSkillsSelection.GetAvailableSkillPoints in chargen)
		struct SkillAllowance {
			int points = 0;
			std::set<std::string> assignable; // skills.2da rows
		};

		SkillAllowance Skills(const Character& c)
		{
			SkillAllowance out;
			Table clskills("clskills");
			Table skills("skills");
			Table thiefscl("thiefscl");
			const std::vector<long> list = c.multi.empty() ? std::vector<long> { c.classID } : c.multi;
			std::string kitName = c.className;
			if (c.kitIndex && c.multi.size() < 2) kitName = c.kitName;
			bool hasColumn = false;
			for (TableMgr::index_t i = 0; i < thiefscl.ColNames(); ++i) {
				if (thiefscl.ColName(i) == kitName) hasColumn = true;
			}
			if (c.kitIndex && !hasColumn) kitName = c.className;
			int skillIndex = -1;
			for (size_t i = 0; i < list.size(); ++i) {
				const std::string name = list.size() > 1 ? ClassRowName(list[i]) : c.className;
				if (!IsStar(clskills.Get(name, "THIEFSKILL"))) {
					skillIndex = int(i);
					break;
				}
			}
			if (skillIndex < 0) return out; // rangers and bards: their skills are not chosen
			for (TableMgr::index_t i = 0; i < skills.Rows(); ++i) {
				if (thiefscl.Int(skills.RowName(i), kitName) != 0) out.assignable.insert(skills.RowName(i));
			}
			Table thiefskl("thiefskl");
			long points = thiefskl.Int(kitName, "START_POINTS");
			points += long(c.levels[size_t(skillIndex)] - 1) * thiefskl.Int(kitName, "LEVEL_POINTS");
			out.points = int(std::max<long>(0, points));
			// capped by what can be spent at all (250 per skill)
			const long total = long(skills.Rows()) * LUSkillsMax;
			if (out.points > total) out.points = int(total);
			return out;
		}

		// LUProfsSelection.SetupProfsWindow in chargen
		struct ProfAllowance {
			int points = 0;
			std::map<int, int> maximum; // weapprof row: stars
			std::map<int, int> base; // weapprof row: the stars a character starts with (rangers' 2WEAPON)
		};

		ProfAllowance Profs(const Character& c)
		{
			ProfAllowance out;
			Table profs("profs");
			const std::string className = c.className;
			const long rate = std::max<long>(1, profs.Int(className, "RATE"));
			long points = profs.Int(className, "FIRST_LEVEL");
			if (c.multi.size() > 1) {
				const long sum = long(c.levels[0] + c.levels[1] + c.levels[2]);
				points += sum / long(c.multi.size()) / rate;
			} else {
				points += long(c.levels[0]) / rate;
			}
			Table weapprof("weapprof");
			const std::string column = className == "SORCERER" ? std::string("MAGE") : className;
			TableMgr::index_t col;
			if (c.kitIndex && c.multi.size() < 2) {
				Table kitlist("kitlist");
				col = TableMgr::index_t(kitlist.Int(TableMgr::index_t(c.kitIndex), TableMgr::index_t(5)));
			} else {
				col = weapprof.Col(column);
			}
			const TableMgr::index_t twoWeapon = weapprof.Row("2WEAPON");
			bool ranger = false;
			size_t at = 0;
			while (at <= className.size()) {
				size_t bar = className.find('_', at);
				if (bar == std::string::npos) bar = className.size();
				ranger = ranger || className.substr(at, bar - at) == "RANGER";
				at = bar + 1;
			}
			long assignable = 0;
			for (TableMgr::index_t i = ProfsTableOffset; i < weapprof.Rows(); ++i) {
				const int current = i == twoWeapon && ranger ? 2 : 0;
				const long maxProf = weapprof.Int(i, col);
				const long name = weapprof.Int(i, TableMgr::index_t(1));
				// what ProfsLeftPress allows (the redraw hides the unnamed rows)
				int limit = int(std::min<long>(maxProf, 5));
				if (name > 0x1000000 || name < 0) limit = 0;
				out.maximum[int(i)] = std::max(limit, current);
				out.base[int(i)] = current;
				if (maxProf > current) assignable += maxProf - current;
			}
			out.points = int(std::min(points, assignable));
			return out;
		}

		bool ValidUtf8(const std::string& text, bool newlines)
		{
			for (size_t i = 0; i < text.size();) {
				const uint8_t ch = uint8_t(text[i]);
				if (ch < 0x80) {
					if ((ch < 0x20 && !(newlines && ch == '\n')) || ch == 0x7F) return false;
					++i;
					continue;
				}
				size_t length;
				uint32_t cp;
				if ((ch & 0xE0) == 0xC0) {
					length = 2;
					cp = ch & 0x1F;
				} else if ((ch & 0xF0) == 0xE0) {
					length = 3;
					cp = ch & 0x0F;
				} else if ((ch & 0xF8) == 0xF0) {
					length = 4;
					cp = ch & 0x07;
				} else {
					return false;
				}
				if (i + length > text.size()) return false;
				for (size_t j = 1; j < length; ++j) {
					const uint8_t next = uint8_t(text[i + j]);
					if ((next & 0xC0) != 0x80) return false;
					cp = (cp << 6) | (next & 0x3F);
				}
				// no overlong forms, surrogates or code points past Unicode; no C1 controls
				if ((length == 2 && cp < 0x80) || (length == 3 && cp < 0x800) || (length == 4 && cp < 0x10000) || cp > 0x10FFFF ||
				    (cp >= 0xD800 && cp <= 0xDFFF) || (cp >= 0x80 && cp < 0xA0)) {
					return false;
				}
				i += length;
			}
			return true;
		}

		bool ResourceName(const std::string& name, size_t max)
		{
			return name.size() <= max && std::all_of(name.begin(), name.end(), [](char ch) { return std::isalnum(uint8_t(ch)) || ch == '_' || ch == '-' || ch == '#'; });
		}

		bool ParseInt(const std::string& text, long min, long max, long& out)
		{
			if (text.empty() || text.size() > 11) return false;
			char* end = nullptr;
			const long value = std::strtol(text.c_str(), &end, 10);
			if (!end || *end != '\0' || value < min || value > max) return false;
			out = value;
			return true;
		}

		std::vector<std::string> Split(const std::string& text, char by)
		{
			std::vector<std::string> out;
			if (text.empty()) return out;
			size_t at = 0;
			while (at <= text.size()) {
				size_t next = text.find(by, at);
				if (next == std::string::npos) next = text.size();
				out.push_back(text.substr(at, next - at));
				at = next + 1;
			}
			return out;
		}

		// "101,203": spell level and number (SPWI101, SPPR203)
		bool ParseSpells(const std::string& text, const char* prefix, std::vector<ResRef>& out)
		{
			for (const std::string& part : Split(text, ',')) {
				long n = 0;
				if (!ParseInt(part, 101, 999, n) || n % 100 == 0) return false;
				out.emplace_back(fmt::format("{}{}", prefix, n));
				if (out.size() > MaxSpellsPerBook) return false;
			}
			return true;
		}

		std::string SpellNumbers(const std::vector<ResRef>& spells)
		{
			std::string out;
			for (const ResRef& ref : spells) {
				if (!out.empty()) out += ',';
				out += std::string(ref.c_str() + std::min<size_t>(4, ref.length()));
			}
			return out;
		}

		bool SpellRef(const ResRef& ref, const char* prefix)
		{
			const std::string name = ref.c_str();
			if (name.size() != 7) return false;
			std::string upper = name;
			std::transform(upper.begin(), upper.end(), upper.begin(), [](char ch) { return char(std::toupper(uint8_t(ch))); });
			return upper.compare(0, 4, prefix) == 0 && std::all_of(upper.begin() + 4, upper.end(), [](char ch) { return std::isdigit(uint8_t(ch)); });
		}

	}

	bool Description::operator==(const Description& o) const
	{
		return sex == o.sex && race == o.race && classRow == o.classRow && kit == o.kit && alignment == o.alignment && abilities == o.abilities &&
			strExtra == o.strExtra && hatedRace == o.hatedRace && skills == o.skills && profs == o.profs && wizardSpells == o.wizardSpells &&
			priestSpells == o.priestSpells && colors == o.colors && portraitLarge == o.portraitLarge && portraitSmall == o.portraitSmall &&
			sound == o.sound && name == o.name && bio == o.bio;
	}

	// --- the wire form ----------------------------------------------------------------------------

	std::string Encode(const Description& d)
	{
		std::string out = fmt::format("v={}\nsex={}\nrace={}\nclass={}\nkit={}\nalign={}\nab={},{},{},{},{},{}\nstrx={}\nhate={}\n", DescriptionVersion, d.sex, d.race,
					      d.classRow, d.kit, d.alignment, d.abilities[0], d.abilities[1], d.abilities[2], d.abilities[3], d.abilities[4], d.abilities[5],
					      d.strExtra, d.hatedRace);
		std::string list;
		for (const auto& skill : d.skills) {
			if (!list.empty()) list += ',';
			list += fmt::format("{}:{}", skill.first, skill.second);
		}
		out += "sk=" + list + "\n";
		list.clear();
		for (const auto& prof : d.profs) {
			if (!list.empty()) list += ',';
			list += fmt::format("{}:{}", prof.first, prof.second);
		}
		out += "pf=" + list + "\n";
		out += "ws=" + SpellNumbers(d.wizardSpells) + "\n";
		out += "ps=" + SpellNumbers(d.priestSpells) + "\n";
		out += fmt::format("col={},{},{},{},{},{},{}\n", d.colors[0], d.colors[1], d.colors[2], d.colors[3], d.colors[4], d.colors[5], d.colors[6]);
		out += fmt::format("pl={}\nps2={}\nsnd={}\nname={}\n", d.portraitLarge.c_str(), d.portraitSmall.c_str(), d.sound, d.name);
		// the biography comes last and runs to the end (it may hold newlines)
		out += "bio=" + d.bio;
		return out;
	}

	bool Decode(const std::string& text, Description& out, std::string* why)
	{
		out = Description();
		if (text.size() > MaxCharacterDescription) return Fail(why, "the description is too long");
		static const std::vector<std::string> keys { "v", "sex", "race", "class", "kit", "align", "ab", "strx", "hate", "sk", "pf", "ws", "ps", "col", "pl", "ps2", "snd", "name", "bio" };
		size_t at = 0;
		for (const std::string& key : keys) {
			if (text.compare(at, key.size() + 1, key + "=") != 0) return Fail(why, "expected " + key);
			at += key.size() + 1;
			std::string value;
			if (key == "bio") {
				value = text.substr(at);
				at = text.size();
			} else {
				const size_t end = text.find('\n', at);
				if (end == std::string::npos) return Fail(why, "truncated at " + key);
				value = text.substr(at, end - at);
				at = end + 1;
			}
			long n = 0;
			if (key == "v") {
				if (!ParseInt(value, DescriptionVersion, DescriptionVersion, n)) return Fail(why, "unknown description version");
			} else if (key == "sex") {
				if (!ParseInt(value, 1, 2, n)) return Fail(why, "bad sex");
				out.sex = int(n);
			} else if (key == "race" || key == "class") {
				if (value.empty() || !ResourceName(value, 32)) return Fail(why, "bad " + key);
				(key == "race" ? out.race : out.classRow) = value;
			} else if (key == "kit") {
				if (!ParseInt(value, 0, 1023, n)) return Fail(why, "bad kit");
				out.kit = int(n);
			} else if (key == "align") {
				if (!ParseInt(value, 0, 255, n)) return Fail(why, "bad alignment");
				out.alignment = int(n);
			} else if (key == "ab" || key == "col") {
				const std::vector<std::string> parts = Split(value, ',');
				if (parts.size() != (key == "ab" ? 6u : 7u)) return Fail(why, "bad " + key);
				for (size_t i = 0; i < parts.size(); ++i) {
					if (!ParseInt(parts[i], key == "ab" ? 1 : 0, key == "ab" ? 25 : 255, n)) return Fail(why, "bad " + key);
					if (key == "ab") {
						out.abilities[i] = int(n);
					} else {
						out.colors[i] = int(n);
					}
				}
			} else if (key == "strx") {
				if (!ParseInt(value, 0, 100, n)) return Fail(why, "bad exceptional strength");
				out.strExtra = int(n);
			} else if (key == "hate") {
				if (!ParseInt(value, 0, 255, n)) return Fail(why, "bad hated race");
				out.hatedRace = int(n);
			} else if (key == "sk") {
				for (const std::string& part : Split(value, ',')) {
					const size_t colon = part.find(':');
					if (colon == std::string::npos || colon == 0 || !ResourceName(part.substr(0, colon), 32) || !ParseInt(part.substr(colon + 1), 0, LUSkillsMax, n)) {
						return Fail(why, "bad skills");
					}
					out.skills.emplace_back(part.substr(0, colon), int(n));
					if (out.skills.size() > MaxSkills) return Fail(why, "too many skills");
				}
			} else if (key == "pf") {
				for (const std::string& part : Split(value, ',')) {
					const size_t colon = part.find(':');
					long row = 0;
					if (colon == std::string::npos || !ParseInt(part.substr(0, colon), 0, 255, row) || !ParseInt(part.substr(colon + 1), 0, 5, n)) {
						return Fail(why, "bad proficiencies");
					}
					out.profs.emplace_back(int(row), int(n));
					if (out.profs.size() > MaxProfs) return Fail(why, "too many proficiencies");
				}
			} else if (key == "ws") {
				if (!ParseSpells(value, "SPWI", out.wizardSpells)) return Fail(why, "bad wizard spells");
			} else if (key == "ps") {
				if (!ParseSpells(value, "SPPR", out.priestSpells)) return Fail(why, "bad priest spells");
			} else if (key == "pl" || key == "ps2") {
				if (!ResourceName(value, 8)) return Fail(why, "bad portrait");
				(key == "pl" ? out.portraitLarge : out.portraitSmall) = ResRef(value);
			} else if (key == "snd") {
				if (!ResourceName(value, MaxSound)) return Fail(why, "bad sound set");
				out.sound = value;
			} else if (key == "name") {
				if (value.empty() || value.size() > MaxName || !ValidUtf8(value, false)) return Fail(why, "bad name");
				out.name = value;
			} else if (key == "bio") {
				if (value.size() > MaxBio || !ValidUtf8(value, true)) return Fail(why, "bad biography");
				out.bio = value;
			}
		}
		return true;
	}

	// --- ability scores ---------------------------------------------------------------------------

	bool AbilityLimits(const std::string& race, const std::string& classRow, int kit, Limits& out, std::string* why)
	{
		Description d;
		d.race = race;
		d.classRow = classRow;
		d.kit = kit;
		d.alignment = 0;
		Character c;
		if (!Derive(d, Campaign(), c, why)) return false;
		for (size_t i = 0; i < 6; ++i) {
			CalcLimits(c.raceName, c.kitName, i, out.min[i], out.max[i], out.add[i]);
		}
		Table classes("classes");
		out.strExtra = classes.Int(c.className, "STREXTRA") != 0;
		return true;
	}

	Roll RollAbilities(const Limits& limits)
	{
		Roll roll;
		roll.strExtra = limits.strExtra ? core->Roll(1, 100, 0) : 0;
		int total = 0;
		int totMax = 108; // ensure the loop will complete
		// GUICG4's loops, bounded: limits no 3d6 roll can meet end with a clamped score instead of hanging the server
		for (int tries = 0; total < 75 && totMax >= 75 && tries < 10000; ++tries) {
			total = 0;
			totMax = 0;
			for (size_t i = 0; i < 6; ++i) {
				totMax += limits.max[i];
				int v = 0;
				if (limits.max[i] <= limits.min[i]) {
					v = limits.max[i];
				} else {
					for (int n = 0; (v < limits.min[i] || v > limits.max[i]) && n < 1000; ++n) {
						v = core->Roll(3, 6, limits.add[i]);
					}
					v = std::min(std::max(v, limits.min[i]), limits.max[i]);
				}
				roll.scores[i] = v;
				total += v;
			}
		}
		roll.total = total;
		return roll;
	}

	// --- validation -------------------------------------------------------------------------------

	bool Validate(const Description& d, const Campaign& campaign, const std::vector<Roll>& rolls, std::string* why)
	{
		Character c;
		if (!Derive(d, campaign, c, why)) return false;
		if (d.sex != 1 && d.sex != 2) return Fail(why, "bad sex");

		// GUICG2 / GUICG10: the class is one the race may take
		Table clsrcreq("clsrcreq");
		if (clsrcreq && clsrcreq.Int(d.classRow, c.raceName) == 0) return Fail(why, "the race cannot be of this class");
		// GUICG22: a kit of the class and race's kit table
		if (!IsMultiRow(d.classRow)) {
			Table kittable("kittable");
			const std::string name = kittable.Get(d.classRow, c.raceName);
			Table kits(IsStar(name) || name.size() > 8 ? std::string("*") : name);
			std::set<long> allowed;
			if (!kits) {
				allowed.insert(0);
			} else {
				for (TableMgr::index_t i = 0; i < kits.Rows(); ++i) {
					if (!IsStar(kits.Get(i, TableMgr::index_t(0)))) allowed.insert(kits.Int(i, TableMgr::index_t(0)));
				}
			}
			if (!allowed.count(d.kit)) return Fail(why, "the kit is not one of the class and race");
		}
		// GUICG3: alignmnt.2da by the kit's (or class's) row
		Table aligns("aligns");
		Table alignmnt("alignmnt");
		if (c.alignRow < 0) return Fail(why, "no such alignment");
		if (alignmnt && alignmnt.Int(c.kitName, aligns.Get(TableMgr::index_t(c.alignRow), TableMgr::index_t(4))) == 0) {
			return Fail(why, "the alignment is not allowed for the class");
		}

		// GUICG4: every score within the limits, the scores the redistribution of one of the
		// seat's rolls (the same total, the same exceptional strength)
		int total = 0;
		for (size_t i = 0; i < 6; ++i) {
			int minimum = 0;
			int maximum = 0;
			int add = 0;
			CalcLimits(c.raceName, c.kitName, i, minimum, maximum, add);
			if (d.abilities[i] < minimum || d.abilities[i] > std::max(minimum, maximum)) return Fail(why, fmt::format("ability {} out of its limits", i));
			total += d.abilities[i];
		}
		const bool rolled = std::any_of(rolls.begin(), rolls.end(), [&](const Roll& roll) { return roll.total == total && roll.strExtra == d.strExtra; });
		if (!rolled) return Fail(why, "the ability scores are not those of a roll");

		// GUICG15: a hated race of the class's table
		Table clskills("clskills");
		const std::string hateTable = clskills.Get(c.className, "HATERACE");
		if (!IsStar(hateTable)) {
			Table hate(hateTable.size() <= 8 ? hateTable : std::string());
			bool found = false;
			for (TableMgr::index_t i = 0; i < hate.Rows(); ++i) {
				found = found || hate.Int(i, TableMgr::index_t(1)) == d.hatedRace;
			}
			if (!found) return Fail(why, "not a hated race of the class");
		} else if (d.hatedRace) {
			return Fail(why, "the class has no hated race");
		}

		// GUICG6: every thief skill point spent, only on the kit's skills
		const SkillAllowance skills = Skills(c);
		Table skillTable("skills");
		std::set<std::string> seenSkills;
		int spent = 0;
		for (const auto& skill : d.skills) {
			if (!seenSkills.insert(skill.first).second || !skillTable.HasRow(skill.first) || skill.second < 0 || skill.second > 255) return Fail(why, "bad skill");
			if (skill.second && !skills.assignable.count(skill.first)) return Fail(why, "the kit cannot learn " + skill.first);
			spent += skill.second;
		}
		if (spent != skills.points) return Fail(why, fmt::format("{} skill points spent of {}", spent, skills.points));

		// GUICG9: every proficiency point spent, none above the class's or kit's limit
		const ProfAllowance profs = Profs(c);
		std::map<int, int> stars = profs.base;
		std::set<int> seenProfs;
		for (const auto& prof : d.profs) {
			if (!seenProfs.insert(prof.first).second || !profs.maximum.count(prof.first)) return Fail(why, "bad proficiency");
			stars[prof.first] = prof.second;
		}
		int profPoints = 0;
		for (const auto& entry : stars) {
			const auto baseAt = profs.base.find(entry.first);
			const auto maxAt = profs.maximum.find(entry.first);
			const int base = baseAt == profs.base.end() ? 0 : baseAt->second;
			const int maximum = maxAt == profs.maximum.end() ? base : maxAt->second;
			if (entry.second < base || entry.second > maximum) return Fail(why, "a proficiency out of its limits");
			profPoints += entry.second - base;
		}
		if (profPoints != profs.points) return Fail(why, fmt::format("{} proficiency points spent of {}", profPoints, profs.points));

		// GUICG7: the wizard spells of each level (all the picks, unless fewer are offered)
		const auto checkSpells = [why](const SpellPicks& picks, const std::vector<ResRef>& chosen, const char* prefix) {
			std::array<int, 9> counts {};
			std::set<ResRef> seen;
			for (const ResRef& ref : chosen) {
				if (!SpellRef(ref, prefix) || !seen.insert(ref).second) return Fail(why, "bad spell");
				const int level = ref.c_str()[4] - '1';
				if (level < 0 || level > 8) return Fail(why, "bad spell level");
				const auto& offered = picks.offered[size_t(level)];
				if (std::find(offered.begin(), offered.end(), ref) == offered.end()) return Fail(why, std::string("not a spell to choose: ") + ref.c_str());
				++counts[size_t(level)];
			}
			for (size_t i = 0; i < 9; ++i) {
				const int want = std::min<int>(picks.points[i], int(picks.offered[i].size()));
				if (counts[i] != want) return Fail(why, fmt::format("{} spells of level {} chosen of {}", counts[i], i + 1, want));
			}
			return true;
		};
		if (!checkSpells(WizardPicks(c, d.alignment), d.wizardSpells, "SPWI")) return false;
		const PriestSetup priest = PriestBook(c);
		if (priest.prepared) {
			const SpellPicks picks = Picks(priest.table, c.className, priest.level, 0x4000, true, priest.mask, d.alignment);
			if (!checkSpells(picks, d.priestSpells, "SPPR")) return false;
		} else if (!d.priestSpells.empty()) {
			return Fail(why, "priest spells are not chosen in this game");
		}

		// GUICG12, GUICG19: the game's portraits and sound sets only
		if (d.portraitLarge.IsEmpty() || d.portraitSmall.IsEmpty() || !gamedata->Exists(d.portraitLarge, IE_BMP_CLASS_ID, true) ||
		    !gamedata->Exists(d.portraitSmall, IE_BMP_CLASS_ID, true)) {
			return Fail(why, "no such portrait");
		}
		if (d.name.empty() || d.name.size() > MaxName || !ValidUtf8(d.name, false)) return Fail(why, "bad name");
		if (d.bio.size() > MaxBio || !ValidUtf8(d.bio, true)) return Fail(why, "bad biography");
		return true;
	}

	bool Complete(Description& d, const Campaign& campaign, std::string* why)
	{
		Character c;
		if (!Derive(d, campaign, c, why)) return false;
		Table clskills("clskills");
		const std::string hateTable = clskills.Get(c.className, "HATERACE");
		d.hatedRace = 0;
		if (!IsStar(hateTable)) {
			Table hate(hateTable);
			if (hate.Rows()) d.hatedRace = int(hate.Int(TableMgr::index_t(0), TableMgr::index_t(1)));
		}
		d.skills.clear();
		const SkillAllowance skills = Skills(c);
		int left = skills.points;
		for (const std::string& skill : skills.assignable) {
			if (left <= 0) break;
			const int n = std::min(left, 100);
			d.skills.emplace_back(skill, n);
			left -= n;
		}
		d.profs.clear();
		const ProfAllowance profs = Profs(c);
		int points = profs.points;
		for (const auto& entry : profs.maximum) {
			if (points <= 0) break;
			const auto baseAt = profs.base.find(entry.first);
			const int base = baseAt == profs.base.end() ? 0 : baseAt->second;
			const int n = std::min(points, entry.second - base);
			if (n <= 0) continue;
			d.profs.emplace_back(entry.first, base + n);
			points -= n;
		}
		const auto pick = [](const SpellPicks& picks, std::vector<ResRef>& out) {
			out.clear();
			for (size_t i = 0; i < 9; ++i) {
				const size_t want = size_t(std::max(0, std::min<int>(picks.points[i], int(picks.offered[i].size()))));
				out.insert(out.end(), picks.offered[i].begin(), picks.offered[i].begin() + std::ptrdiff_t(want));
			}
		};
		pick(WizardPicks(c, d.alignment), d.wizardSpells);
		d.priestSpells.clear();
		const PriestSetup priest = PriestBook(c);
		if (priest.prepared) pick(Picks(priest.table, c.className, priest.level, 0x4000, true, priest.mask, d.alignment), d.priestSpells);
		return true;
	}

	// --- making the character ---------------------------------------------------------------------

	namespace {

		// GUICommon.AddClassAbility
		void AddClassAbility(Steps& steps, std::string ab)
		{
			if (ab.empty() || ab == "****" || IsStar(ab)) return;
			if (ab.compare(0, 4, "SPIN") == 0) ab = "GA_" + ab;
			if (ab.size() <= 3 || ab.size() > 11) return;
			const ResRef ref(ab.substr(3));
			if (ab.compare(0, 3, "AP_") == 0) {
				steps.ApplySpell(ref);
			} else if (ab.compare(0, 3, "GA_") == 0) {
				// Spellbook.LearnSpell (pc, ref, IE_SPELL_TYPE_INNATE, 0, 1, LS_MEMO)
				if (!steps.actor.spellbook.KnowSpell(ref, IE_SPELL_TYPE_INNATE, 0)) {
					steps.Learn(ref, LS_MEMO, IE_SPELL_TYPE_INNATE);
				} else {
					for (unsigned int i = 0; i < steps.actor.spellbook.GetKnownSpellsCount(IE_SPELL_TYPE_INNATE, 0); ++i) {
						const Holder<CREKnownSpell> known = steps.actor.spellbook.GetKnownSpell(IE_SPELL_TYPE_INNATE, 0, i);
						if (known && known->SpellResRef == ref) {
							steps.Memorize(IE_SPELL_TYPE_INNATE, 0, int(i), LS_MEMO);
							break;
						}
					}
				}
			} // FS_ and FA_ only print a message
		}

		// GUICommon.AddClassAbilities (pc, table, level, levelDiff, align)
		void AddClassAbilities(Steps& steps, const std::string& name, int level, int levelDiff, int align = -1)
		{
			Table table(name);
			if (!table || level - levelDiff < 0) return;
			TableMgr::index_t iMin = 0;
			TableMgr::index_t iMax = table.Rows();
			if (align != -1) {
				iMin = TableMgr::index_t(align);
				iMax = iMin + 1;
			}
			const int jMin = level - levelDiff;
			const int jMax = std::min<int>(level, int(table.Cols()));
			for (TableMgr::index_t i = iMin; i < iMax; ++i) {
				for (int j = jMin; j < jMax; ++j) {
					AddClassAbility(steps, table.Get(i, TableMgr::index_t(j)));
				}
			}
		}

		// LUCommon.SetupSavingThrows
		void SetupSavingThrows(Steps& steps, const Character& c)
		{
			Actor& actor = steps.actor;
			std::array<long, 3> levels { long(Base(actor, IE_LEVEL)) - 1, long(Base(actor, IE_LEVEL2)) - 1, long(Base(actor, IE_LEVEL3)) - 1 };
			const std::vector<long> list = c.multi.empty() ? std::vector<long> { long(Base(actor, IE_CLASS)) } : c.multi;
			// CommonTables.RaceData: racedata.2da (iwd2 has its racetext.2da only)
			Table races("racedata");
			if (!races) races = Table("racetext");
			const std::string raceSave = races.Get(c.raceName, "SAVE");
			Table raceTable(raceSave == "-1" || IsStar(raceSave) || raceSave.size() > 8 ? std::string() : raceSave);
			long con = 0;
			if (raceTable) {
				con = long(Base(actor, IE_CON)) - 1;
				if (con >= long(raceTable.Cols())) con = long(raceTable.Cols()) - 1;
			}
			Table classes("classes");
			Table clskills("clskills");
			std::vector<std::unique_ptr<Table>> saves;
			long bonus = 0;
			for (long cls : list) {
				const std::string row = ClassRowName(cls);
				const std::string name = classes.Get(row, "SAVE");
				saves.push_back(std::make_unique<Table>(ResRef(name.size() <= 8 ? name : std::string())));
				bonus += clskills.Int(row, "SAVEBONUS");
			}
			if (saves.empty()) return;
			const long maxLevel = long(saves[0]->Cols()) - 1;
			for (long& level : levels) {
				level = std::min(level, maxLevel);
			}
			// (sic) the first row starts from the third save stat, the others from the last class's
			size_t i = levels.size() - 1;
			for (unsigned int row = 0; row < 5; ++row) {
				long current = Base(actor, unsigned(IE_SAVEVSDEATH + i));
				for (i = 0; i < list.size(); ++i) {
					const long tmp = saves[i]->Int(TableMgr::index_t(row), TableMgr::index_t(levels[i]));
					if (tmp && (tmp < current || i == 0)) current = tmp;
				}
				i = list.size() - 1;
				if (raceTable) current -= raceTable.Int(TableMgr::index_t(row), TableMgr::index_t(con));
				current -= bonus;
				steps.Stat(IE_SAVEVSDEATH + row, current);
			}
		}

		// LUCommon.SetupThaco
		void SetupThaco(Steps& steps, const Character& c)
		{
			Actor& actor = steps.actor;
			std::array<long, 3> levels { long(Base(actor, IE_LEVEL)) - 1, long(Base(actor, IE_LEVEL2)) - 1, long(Base(actor, IE_LEVEL3)) - 1 };
			const std::vector<long> list = c.multi.empty() ? std::vector<long> { long(Base(actor, IE_CLASS)) } : c.multi;
			Table thac0("thac0");
			const long maxLevel = long(thac0.Cols()) - 1;
			for (long& level : levels) {
				level = std::min(level, maxLevel);
			}
			if (Rules().multiclassTogether && c.multi.size() > 1) {
				long characterLevel = 0;
				for (long level : levels) {
					if (level + 1 > 0) characterLevel += level + 1;
				}
				for (long& level : levels) {
					level = std::min(characterLevel, maxLevel + 1) - 1;
				}
			}
			long current = Base(actor, IE_TOHIT);
			bool better = false;
			for (size_t i = 0; i < list.size(); ++i) {
				const long tmp = thac0.Int(ClassRowName(list[i]), std::to_string(levels[i] + 1));
				if (tmp < current) {
					better = true;
					current = tmp;
				}
			}
			if (better) steps.Stat(IE_TOHIT, current);
		}

		// LUCommon.SetupLore
		void SetupLore(Steps& steps, const Character& c)
		{
			Actor& actor = steps.actor;
			const std::array<long, 3> levels { long(Base(actor, IE_LEVEL)), long(Base(actor, IE_LEVEL2)), long(Base(actor, IE_LEVEL3)) };
			const std::vector<long> list = c.multi.empty() ? std::vector<long> { long(Base(actor, IE_CLASS)) } : c.multi;
			Table lore("lore");
			long current = Base(actor, IE_LORE);
			for (size_t i = 0; i < list.size(); ++i) {
				std::string name = ClassRowName(list[i]);
				if (name == "SORCERER") {
					name = "MAGE";
				} else if (name == "MONK") {
					name = "CLERIC";
				}
				current += levels[i] * lore.Int(name, "RATE");
			}
			steps.Stat(IE_LORE, current);
		}

		// LUCommon.SetupHP (no level given: every level from 0)
		void SetupHP(Steps& steps, const Character& c)
		{
			Actor& actor = steps.actor;
			const std::array<long, 3> levels { long(Base(actor, IE_LEVEL)), long(Base(actor, IE_LEVEL2)), long(Base(actor, IE_LEVEL3)) };
			const std::vector<long> list = c.multi.empty() ? std::vector<long> { long(Base(actor, IE_CLASS)) } : c.multi;
			const size_t numClasses = list.size();
			Table kitlist("kitlist");
			Table classes("classes");
			std::string className;
			if (c.kitIndex && c.multi.size() < 2 && classes.HasRow(c.kitName)) className = c.kitName;
			Table conBonus("hpconbon");
			const long minRoll = conBonus.Int(TableMgr::index_t(Base(actor, IE_CON) - 1), TableMgr::index_t(2));
			const bool multi5e = Rules().multiclassTogether && c.multi.size() > 1;
			std::vector<std::vector<FifthEditionRules::HitDie>> tables5e;
			std::vector<std::pair<int, int>> ranges5e;
			const long oldHP = Base(actor, IE_MAXHITPOINTS);
			long currentHP = 0;
			const double divisor = double(numClasses);
			const Game* game = core->GetGame();
			const long difficulty = game ? long(game->ruleOptions.difficultyLevel) : long(core->GetDictionary().Get("Difficulty Level", 0));
			const bool rolling = difficulty >= 3 && !core->GetDictionary().Get("Maximum HP", 0);
			Table hpclass("hpclass");
			const TableMgr::index_t kitRow = kitlist.FindText("ROWNAME", c.kitName);
			for (size_t i = 0; i < numClasses; ++i) {
				if (c.kitIndex && kitlist.Int(kitRow, "CLASS") == list[i]) className = c.kitName;
				if (className.empty() || numClasses > 1) className = ClassRowName(list[i]);
				const std::string tableName = hpclass.Get(className, "TABLE");
				Table hp(tableName.size() <= 8 ? tableName : std::string());
				const long maxLevel = long(hp.Rows()) - 1;
				long low = 0;
				long high = levels[i];
				if (low >= high) continue;
				low = std::min(low, maxLevel);
				high = std::min(std::max(high, 0L), std::max(0L, maxLevel));
				if (multi5e) {
					std::vector<FifthEditionRules::HitDie> rows;
					for (long row = 0; row <= maxLevel; ++row) {
						rows.push_back({ int(hp.Int(TableMgr::index_t(row), TableMgr::index_t(0))), int(hp.Int(TableMgr::index_t(row), TableMgr::index_t(1))),
								 int(hp.Int(TableMgr::index_t(row), TableMgr::index_t(2))) });
					}
					tables5e.push_back(std::move(rows));
					ranges5e.emplace_back(int(low), int(high));
					continue;
				}
				for (long level = low; level < high; ++level) {
					const long sides = hp.Int(TableMgr::index_t(level), TableMgr::index_t(0));
					const long rolls = hp.Int(TableMgr::index_t(level), TableMgr::index_t(1));
					const long bonus = hp.Int(TableMgr::index_t(level), TableMgr::index_t(2));
					long added;
					if (rolls) {
						if (rolling && minRoll < sides) {
							long roll = core->Roll(int(rolls), int(sides), int(bonus));
							if (minRoll > 1 && roll - bonus < minRoll) roll = minRoll + bonus;
							added = long(double(roll) / divisor + 0.5);
						} else {
							added = long(double(rolls * sides + bonus) / divisor + 0.5);
						}
					} else {
						added = long(double(bonus) / divisor + 0.5);
					}
					if (added == 0) added = 1;
					currentHP += added;
				}
			}
			if (multi5e) {
				std::vector<FifthEditionRules::ClassLevelGain> gains;
				for (size_t i = 0; i < tables5e.size(); ++i) {
					gains.push_back({ &tables5e[i], ranges5e[i].first, ranges5e[i].second });
				}
				currentHP = FifthEditionRules::MulticlassHitPoints(gains);
			}
			steps.Stat(IE_MAXHITPOINTS, currentHP + oldHP);
			steps.Stat(IE_HITPOINTS, currentHP + long(actor.GetStat(IE_HITPOINTS)));
		}

		// GUICommon.ResolveClassAbilities
		void ResolveClassAbilities(Steps& steps, const Character& c)
		{
			Actor& actor = steps.actor;
			const std::array<int, 3> levels { int(Base(actor, IE_LEVEL)), int(Base(actor, IE_LEVEL2)), int(Base(actor, IE_LEVEL3)) };
			Table clskills("clskills");
			Table kitlist("kitlist");
			if (c.multi.size() > 1) {
				for (size_t i = 0; i < c.multi.size(); ++i) {
					const std::string table = clskills.Get(ClassRowName(c.multi[i]), "ABILITIES");
					if (HasTable(table)) AddClassAbilities(steps, table, levels[i], levels[i]);
				}
				return;
			}
			const std::string table = c.kitIndex ? kitlist.Get(std::to_string(c.kitIndex), "ABILITIES") : clskills.Get(c.className, "ABILITIES");
			if (HasTable(table)) AddClassAbilities(steps, table, levels[0], levels[0]);
		}

		// GemRB.GetSlots (pc, type, -1): the empty slots (indices of the slot table) of a type
		std::vector<int> EmptySlots(const Actor& actor, int type)
		{
			std::vector<int> out;
			for (int i = 0; i < int(core->SlotTypes); ++i) {
				const int id = core->QuerySlot(i);
				if ((core->QuerySlotType(id) & ieDword(type)) != ieDword(type)) continue;
				if (actor.inventory.GetSlotItem(ieDword(id))) continue;
				out.push_back(i);
			}
			return out;
		}

		// GemRB.CreateItem (pc, ref, slot, count, 0, 0) into a slot
		void CreateItem(Actor& actor, const ResRef& ref, int slot, int count)
		{
			const int id = core->QuerySlot(slot);
			if (id < 0) return;
			actor.inventory.SetSlotItemRes(ref, id, count, 0, 0);
			actor.inventory.EquipItem(ieDword(id));
			actor.ReinitQuickSlots();
		}

		// GemRB.GetSlotType (slot)["Type"]
		int SlotTypeOf(int slot)
		{
			int id = core->QuerySlot(slot);
			if (core->QuerySlotEffects(ieDword(slot)) == SLOT_EFFECT_ALIAS) id = slot;
			return int(core->QuerySlotType(ieDword(id)));
		}

		// CharGenEnd.GiveEquipment
		void GiveEquipment(Steps& steps, const Character& c)
		{
			Actor& actor = steps.actor;
			std::string column = c.kitIndex ? c.kitName : c.className;
			if (column == "SORCERER") column = "MAGE";
			Table equipment("25stweap");
			static const std::array<int, 20> realSlots { SLOT_ARMOUR, SLOT_SHIELD, SLOT_HELM, -1, SLOT_RING, SLOT_RING, SLOT_CLOAK, SLOT_BOOT, SLOT_AMULET, SLOT_GLOVE,
								     SLOT_BELT, SLOT_QUIVER, SLOT_QUIVER, SLOT_QUIVER, SLOT_ITEM, SLOT_ITEM, SLOT_ITEM, SLOT_WEAPON, SLOT_WEAPON, SLOT_WEAPON };
			ieDword exclusion = 0;
			for (TableMgr::index_t slot = 0; slot < equipment.Rows() && slot < realSlots.size(); ++slot) {
				std::string item = equipment.Get(equipment.RowName(slot), column);
				if (IsStar(item)) continue;
				if (item == "LEATH14") item = "LEAT14";
				std::vector<int> real = EmptySlots(actor, realSlots[slot]);
				if (realSlots[slot] == SLOT_WEAPON && !real.empty()) real.erase(real.begin());
				if (real.empty()) real = EmptySlots(actor, -1);
				if (real.empty()) continue;
				int count = 0;
				const size_t comma = item.find(',');
				if (comma != std::string::npos) {
					count = int(Num(item.substr(comma + 1)));
					item.resize(comma);
				}
				if (item.empty() || item.size() > 8) continue;
				const ResRef ref(item);
				if (actor.inventory.FindItem(ref, 0) != -1) continue;
				int target = real[0];
				int slotType = SlotTypeOf(target);
				const Item* itm = gamedata->GetItem(ref, true);
				if (!itm) continue;
				if (exclusion & itm->ItemExcl) {
					const std::vector<int> inventory = EmptySlots(actor, -1);
					target = inventory.empty() ? real[0] : inventory[0];
				} else {
					size_t i = 1;
					while (!core->CanUseItemType(slotType, itm, &actor, false, false) && i < real.size()) {
						target = real[i];
						slotType = SlotTypeOf(target);
						++i;
					}
				}
				exclusion |= itm->ItemExcl;
				gamedata->FreeItem(itm, ref, false);
				CreateItem(actor, ref, target, count);
				steps.ItemFlag(target, IE_INV_ITEM_IDENTIFIED);
			}
		}

		// Game.FixInnates
		void FixInnates(Steps& steps, const Character& c)
		{
			Actor& actor = steps.actor;
			if (!actor.spellbook.KnowSpell(ResRef("SPIN822"), IE_SPELL_TYPE_INNATE, 0)) steps.Learn(ResRef("SPIN822"), LS_MEMO);
			AddClassAbilities(steps, "abstart", 6, 6, c.alignRow);
			static const std::array<const char*, 4> oldSpells { "SPIN101", "SPIN102", "SPIN104", "SPIN105" };
			static const std::array<const char*, 4> newSpells { "SPIN200", "SPIN201", "SPIN202", "SPIN203" };
			for (size_t i = 0; i < oldSpells.size(); ++i) {
				const ResRef old(oldSpells[i]);
				if (!actor.spellbook.KnowSpell(old)) continue;
				steps.RemoveSpell(old);
				// Spellbook.LearnSpell (pc, new, IE_SPELL_TYPE_INNATE, 3, 2, LS_MEMO)
				const ResRef ref(newSpells[i]);
				if (!actor.spellbook.KnowSpell(ref, IE_SPELL_TYPE_INNATE, 3)) steps.Learn(ref, LS_MEMO, IE_SPELL_TYPE_INNATE);
				for (unsigned int k = 0; k < actor.spellbook.GetKnownSpellsCount(IE_SPELL_TYPE_INNATE, 3); ++k) {
					const Holder<CREKnownSpell> known = actor.spellbook.GetKnownSpell(IE_SPELL_TYPE_INNATE, 3, k);
					if (known && known->SpellResRef == ref) {
						steps.Memorize(IE_SPELL_TYPE_INNATE, 3, int(k), LS_MEMO);
						break;
					}
				}
			}
		}

		Character CharacterOf(const Actor& actor)
		{
			Character c;
			c.raceID = long(actor.GetBase(IE_RACE));
			c.raceName = RaceRowName(c.raceID);
			c.classID = long(actor.GetBase(IE_CLASS));
			c.className = ClassRowName(c.classID);
			c.multi = MultiClasses(c.classID);
			c.kitValue = actor.GetBase(IE_KIT);
			c.kitIndex = KitIndexOf(c.kitValue);
			Table kitlist("kitlist");
			c.kitName = c.kitIndex ? kitlist.Get(TableMgr::index_t(c.kitIndex), "ROWNAME") : c.className;
			c.levels = { int(actor.GetBase(IE_LEVEL)), int(actor.GetBase(IE_LEVEL2)), int(actor.GetBase(IE_LEVEL3)) };
			Table aligns("aligns");
			const TableMgr::index_t row = aligns.Find("VALUE", long(actor.GetBase(IE_ALIGNMENT)));
			c.alignRow = row == TableMgr::npos ? -1 : int(row);
			c.sorcererKit = c.className == "SORCERER" && c.kitIndex;
			return c;
		}

	}

	Actor* Create(Game& game, const Description& d, unsigned int slot, const Campaign& campaign, std::string* why)
	{
		Character c;
		if (!Derive(d, campaign, c, why)) return nullptr;
		if (slot < 1 || slot > 255 || game.FindPC(slot)) {
			Fail(why, "no free party slot");
			return nullptr;
		}
		// CharGen.py: CreatePlayer ("charbase", slot, 0, 11 (force bg2))
		if (gamedata->LoadCreature(ResRef(BaseCreature), slot, false, static_cast<CREVersion>(11)) < 0) {
			Fail(why, "no chargen base creature (charbase.cre)");
			return nullptr;
		}
		Actor* actor = game.FindPC(slot);
		if (!actor) {
			Fail(why, "the character did not join the party");
			return nullptr;
		}
		Steps steps(game, *actor);
		// GUICG1, GUICG8
		steps.Stat(IE_SEX, d.sex);
		steps.Stat(IE_RACE, c.raceID);
		// GUICG2.SetClass
		steps.Stat(IE_CLASS, c.classID);
		Table classes("classes");
		steps.Stat(IE_HITPOINTS, long(classes.Row(d.classRow)));
		steps.Stat(IE_XP, long(c.xp));
		steps.Stat(IE_LEVEL, c.levels[0]);
		const size_t classCount = std::max<size_t>(1, c.multi.size());
		for (size_t i = 1; i < classCount && i <= 2; ++i) {
			steps.Stat(unsigned(IE_LEVEL2 + i - 1), c.levels[i]);
		}
		// GUICG22.NextPress (and SetClass's school for a multiclass)
		steps.Stat(IE_KIT, long(c.kitValue));
		// GUICG3
		steps.Stat(IE_ALIGNMENT, d.alignment);
		// GUICG4.NextPress
		for (size_t i = 0; i < 6; ++i) {
			steps.Stat(AbilityStats[i], d.abilities[i]);
		}
		steps.Stat(IE_STREXTRA, d.strExtra);

		// CharGen6: skills nullified, no spells, the spell slots
		Table skills("skills");
		for (TableMgr::index_t i = 0; i < skills.Rows(); ++i) {
			steps.Stat(unsigned(skills.Int(i, "ID")), 0);
		}
		for (int type : { IE_SPELL_TYPE_WIZARD, IE_SPELL_TYPE_PRIEST }) {
			const int levels = type == IE_SPELL_TYPE_WIZARD ? 9 : 7;
			for (int level = 0; level < levels; ++level) {
				while (actor->spellbook.GetKnownSpellsCount(type, unsigned(level))) {
					const Holder<CREKnownSpell> known = actor->spellbook.GetKnownSpell(type, unsigned(level), actor->spellbook.GetKnownSpellsCount(type, unsigned(level)) - 1);
					if (!known) break;
					steps.Apply(steps.Make(CommandVerb::RemoveSpell, type, level, int(actor->spellbook.GetKnownSpellsCount(type, unsigned(level))) - 1, 1));
				}
				steps.Slots(type, level, 0);
			}
		}
		Table clskills("clskills");
		const auto setupSpellLevels = [&](std::string table, int type, int level) {
			table = PriestSpellTable(table);
			Table slots(table.size() <= 8 ? table : std::string());
			const bool school = (c.school && !Rules().noSpecialistSlot) || c.sorcererKit;
			for (TableMgr::index_t i = 0; i < slots.Cols(); ++i) {
				long value = slots.Int(std::to_string(level), std::to_string(i + 1));
				if (type == IE_SPELL_TYPE_WIZARD && school && value > 0) value += 1;
				steps.Slots(type, int(i), int(value));
			}
		};
		std::string wizardTable = clskills.Get(c.className, "MAGESPELL");
		if (c.sorcererKit) wizardTable = "MXSPLDD";
		if (!IsStar(wizardTable)) {
			size_t levelIndex = 0;
			for (size_t i = 0; i < c.multi.size(); ++i) {
				if (!IsStar(clskills.Get(ClassRowName(c.multi[i]), "MAGESPELL"))) {
					levelIndex = i;
					break;
				}
			}
			setupSpellLevels(wizardTable, IE_SPELL_TYPE_WIZARD, c.levels[levelIndex]);
		}
		const PriestSetup priest = PriestBook(c);
		if (!priest.table.empty()) {
			setupSpellLevels(priest.table, IE_SPELL_TYPE_PRIEST, priest.level);
			if (priest.prepared) {
				for (const ResRef& ref : d.priestSpells) {
					steps.Learn(ref);
				}
			} else {
				for (int level = 0; level < 8; ++level) {
					if (int(actor->spellbook.GetMemorizableSpellsCount(IE_SPELL_TYPE_PRIEST, unsigned(level), false)) <= 0) {
						// Spellbook.LearnPriestSpells (pc, level, mask)
						for (int i = 0; i < std::min(7, level); ++i) {
							for (const ResRef& ref : PriestSpells(priest.mask, d.alignment, i + 1)) {
								if (!actor->spellbook.KnowSpell(ref, IE_SPELL_TYPE_PRIEST, i)) steps.Learn(ref);
							}
						}
						break;
					}
				}
			}
		}
		// GUICG7 (LUSpellSelection.SpellsDonePress)
		for (const ResRef& ref : d.wizardSpells) {
			steps.Learn(ref);
		}
		// GUICG6 (LUSkillsSelection.SkillsSave)
		for (const auto& skill : d.skills) {
			if (skill.second > 0) steps.Stat(unsigned(skills.Int(skill.first, "ID")), skill.second);
		}
		// GUICG9 (LUProfsSelection.ProfsSave in chargen)
		{
			const ProfAllowance profs = Profs(c);
			std::map<int, int> stars = profs.base;
			for (const auto& prof : d.profs) {
				stars[prof.first] = prof.second;
			}
			Table weapprof("weapprof");
			for (TableMgr::index_t i = ProfsTableOffset; i < weapprof.Rows(); ++i) {
				const int profID = int(weapprof.Int(i, TableMgr::index_t(0)));
				const int value = stars.count(int(i)) ? stars[int(i)] : 0;
				steps.Dispel("Proficiency", profID);
				steps.Stat(unsigned(profID), value);
				if (value) steps.Effect("Proficiency", value, profID);
			}
		}
		// GUICG15
		if (!IsStar(clskills.Get(c.className, "HATERACE"))) steps.Stat(IE_HATEDRACE, d.hatedRace);
		// GUICG13 (the paper doll's colours)
		for (size_t i = 0; i < d.colors.size(); ++i) {
			steps.Stat(unsigned(IE_METAL_COLOR + i), d.colors[i]);
		}
		// GUICG19
		if (!d.sound.empty()) steps.Sound(d.sound);

		// CharGenEnd.OnLoad: BGCommon.SetReputation
		Table repstart("repstart");
		const long rep = repstart.Int(TableMgr::index_t(c.alignRow), TableMgr::index_t(0)) * 10;
		steps.Stat(IE_REPUTATION, rep);
		if (slot == 1) game.SetReputation(ieDword(rep));
		steps.Stat(IE_NUMBEROFATTACKS, 2);
		steps.Stat(IE_MAXHITPOINTS, 0);
		steps.Stat(IE_HITPOINTS, 0);
		SetupSavingThrows(steps, c);
		SetupThaco(steps, c);
		SetupLore(steps, c);
		SetupHP(steps, c);
		ResolveClassAbilities(steps, c);
		const bool oldgame = !campaign.tob;
		if (oldgame) AddClassAbilities(steps, "abstart", 6, 6, c.alignRow);
		// the starting gold
		Table gold("strtgold");
		std::string goldClass = c.className;
		long multiplier = gold.Int(goldClass, "MULTIPLIER");
		if (multiplier == 0) {
			if (goldClass == "MONK") {
				goldClass = "FIGHTER";
			} else if (goldClass == "SORCERER") {
				goldClass = "MAGE";
			}
			multiplier = gold.Int(goldClass, "MULTIPLIER");
		}
		const long baseGold = long(core->Roll(int(gold.Int(goldClass, "ROLLS")), int(gold.Int(goldClass, "SIDES")), int(gold.Int(goldClass, "MODIFIER")))) * multiplier;
		steps.Stat(IE_GOLD, baseGold);
		steps.Stat(IE_EA, 2);
		// CustomizeChar: the name, GemRB.FillPlayerInfo, the biography
		actor->SetName(StringFromUtf8(d.name.c_str()), 0);
		actor->SetMCFlag(MC_EXPORTABLE, BitOp::OR);
		actor->SetPortrait(d.portraitLarge, 1);
		actor->SetPortrait(d.portraitSmall, 2);
		actor->UpdateAnimationID(false);
		actor->SetOver(false);
		actor->InitButtons(actor->GetActiveClass(), true);
		if (slot == 1 && core->HasFeature(GFFlags::HAS_DPLAYER)) actor->SetScript(ResRef("DPLAYER3"), SCR_DEFAULT, false);
		ieStrRef bio = ieStrRef(DefaultBio);
		if (!d.bio.empty()) bio = core->UpdateString(ieStrRef(CustomBio + std::min(slot, 6u) - 1), StringFromUtf8(d.bio.c_str()));
		actor->StrRefs[Verbal(74)] = bio;

		// a Throne of Bhaal character made in a running game gets what the expansion gives at its start
		if (campaign.tob && game.Expansion >= 5) FixToBCharacter(game, *actor);
		return actor;
	}

	void FixToBCharacter(Game& game, Actor& pc)
	{
		Steps steps(game, pc);
		const Character c = CharacterOf(pc);
		GiveEquipment(steps, c);
		FixInnates(steps, c);
	}

	bool AddNewArea(const ResRef& name, std::string* why)
	{
		AutoTable newarea = gamedata->LoadTable(name);
		if (!newarea) return Fail(why, "2da not found!");
		WorldMap* wmap = core->GetWorldMap();
		if (!wmap) return Fail(why, "no worldmap loaded!");
		const TableMgr::index_t rows = newarea->GetRowCount();
		for (TableMgr::index_t i = 0; i < rows; ++i) {
			const ResRef area = newarea->QueryField(i, 0);
			const ieVariable script = newarea->QueryField(i, 1);
			int flags = newarea->QueryFieldSigned<int>(i, 2);
			int icon = newarea->QueryFieldSigned<int>(i, 3);
			int locx = newarea->QueryFieldSigned<int>(i, 4);
			int locy = newarea->QueryFieldSigned<int>(i, 5);
			int label = newarea->QueryFieldSigned<int>(i, 6);
			int areaName = newarea->QueryFieldSigned<int>(i, 7);
			ResRef ltab = newarea->QueryField(i, 8);
			EnumArray<WMPDirection, ieDword> links;
			links[WMPDirection::NORTH] = newarea->QueryFieldUnsigned<ieDword>(i, 9);
			links[WMPDirection::EAST] = newarea->QueryFieldUnsigned<ieDword>(i, 10);
			links[WMPDirection::SOUTH] = newarea->QueryFieldUnsigned<ieDword>(i, 11);
			links[WMPDirection::WEST] = newarea->QueryFieldUnsigned<ieDword>(i, 12);
			// the number of links in the 2da, we don't need it
			int linksto = newarea->QueryFieldSigned<int>(i, 13);

			unsigned int local = 0;
			int linkcnt = wmap->GetLinkCount();
			EnumArray<WMPDirection, ieDword> indices;
			for (WMPDirection dir : EnumIterator<WMPDirection>()) {
				indices[dir] = linkcnt;
				linkcnt += links[dir];
				local += links[dir];
			}
			unsigned int total = linksto + local;

			AutoTable newlinks = gamedata->LoadTable(ltab);
			if (!newlinks || total != newlinks->GetRowCount()) return Fail(why, "invalid links 2da!");

			WMPAreaEntry entry;
			entry.AreaName = area;
			entry.AreaResRef = area;
			entry.ScriptName = script;
			entry.SetAreaStatus(flags, BitOp::SET);
			entry.IconSeq = icon;
			entry.pos.x = locx;
			entry.pos.y = locy;
			entry.LocCaptionName = ieStrRef(label);
			entry.LocTooltipName = ieStrRef(areaName);
			entry.LoadScreenResRef.Reset();
			entry.AreaLinksIndex = std::move(indices);
			entry.AreaLinksCount = std::move(links);

			int newAreaIdx = wmap->GetEntryCount(); // once we add it in the next line
			wmap->AddAreaEntry(std::move(entry));
			for (unsigned int j = 0; j < total; j++) {
				const ResRef larea = newlinks->QueryField(j, 0);
				int lflags = newlinks->QueryFieldSigned<int>(j, 1);
				const ieVariable ename = newlinks->QueryField(j, 2);
				int distance = newlinks->QueryFieldSigned<int>(j, 3);
				int encprob = newlinks->QueryFieldSigned<int>(j, 4);
				ResRef enc[5];
				for (int k = 0; k < 5; k++) {
					enc[k] = newlinks->QueryField(i, 5 + k);
				}
				WMPDirection linktodir = EnumIndex<WMPDirection>(newlinks->QueryFieldUnsigned<under_t<WMPDirection>>(j, 10));

				size_t areaIndex;
				const WMPAreaEntry* oarea = wmap->GetArea(larea, areaIndex);
				if (!oarea || linktodir == WMPDirection::count) return Fail(why, "cannot establish area link!");
				WMPAreaLink link;
				link.DestEntryPoint = ename;
				link.DistanceScale = distance;
				link.DirectionFlags = lflags;
				link.EncounterChance = encprob;
				for (int k = 0; k < 5; k++) {
					if (IsStar(enc[k])) {
						link.EncounterAreaResRef[k].Reset();
					} else {
						link.EncounterAreaResRef[k] = enc[k];
					}
				}
				// first come the local links, then 'links to' this area
				// if the LINKTO_DIR column has a *, ignore it
				if (j < local && linktodir != WMPDirection::NONE) {
					link.AreaIndex = newAreaIdx;
					wmap->InsertAreaLink(areaIndex, linktodir, std::move(link));
				} else {
					link.AreaIndex = static_cast<ieDword>(areaIndex);
					wmap->AddAreaLink(std::move(link));
				}
			}
		}
		return true;
	}

	void EnterNewGame(Game& game, const Campaign& campaign)
	{
		// bg2's Game.GameExpansion, as EF_EXPANSION runs it when the new game is entered
		const ieDword version = game.Expansion;
		if (version < 3) game.SetReputation(100);
		const bool hasToB = gamedata->Exists(ResRef("worldm25"), IE_WMP_CLASS_ID, true);
		if (hasToB) {
			if (!campaign.tob) {
				// a Shadows of Amn game (PlayMode 0, oldgame 1): the expansion's areas
				if (version < 5 && version < 4) {
					game.SetExpansion(4);
					std::string why;
					if (!AddNewArea(ResRef("xnewarea"), &why)) Log(WARNING, "SessionCharGen", "xnewarea: {}", why);
				}
			} else if (version < 5) {
				game.SetExpansion(5);
				core->GlobalScript = ResRef("BALDUR25");
				core->WorldMapName[0] = ResRef("WORLDM25");
				for (const char* name : { "INTOB", "HADELLESIMEDREAM1", "HADELLESIMEDREAM2", "HADIMOENDREAM1", "HADSLAYERDREAM", "HADJONDREAM1", "HADJONDREAM2" }) {
					// GemRB.SetGlobal (name, "GLOBAL", 1)
					Command cmd(CommandVerb::SetVariable);
					cmd.seat = game.GetCommandQueue().hostSeat;
					cmd.tick = game.RealTime;
					cmd.text = fmt::format("GLOBAL:{}", name);
					cmd.ints[0] = 1;
					ApplyCommand(game, cmd);
				}
				// every chargen character ("none" scripting name) is a protagonist to the expansion
				for (int i = game.GetPartySize(false); i-- > 0;) {
					Actor* pc = game.GetPC(size_t(i), false);
					if (!pc || pc->GetScriptName() != ieVariable("none")) continue;
					FixToBCharacter(game, *pc);
					game.SelectActor(pc, true, SELECT_REPLACE);
				}
			}
		}
		// CharGenEnd.RunGame's postSetup: the weapon equipped, a sorcerer's spells charged
		for (int i = 0; i < game.GetPartySize(false); ++i) {
			Actor* pc = game.GetPC(size_t(i), false);
			if (pc) FinishCharacter(game, *pc, campaign);
		}
	}

	void FinishCharacter(Game& game, Actor& pc, const Campaign& campaign)
	{
		Steps steps(game, pc);
		steps.Execute("EquipWeapon()");
		Table clskills("clskills");
		const std::string className = ClassRowName(long(pc.GetBase(IE_CLASS)));
		const std::string book = clskills.Get(className, "BOOKTYPE");
		long type = IsStar(book) ? 0 : Num(book);
		if (Rules().classBookTypes) {
			const std::string value = ClassValue5e(className, "BOOKTYPE");
			if (!value.empty() && std::all_of(value.begin(), value.end(), [](char ch) { return std::isdigit(uint8_t(ch)); })) type = Num(value);
		}
		if ((type & 2) && campaign.tob) pc.spellbook.ChargeAllSpells();
	}

	// --- the client's side ------------------------------------------------------------------------

	bool Describe(const Actor& actor, const std::string& classRow, Description& d, std::string* why)
	{
		d = Description();
		d.sex = int(actor.GetBase(IE_SEX));
		d.race = RaceRowName(long(actor.GetBase(IE_RACE)));
		d.classRow = classRow;
		const Character c = CharacterOf(actor);
		d.kit = IsMultiRow(classRow) ? 0 : c.kitIndex;
		d.alignment = int(actor.GetBase(IE_ALIGNMENT));
		for (size_t i = 0; i < 6; ++i) {
			d.abilities[i] = int(actor.GetBase(AbilityStats[i]));
		}
		d.strExtra = int(actor.GetBase(IE_STREXTRA));
		d.hatedRace = int(actor.GetBase(IE_HATEDRACE));
		Table clskills("clskills");
		if (IsStar(clskills.Get(c.className, "HATERACE"))) d.hatedRace = 0;
		Table skills("skills");
		for (TableMgr::index_t i = 0; i < skills.Rows(); ++i) {
			const long value = Base(actor, unsigned(skills.Int(i, "ID")));
			if (value > 0) d.skills.emplace_back(skills.RowName(i), int(value));
		}
		Table weapprof("weapprof");
		for (TableMgr::index_t i = ProfsTableOffset; i < weapprof.Rows(); ++i) {
			const long value = Base(actor, unsigned(weapprof.Int(i, TableMgr::index_t(0)))) & 7;
			if (value > 0) d.profs.emplace_back(int(i), int(value));
		}
		for (unsigned int level = 0; level < 9; ++level) {
			for (unsigned int i = 0; i < actor.spellbook.GetKnownSpellsCount(IE_SPELL_TYPE_WIZARD, level); ++i) {
				const Holder<CREKnownSpell> known = actor.spellbook.GetKnownSpell(IE_SPELL_TYPE_WIZARD, level, i);
				if (known) d.wizardSpells.push_back(known->SpellResRef);
			}
		}
		if (PriestBook(c).prepared) {
			for (unsigned int level = 0; level < 7; ++level) {
				for (unsigned int i = 0; i < actor.spellbook.GetKnownSpellsCount(IE_SPELL_TYPE_PRIEST, level); ++i) {
					const Holder<CREKnownSpell> known = actor.spellbook.GetKnownSpell(IE_SPELL_TYPE_PRIEST, level, i);
					if (known) d.priestSpells.push_back(known->SpellResRef);
				}
			}
		}
		for (size_t i = 0; i < d.colors.size(); ++i) {
			d.colors[i] = int(actor.GetBase(unsigned(IE_METAL_COLOR + i)) & 0xFF);
		}
		const auto token = [](const char* name) {
			const auto& tokens = core->GetTokenDictionary();
			const auto it = tokens.find(ieVariable(name));
			return it == tokens.end() ? std::string() : MBStringFromString(it->second);
		};
		const std::string large = token("LargePortrait");
		const std::string small = token("SmallPortrait");
		if (large.size() > 8 || small.size() > 8) return Fail(why, "the portrait has a long name");
		d.portraitLarge = ResRef(large);
		d.portraitSmall = ResRef(small);
		if (actor.PCStats) d.sound = MBStringFromString(actor.PCStats->SoundFolder);
		d.name = token("CHARNAME");
		d.bio = token("BIO");
		if (d.bio.size() > MaxBio) {
			size_t keep = MaxBio;
			while (keep > 0 && (uint8_t(d.bio[keep]) & 0xC0) == 0x80) {
				--keep;
			}
			d.bio.resize(keep);
		}
		if (d.name.size() > MaxName) return Fail(why, "the name is too long");
		return true;
	}

}
}
