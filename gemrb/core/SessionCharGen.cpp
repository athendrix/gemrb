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

#include "ActorMgr.h"
#include "Command.h"
#include "CommandVerbs.h"
#include "DisplayMessage.h"
#include "Effect.h"
#include "EffectQueue.h"
#include "Game.h"
#include "GameData.h"
#include "Interface.h"
#include "Inventory.h"
#include "Item.h"
#include "Map.h"
#include "PluginMgr.h"
#include "Rules5e.h"
#include "SessionAssets.h"
#include "SessionRules.h"
#include "Spell.h"
#include "Spellbook.h"
#include "TableMgr.h"
#include "WorldMap.h"

#include "Scriptable/Actor.h"
#include "Streams/FileStream.h"
#include "Streams/MemoryStream.h"
#include "Strings/StringConversion.h"
#include "System/VFS.h"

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

		using namespace SessionRules;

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
			// 5e: the school is the Arcane Tradition chosen at level 3 (GUICG2 skips the gnome's illusionist)
			const bool schoolLater = Rules().WizardSchoolLater();
			if (schoolLater) school = 0;
			Table kitlist("kitlist");
			const bool multiRow = IsMultiRow(d.classRow);
			if (d.kit < 0 || (d.kit && (multiRow || !kitlist.HasRow(std::to_string(d.kit))))) return Fail(why, "no such kit");
			Table magesch("magesch");
			if (!multiRow) {
				// GUICG22.KitPress
				school = d.classRow == "MAGE" && d.kit ? d.kit - 21 : 0;
				if (d.classRow == "MAGE" && d.kit && (school <= 0 || TableMgr::index_t(school) >= magesch.Rows())) return Fail(why, "no such mage school");
				// GUICG22 offers no specialist (schools 1-8) when the school comes at level 3
				if (schoolLater && d.classRow == "MAGE" && school >= 1 && school <= 8) return Fail(why, "wizard schools are chosen at level 3");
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

			// GUICG2.SetClass: the levels of the starting XP, which in a session is none: a character
			// starts at level 1 and gets the campaign's experience when the game starts
			// (GrantStartExperience), to level up in the game one level at a time
			(void) campaign;
			c.xp = 0;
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
				// LUSpellSelection.Castable: only the spell levels the slot table gives at this level
				if (memo.Int(std::to_string(level), std::to_string(i + 1)) <= 0) continue;
				long points = learn.Int(std::to_string(level), std::to_string(i + 1));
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
			// 5ekit.2da: a kit's own slot table (the Warlock's Pact Magic)
			const std::string kitTable = Rules().KitSlotTable(ieDword(c.kitIndex));
			if (!kitTable.empty()) table = kitTable;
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
			sound == o.sound && name == o.name && bio == o.bio && importFrom == o.importFrom && background == o.background && converted == o.converted;
	}

	// --- the wire form ----------------------------------------------------------------------------

	std::string Encode(const Description& d)
	{
		std::string out = fmt::format("v={}\nimp={}\nsex={}\nrace={}\nclass={}\nkit={}\nalign={}\nab={},{},{},{},{},{}\nstrx={}\nhate={}\nbg={}\ncnv={}\n", DescriptionVersion, d.importFrom, d.sex,
					      d.race, d.classRow, d.kit, d.alignment, d.abilities[0], d.abilities[1], d.abilities[2], d.abilities[3], d.abilities[4],
					      d.abilities[5], d.strExtra, d.hatedRace, Chargen5e::EncodeChoice(d.background), d.converted ? 1 : 0);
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
		static const std::vector<std::string> keys { "v", "imp", "sex", "race", "class", "kit", "align", "ab", "strx", "hate", "bg", "cnv", "sk", "pf", "ws", "ps", "col", "pl", "ps2", "snd", "name", "bio" };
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
			} else if (key == "imp") {
				if (!value.empty() && !ValidImportName(value)) return Fail(why, "bad character file name");
				out.importFrom = value;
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
			} else if (key == "bg") {
				if (!Chargen5e::ParseChoice(value, out.background, why)) return false;
			} else if (key == "cnv") {
				if (!ParseInt(value, 0, 1, n)) return Fail(why, "bad conversion flag");
				out.converted = n != 0;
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

	bool ValidateIdentity(const Description& d, const Campaign& campaign, std::string* why)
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

		// GUICG4: every score within the limits (before the 5e background's increases, which come after it)
		for (size_t i = 0; i < 6; ++i) {
			int minimum = 0;
			int maximum = 0;
			int add = 0;
			CalcLimits(c.raceName, c.kitName, i, minimum, maximum, add);
			const int base = d.abilities[i] - d.background.increases[i];
			if (base < minimum || base > std::max(minimum, maximum)) return Fail(why, fmt::format("ability {} out of its limits", i));
		}
		Table classes("classes");
		if (d.strExtra && classes.Int(c.className, "STREXTRA") == 0) return Fail(why, "exceptional strength for a class without it");
		return true;
	}

	bool ValidateScores5e(const Description& d, const std::vector<Roll>& rolls, std::string* why)
	{
		const FifthEditionRules& rules = Rules();
		std::array<int, 6> base = d.abilities;
		if (!d.background.background.empty()) {
			const FifthEditionRules::Background* background = rules.GetBackground(d.background.background);
			if (!background) return Fail(why, "no such background");
			for (size_t i = 0; i < 6; ++i) {
				base[i] -= d.background.increases[i];
			}
			if (!Chargen5e::CheckBackgroundIncreases(*background, base, d.background.increases, rules.abilityCap, why)) return false;
		} else if (!rules.backgrounds.empty()) {
			return Fail(why, "a character needs a background");
		}
		switch (Chargen5e::Method(Clamp(rules.abilityScoreMethod, 0, 2))) {
			case Chargen5e::Method::PointBuy:
				if (d.strExtra) return Fail(why, "point buy gives no exceptional strength");
				return Chargen5e::CheckPointBuy(base, why);
			case Chargen5e::Method::StandardArray:
				if (d.strExtra) return Fail(why, "the standard array gives no exceptional strength");
				return Chargen5e::CheckStandardArray(base, why);
			case Chargen5e::Method::Rolled:
			default:
				{
					// GUICG4: a redistribution of one of the seat's rolls (the same total and exceptional strength)
					int total = 0;
					for (int score : base) {
						total += score;
					}
					const bool rolled = std::any_of(rolls.begin(), rolls.end(), [&](const Roll& roll) { return roll.total == total && roll.strExtra == d.strExtra; });
					if (!rolled) return Fail(why, "the ability scores are not those of a roll");
					return true;
				}
		}
	}

	bool ValidateImport5e(const Description& file, std::string* why)
	{
		if (file.recordFound < 0) return Fail(why, "this character's record is damaged: " + file.recordError);
		if (file.recordFound == 0) {
			return Fail(why, "this character was not made by this game's Pre-generate character, so its ability scores cannot be checked");
		}
		return Chargen5e::CheckRecord(file.record, Rules(), file.race, file.classRow, file.kit, file.abilities, file.strExtra, why);
	}

	bool Validate(const Description& d, const Campaign& campaign, const std::vector<Roll>& rolls, std::string* why, const std::map<std::string, std::vector<uint8_t>>* uploads,
		      const Conversion* conversion)
	{
		if (d.converted && d.importFrom.empty()) return Fail(why, "only an import is converted");
		if (!ValidateIdentity(d, campaign, why)) return false;
		Character c;
		if (!Derive(d, campaign, c, why)) return false;
		if (d.importFrom.empty()) {
			if (Rules().loaded) {
				if (!ValidateScores5e(d, rolls, why)) return false;
			} else {
				// GUICG4: the scores the redistribution of one of the seat's rolls (the same total, the
				// same exceptional strength)
				int total = 0;
				for (int score : d.abilities) {
					total += score;
				}
				const bool rolled = std::any_of(rolls.begin(), rolls.end(), [&](const Roll& roll) { return roll.total == total && roll.strExtra == d.strExtra; });
				if (!rolled) return Fail(why, "the ability scores are not those of a roll");
				if (!d.background.background.empty()) return Fail(why, "this game has no backgrounds");
			}
		} else {
			// an import: the identity of the file in the server's own characters folder, or of
			// the one the seat sent (SessionAssets)
			const std::vector<uint8_t>* sent = nullptr;
			if (uploads) {
				const auto same = [](const std::string& a, const std::string& b) {
					return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); });
				};
				for (const auto& upload : *uploads) {
					if (same(upload.first, d.importFrom)) sent = &upload.second;
				}
			}
			Description file;
			if (!ReadCharacterFile(d.importFrom, file, why, sent)) return false;
			if (d.converted) {
				// the server's own conversion of this file for the seat (ConvertImport): never the client's scores
				const auto lower = [](std::string text) {
					std::transform(text.begin(), text.end(), text.begin(), [](char ch) { return char(std::tolower(uint8_t(ch))); });
					return text;
				};
				if (!conversion || lower(conversion->importFrom) != lower(d.importFrom)) return Fail(why, "this character was not converted for you; import it again");
				const Description& c = conversion->identity;
				if (file.sex != d.sex || file.classRow != d.classRow || file.alignment != d.alignment || c.race != d.race || c.kit != d.kit) {
					return Fail(why, "not the converted character's sex, race, class, kit or alignment");
				}
				if (c.abilities != d.abilities || c.strExtra != d.strExtra) return Fail(why, "not the converted character's ability scores");
				if (!(c.background == d.background)) return Fail(why, "not the converted character's background");
			} else {
				if (file.sex != d.sex || file.race != d.race || file.classRow != d.classRow || file.kit != d.kit || file.alignment != d.alignment) {
					return Fail(why, "not the imported character's sex, race, class, kit or alignment");
				}
				if (file.abilities != d.abilities || file.strExtra != d.strExtra) return Fail(why, "not the imported character's ability scores");
				if (Rules().loaded && !ValidateImport5e(file, why)) return false;
				if (!(file.background == d.background)) return Fail(why, "not the imported character's background");
			}
		}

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
			// 5e multiclasses, and with 5erules.2da HIT_DICE every class: the 5e hit dice (the first level's maximum)
			const bool multi5e = (Rules().multiclassTogether && c.multi.size() > 1) || (Rules().hitDice && c.multi.size() < 2);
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
				currentHP = FifthEditionRules::MulticlassHitPoints(gains, HitDieRoll());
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


		// chargen's first steps on the base creature: GUICG1, GUICG8 (sex), race, GUICG2.SetClass
		// (class, experience, levels), GUICG22.NextPress (kit), GUICG3, GUICG4.NextPress
		void ApplyIdentity(Steps& steps, const Description& d, const Character& c)
		{
			steps.Stat(IE_SEX, d.sex);
			steps.Stat(IE_RACE, c.raceID);
			steps.Stat(IE_CLASS, c.classID);
			Table classes("classes");
			steps.Stat(IE_HITPOINTS, long(classes.Row(d.classRow)));
			steps.Stat(IE_XP, long(c.xp));
			steps.Stat(IE_LEVEL, c.levels[0]);
			const size_t classCount = std::max<size_t>(1, c.multi.size());
			for (size_t i = 1; i < classCount && i <= 2; ++i) {
				steps.Stat(unsigned(IE_LEVEL2 + i - 1), c.levels[i]);
			}
			// (and SetClass's school for a multiclass)
			steps.Stat(IE_KIT, long(c.kitValue));
			steps.Stat(IE_ALIGNMENT, d.alignment);
			for (size_t i = 0; i < 6; ++i) {
				steps.Stat(AbilityStats[i], d.abilities[i]);
			}
			steps.Stat(IE_STREXTRA, d.strExtra);
		}

		// CharGen.py's CreatePlayer ("charbase", slot | 0x8000, 0, 11): the slot's character replaced
		Actor* NewBase(Game& game, unsigned int slot, std::string* why)
		{
			const int index = game.FindPlayer(slot);
			if (index >= 0) {
				Actor* old = game.GetPC(size_t(index), false);
				if (old && old->GetCurrentArea()) old->GetCurrentArea()->RemoveActor(old);
				game.DelPC(unsigned(index), true);
			}
			if (gamedata->LoadCreature(ResRef(BaseCreature), slot, false, static_cast<CREVersion>(11)) < 0) {
				Fail(why, "no chargen base creature (charbase.cre)");
				return nullptr;
			}
			Actor* actor = game.FindPC(slot);
			if (!actor) Fail(why, "the character did not join the party");
			return actor;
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
		ApplyIdentity(steps, d, c);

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
			const bool school = ((c.school && !Rules().noSpecialistSlot) || c.sorcererKit) && Rules().KitSlotTable(ieDword(c.kitIndex)).empty();
			for (TableMgr::index_t i = 0; i < slots.Cols(); ++i) {
				long value = slots.Int(std::to_string(level), std::to_string(i + 1));
				if (type == IE_SPELL_TYPE_WIZARD && school && value > 0) value += 1;
				steps.Slots(type, int(i), int(value));
			}
		};
		std::string wizardTable = clskills.Get(c.className, "MAGESPELL");
		if (c.sorcererKit) wizardTable = "MXSPLDD";
		if (!Rules().KitSlotTable(ieDword(c.kitIndex)).empty()) wizardTable = Rules().KitSlotTable(ieDword(c.kitIndex));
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
		// the 5e background: its marker and origin feat (its increases are in the scores)
		if (!d.background.background.empty()) {
			if (const FifthEditionRules::Background* background = Rules().GetBackground(d.background.background)) Chargen5e::ApplyBackground(*actor, *background);
		}
		// an import converted to this game's rules says so on its record and in the lobby
		if (d.converted) MarkConverted(*actor);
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

	bool GameExpansion(Game& game)
	{
		const ieDword version = game.Expansion;
		if (version < 3) game.SetReputation(100);
		if (!gamedata->Exists(ResRef("worldm25"), IE_WMP_CLASS_ID, true)) return false;
		// EET's Baldur's Gate and Siege of Dragonspear are no old SoA games (bg2 Game.GameExpansion)
		if (game.CurrentCampaign == ResRef("BG1") || game.CurrentCampaign == ResRef("SOD")) return false;
		auto& vars = core->GetDictionary();
		if (version < 5 && vars.Get("PlayMode", 0) == 0 && vars.Get("oldgame", 0)) {
			// old single-player SoA: upgraded to SoA with ToB's areas
			game.SetExpansion(4);
			if (game.Expansion == version) return false;
			std::string why;
			if (!AddNewArea(ResRef("xnewarea"), &why)) Log(WARNING, "SessionCharGen", "xnewarea: {}", why);
			return true;
		}
		game.SetExpansion(5);
		if (game.Expansion == version) return false;
		if (core->SelectedCampaign().IsEmpty()) {
			// GemRB.SetMasterScript ("BALDUR25", "WORLDM25"); EET's MoveToCampaign has set the campaign's
			core->GlobalScript = ResRef("BALDUR25");
			core->WorldMapName[0] = ResRef("WORLDM25");
			core->UpdateMasterScript();
		}
		const ieDword host = game.GetCommandQueue().hostSeat;
		for (const char* name : { "INTOB", "HADELLESIMEDREAM1", "HADELLESIMEDREAM2", "HADIMOENDREAM1", "HADSLAYERDREAM", "HADJONDREAM1", "HADJONDREAM2" }) {
			Command cmd(CommandVerb::SetVariable);
			cmd.seat = host;
			cmd.tick = game.RealTime;
			cmd.text = fmt::format("GLOBAL:{}", name);
			cmd.ints[0] = 1;
			ApplyCommand(game, cmd);
		}
		Table pdialog("pdialog");
		Table clskills("clskills");
		for (int i = game.GetPartySize(false); i-- > 0;) {
			Actor* pc = game.GetPC(size_t(i), false);
			if (!pc) continue;
			Steps steps(game, *pc);
			std::string name = pc->GetScriptName().c_str();
			std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return char(std::toupper(ch)); });
			if (name != "NONE") {
				// a joinable NPC: ToB's override script and dialogue
				if (pdialog && pdialog.HasRow(name)) {
					const std::string script = pdialog.Get(name, "25OVERRIDE_SCRIPT_FILE");
					const std::string dialog = pdialog.Get(name, "25JOIN_DIALOG_FILE");
					if (!IsStar(script) && script.size() <= 8) pc->SetScript(ResRef(script), SCR_OVERRIDE);
					if (!IsStar(dialog) && dialog.size() <= 8) pc->SetDialog(ResRef(dialog));
				}
				if (name == "YOSHIMO" || name == "IMOEN") {
					// Game.RemoveYoshimo/RemoveImoen: they give their gear to the party, then leave (each
					// action goes in front: the order is the GUI's, reversed when they run)
					steps.Execute("ApplySpellRES(\"destself\",myself)");
					steps.Execute("GivePartyAllEquipment()");
				} else if (name == "EDWIN") {
					steps.ApplySpell(ResRef("SPIN661"));
				} else if (name == "ANOMEN" && pc->GetBase(IE_ALIGNMENT) == 0x12) {
					steps.ApplySpell(ResRef("SPIN678"));
				}
				continue;
			}
			// Game.FixProtagonist for a character coming from SoA (oldgame)
			const Character c = CharacterOf(*pc);
			const long xp = long(pc->GetBase(IE_XP));
			const std::string className = c.className == "BARBARIAN" ? "FIGHTER" : c.className;
			const long xp2 = clskills && clskills.HasRow(className) ? clskills.Int(className, "STARTXP2") : 0;
			std::vector<int> slots = EmptySlots(*pc, -1);
			if (!slots.empty()) {
				CreateItem(*pc, ResRef("AMUL27"), slots[0], 1);
				steps.ItemFlag(slots[0], IE_INV_ITEM_IDENTIFIED);
			}
			if (xp <= xp2) {
				steps.Stat(IE_XP, xp2);
				Command given(CommandVerb::SetVariable);
				given.seat = host;
				given.tick = game.RealTime;
				given.text = "GLOBAL:XPGIVEN";
				given.ints[0] = int32_t(xp2 - xp);
				ApplyCommand(game, given);
				slots = EmptySlots(*pc, -1);
				if (!slots.empty()) {
					CreateItem(*pc, ResRef("BAG19"), slots[0], 1);
					steps.ItemFlag(slots[0], IE_INV_ITEM_IDENTIFIED);
				}
			}
			FixInnates(steps, c);
			game.SelectActor(pc, true, SELECT_REPLACE);
		}
		return true;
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
		if (hasToB && !campaign.bg1) {
			if (!campaign.tob) {
				// a Shadows of Amn game (PlayMode 0, oldgame 1): the expansion's areas
				if (version < 5 && version < 4) {
					game.SetExpansion(4);
					std::string why;
					if (!AddNewArea(ResRef("xnewarea"), &why)) Log(WARNING, "SessionCharGen", "xnewarea: {}", why);
				}
			} else if (version < 5) {
				game.SetExpansion(5);
				if (core->SelectedCampaign().IsEmpty()) {
					// EET's TOB row has set its own world map (WORLDMAP, which holds ToB's areas)
					core->GlobalScript = ResRef("BALDUR25");
					core->WorldMapName[0] = ResRef("WORLDM25");
				}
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
		// CharGenEnd.RunGame's postSetup: the weapon equipped, a sorcerer's spells charged; and the
		// campaign's experience for every character the seats made (level-ups in the game)
		for (int i = 0; i < game.GetPartySize(false); ++i) {
			Actor* pc = game.GetPC(size_t(i), false);
			if (!pc) continue;
			FinishCharacter(game, *pc, campaign);
			if (pc->GetScriptName() == ieVariable("none")) GrantStartExperience(game, *pc, campaign);
		}
	}

	ieDword StartExperience(const Actor& pc, const Campaign& campaign)
	{
		// GUICG2.SetClass's starting XP (clskills STARTXP, STARTXP2 for Throne of Bhaal), by the
		// class row of the character's class (a barbarian is a fighter by its class)
		if (campaign.bg1) {
			// Baldur's Gate starts at the campaign's START_XP (BG:EE's STARTARE, EET's BGSTARTA: none)
			AutoTable start = gamedata->LoadTable("startare", true);
			const TableMgr::index_t row = start ? start->GetRowIndex("START_XP") : TableMgr::npos;
			if (row == TableMgr::npos) return 0;
			return ieDword(std::max(0, start->QueryFieldSigned<int>(row, 0)));
		}
		Table clskills("clskills");
		const std::string className = ClassRowName(long(pc.GetBase(IE_CLASS)));
		if (className.empty() || !clskills.HasRow(className)) return 0;
		const bool tob = campaign.tob && gamedata->Exists(ResRef("worldm25"), IE_WMP_CLASS_ID, true);
		return ieDword(std::max<long>(0, clskills.Int(className, tob ? "STARTXP2" : "STARTXP")));
	}

	void GrantStartExperience(Game& game, Actor& pc, const Campaign& campaign)
	{
		const ieDword xp = StartExperience(pc, campaign);
		if (pc.GetBase(IE_XP) >= xp) return;
		Steps steps(game, pc);
		steps.Stat(IE_XP, long(xp));
	}

	void FinishCharacter(Game& game, Actor& pc, const Campaign& campaign)
	{
		Steps steps(game, pc);
		// what the EquipWeapon action does (CharGenEnd.py); EET's action.ids has no EquipWeapon
		pc.inventory.EquipBestWeapon(EQUIP_MELEE | EQUIP_RANGED);
		Table clskills("clskills");
		const std::string className = ClassRowName(long(pc.GetBase(IE_CLASS)));
		const std::string book = clskills.Get(className, "BOOKTYPE");
		long type = IsStar(book) ? 0 : Num(book);
		if (Rules().classBookTypes) {
			const std::string value = ClassValue5e(className, "BOOKTYPE");
			if (!value.empty() && std::all_of(value.begin(), value.end(), [](char ch) { return std::isdigit(uint8_t(ch)); })) type = Num(value);
		}
		if ((type & 2) && campaign.tob) pc.spellbook.ChargeAllSpells();
		// 5e free preparation (rules-spec 6.3): the hotlist starts with the first spells the book has, so the new
		// character casts at once (bg2 CharGenEnd.py's postSetup: Prepare5e.FillHotlist)
		pc.spellbook.FillHotlist(IE_SPELL_TYPE_WIZARD);
		pc.spellbook.FillHotlist(IE_SPELL_TYPE_PRIEST);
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
		if (actor.PCStats) d.sound = MBStringFromString(actor.GetSoundFolder(0, ResRef()));
		d.name = token("CHARNAME");
		d.bio = token("BIO");
		if (!Chargen5e::ParseChoice(token("Background5e"), d.background, why)) return false;
		if (d.bio.size() > MaxBio) {
			size_t keep = MaxBio;
			while (keep > 0 && (uint8_t(d.bio[keep]) & 0xC0) == 0x80) {
				--keep;
			}
			d.bio.resize(keep);
		}
		if (d.name.size() > MaxName) return Fail(why, "the name is too long");
		// ImportFile.py in a session: the imported file
		d.importFrom = token("ValhallaImport");
		if (!d.importFrom.empty() && !ValidImportName(d.importFrom)) return Fail(why, "bad character file name");
		d.converted = !d.importFrom.empty() && token("ValhallaConverted") == "1";
		return true;
	}


	// --- importing a character --------------------------------------------------------------------

	bool ValidImportName(const std::string& name)
	{
		return !name.empty() && name.size() <= MaxImportName && ResourceName(name, MaxImportName);
	}

	namespace {

		std::string Lower(std::string text)
		{
			std::transform(text.begin(), text.end(), text.begin(), [](char ch) { return char(std::tolower(uint8_t(ch))); });
			return text;
		}

		// the game folder's characters/*.chr whose names a session takes: stem -> file name
		// (the smallest of names that differ in case only, so every machine picks the same)
		// the game's characters folder (a session's: the ROM's, which the server reads too), and with `profile` the
		// user profile's too, where the EEs export (Interface::WriteCharacter; single player only): lowercase stem ->
		// {file name, its folder}
		std::map<std::string, std::pair<std::string, path_t>> CharacterFolder(bool profile = false)
		{
			std::map<std::string, std::pair<std::string, path_t>> out;
			std::vector<path_t> dirs { PathJoin(core->config.GamePath, core->config.GameCharactersPath) };
			if (profile) dirs.push_back(PathJoin(UserProfilePath(), core->config.GameProfile, core->config.GameCharactersPath));
			for (const path_t& dir : dirs) {
				DirectoryIterator it(dir);
				it.SetFlags(DirectoryIterator::Files, true);
				if (!it) continue;
				do {
					const std::string file = it.GetName();
					if (file.size() < 5 || file[0] == '.' || Lower(file.substr(file.size() - 4)) != ".chr") continue;
					const std::string stem = file.substr(0, file.size() - 4);
					// (an upload's name is never a file of the folder: ReadCharacterFile reads the upload)
					if (!ValidImportName(stem) || SessionAssets::IsCharacterFileName(stem)) continue;
					auto at = out.find(Lower(stem));
					if (at == out.end()) {
						out.emplace(Lower(stem), std::make_pair(file, dir));
					} else if (at->second.second == dir && file < at->second.first) {
						at->second.first = file;
					}
				} while (++it);
			}
			return out;
		}

		bool PortraitExists(const ResRef& ref)
		{
			return !ref.IsEmpty() && gamedata->Exists(ref, IE_BMP_CLASS_ID, true);
		}

	}

	std::vector<std::string> CharacterFiles()
	{
		std::vector<std::string> out;
		for (const auto& entry : CharacterFolder()) {
			out.push_back(entry.second.first.substr(0, entry.second.first.size() - 4));
		}
		std::sort(out.begin(), out.end());
		return out;
	}

	bool ReadCharacterFile(const std::string& name, Description& d, std::string* why, const std::vector<uint8_t>* uploaded, bool profile)
	{
		d = Description();
		if (!ValidImportName(name)) return Fail(why, "bad character file name");
		std::vector<uint8_t> bytes;
		if (SessionAssets::IsCharacterFileName(name)) {
			// a file the player picked, sent through the session (SessionAssets): untrusted bytes,
			// checked before the creature importer sees them, and named by their content
			if (!uploaded) return Fail(why, "your character file has not arrived");
			if (Lower(SessionAssets::CharacterFileName(*uploaded)) != Lower(name)) return Fail(why, "not the character file named");
			bytes = *uploaded;
		} else {
			const auto folder = CharacterFolder(profile);
			const auto at = folder.find(Lower(name));
			if (at == folder.end()) return Fail(why, "no such character file in the game's characters folder");
			std::unique_ptr<DataStream> file { FileStream::OpenFile(PathJoin(at->second.second, at->second.first)) };
			if (!file || file->Size() > SessionAssets::MaxCharacterFile) return Fail(why, "the character file cannot be read (a .chr of at most 64 KiB)");
			bytes.resize(file->Size());
			if (!bytes.empty() && file->Read(bytes.data(), bytes.size()) != static_cast<strret_t>(bytes.size())) return Fail(why, "the character file cannot be read");
		}
		// the same checks for both: the creature importer only sees a file whose lists are inside it
		if (!SessionAssets::CheckCharacterFile(bytes.data(), bytes.size(), why)) return false;
		// a pre-generated character's record (Chargen5e), after the creature
		d.recordFound = Chargen5e::ReadRecord(bytes.data(), bytes.size(), d.record, &d.recordError);
		void* copy = malloc(bytes.size());
		if (!copy) return Fail(why, "the character file cannot be read");
		std::copy(bytes.begin(), bytes.end(), static_cast<uint8_t*>(copy));
		DataStream* stream = new MemoryStream(name + ".chr", copy, strpos_t(bytes.size()));
		auto importer = GetImporter<ActorMgr>(IE_CRE_CLASS_ID, stream);
		if (!importer) return Fail(why, "the character file cannot be read");
		std::unique_ptr<Actor> actor(importer->GetActor(0));
		if (!actor) return Fail(why, "the character file holds no character");
		if (actor->GetBase(IE_MC_FLAGS) & MC_WAS_ANY) return Fail(why, "a dual-classed character cannot start a new game (dual-class it in the game)");
		const std::string classRow = ClassRowName(long(actor->GetBase(IE_CLASS)));
		if (classRow.empty()) return Fail(why, "the character's class is unknown");
		d.importFrom = name;
		d.sex = int(actor->GetBase(IE_SEX));
		d.race = RaceRowName(long(actor->GetBase(IE_RACE)));
		d.classRow = classRow;
		const Character c = CharacterOf(*actor);
		d.kit = IsMultiRow(classRow) ? 0 : c.kitIndex;
		d.alignment = int(actor->GetBase(IE_ALIGNMENT));
		for (size_t i = 0; i < 6; ++i) {
			d.abilities[i] = int(actor->GetBase(AbilityStats[i]));
		}
		d.strExtra = int(actor->GetBase(IE_STREXTRA));
		// the suggestions: the player may change them in the appearance and name steps
		for (size_t i = 0; i < d.colors.size(); ++i) {
			d.colors[i] = int(actor->GetBase(unsigned(IE_METAL_COLOR + i)) & 0xFF);
		}
		// ImportFile.DonePress: the small portrait, and the medium one next to it
		const std::string small = actor->SmallPortrait.c_str();
		if (PortraitExists(actor->SmallPortrait)) {
			d.portraitSmall = actor->SmallPortrait;
			for (const char* suffix : { "M", "L" }) {
				const ResRef large(small.substr(0, small.size() - 1) + suffix);
				if (PortraitExists(large)) {
					d.portraitLarge = large;
					break;
				}
			}
			if (d.portraitLarge.IsEmpty() && PortraitExists(actor->LargePortrait)) d.portraitLarge = actor->LargePortrait;
			if (d.portraitLarge.IsEmpty()) d.portraitSmall.Reset();
		}
		if (actor->PCStats) {
			const std::string sound = MBStringFromString(actor->GetSoundFolder(0, ResRef()));
			if (ResourceName(sound, MaxSound)) d.sound = sound;
		}
		std::string longName = MBStringFromString(actor->GetName());
		if (longName.size() > MaxName || !ValidUtf8(longName, false)) longName.clear();
		d.name = longName;
		if (d.recordFound > 0) d.background = d.record.background;
		return true;
	}

	bool PrepareImport(Game& game, const Description& d, unsigned int slot, const Campaign& campaign, std::string* why)
	{
		Character c;
		if (!Derive(d, campaign, c, why)) return false;
		if (slot < 1 || slot > 255) return Fail(why, "no such party slot");
		Actor* actor = NewBase(game, slot, why);
		if (!actor) return false;
		Steps steps(game, *actor);
		ApplyIdentity(steps, d, c);
		for (size_t i = 0; i < d.colors.size(); ++i) {
			steps.Stat(unsigned(IE_METAL_COLOR + i), d.colors[i]);
		}
		if (!d.sound.empty()) steps.Sound(d.sound);
		// the background goes with the description (Describe reads the token back)
		core->GetTokenDictionary()["Background5e"] = StringFromUtf8(Chargen5e::EncodeChoice(d.background).c_str());
		return true;
	}

	// --- converting an import (docs/import-conversion.md in the mod) ----------------------------------------

	void MarkConverted(Actor& actor)
	{
		static EffectRef marker = { "Protection:Spell", -1 };
		if (IsConverted(actor)) return;
		// permanent (kept after death, like the mod's markers); its resource differs from the source, or the opcode
		// would take it for the spell it protects from and drop it
		std::unique_ptr<Effect> fx = EffectQueue::CreateEffect(marker, 0, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES);
		if (!fx) return;
		fx->Resource = ResRef("B5CONVRX");
		fx->SourceRef = ResRef(ConvertedMarker);
		core->ApplyEffect(std::move(fx), &actor, &actor);
	}

	bool IsConverted(const Actor& actor)
	{
		return actor.fxqueue.HasSource(ResRef(ConvertedMarker)) != nullptr;
	}

	bool NeedsConversion(const Description& file, std::string* why)
	{
		if (!Rules().loaded) return false;
		std::string reason;
		if (ValidateImport5e(file, &reason)) return false;
		if (why) *why = reason;
		return true;
	}

	namespace {
		// a race character creation offers (GUICG8: the first seven, and the species of 5erace.2da)
		bool OfferedRace(const std::string& race)
		{
			Table races("racetext");
			if (!races || !races.HasRow(race)) return false;
			const long id = races.Int(race, "ID");
			return (id >= 1 && id <= 7) || Rules().species.count(ieDword(id)) > 0;
		}

		// the nearest race chargen offers; the human when nothing is nearer
		std::string MapRace(const std::string& race)
		{
			if (OfferedRace(race)) return race;
			static const std::map<std::string, std::vector<std::string>> nearest {
				{ "HALF_ELF", { "ELF", "HUMAN" } },
				{ "HALFORC", { "HUMAN" } },
				{ "HALF_ORC", { "HALFORC", "HUMAN" } },
				{ "GOLIATH", { "HALFORC", "HUMAN" } },
				{ "GNOME", { "HALFLING", "HUMAN" } },
				{ "DWARF", { "HUMAN" } },
				{ "HALFLING", { "GNOME", "HUMAN" } },
				{ "ELF", { "HALF_ELF", "HUMAN" } },
			};
			const auto at = nearest.find(race);
			if (at != nearest.end()) {
				for (const std::string& other : at->second) {
					if (OfferedRace(other)) return other;
				}
			}
			return "HUMAN";
		}

		const char* const AbilityNames[6] = { "STR", "DEX", "CON", "INT", "WIS", "CHA" };

		std::string Scores(const std::array<int, 6>& scores)
		{
			return fmt::format("{} {} {} {} {} {}", scores[0], scores[1], scores[2], scores[3], scores[4], scores[5]);
		}
	}

	bool ConvertImport(const Description& file, const Campaign& campaign, Conversion& out, std::string* why)
	{
		out = Conversion();
		if (!Rules().loaded) return Fail(why, "only a 5e game converts characters");
		const FifthEditionRules& rules = Rules();
		out.importFrom = file.importFrom;
		out.original = file.abilities;
		out.fromRace = file.race;
		out.fromKit = file.kit;
		out.method = Clamp(rules.abilityScoreMethod, 0, 2);
		// 1. the old rules stripped: a 5e character's scores before its background, else the 2e racial adjustments off
		std::string notes;
		if (file.recordFound > 0 && file.record.scores == file.abilities && file.record.race == file.race) {
			for (size_t i = 0; i < 6; ++i) {
				out.stripped[i] = file.record.scores[i] - file.record.background.increases[i];
			}
			notes += "Its scores are taken before its old background.\n";
		} else {
			const std::array<int, 6> adjust = Chargen5e::RacialAdjustments2e(file.race);
			std::string changed;
			for (size_t i = 0; i < 6; ++i) {
				out.stripped[i] = Clamp(file.abilities[i] - adjust[i], 3, 25);
				if (adjust[i]) changed += fmt::format("{}{:+d} {}", changed.empty() ? "" : ", ", -adjust[i], AbilityNames[i]);
			}
			if (!changed.empty()) notes += "The old racial adjustments are removed: " + changed + ".\n";
		}

		// 2. the identity: the race to one chargen offers, a specialist's kit when schools come at level 3
		Description& d = out.identity;
		d = file;
		d.recordFound = 0;
		d.record = Chargen5e::Record();
		d.recordError.clear();
		d.converted = true;
		d.race = MapRace(file.race);
		if (rules.WizardSchoolLater() && d.classRow == "MAGE" && d.kit - 21 >= 1 && d.kit - 21 <= 8) d.kit = 0;
		// a kit or race the class may not take here falls back to none, then to the human
		const auto identityOk = [&](Description& candidate, Limits& limits) {
			std::string ignored;
			if (!AbilityLimits(candidate.race, candidate.classRow, candidate.kit, limits, &ignored)) return false;
			Description probe = candidate;
			probe.background = Chargen5e::Choice();
			for (size_t i = 0; i < 6; ++i) {
				probe.abilities[i] = std::max(limits.min[i], std::min(12, limits.max[i]));
			}
			probe.strExtra = 0;
			return ValidateIdentity(probe, campaign, &ignored);
		};
		Limits limits;
		if (!identityOk(d, limits)) {
			d.kit = 0;
			if (!identityOk(d, limits)) {
				d.race = "HUMAN";
				if (!identityOk(d, limits)) return Fail(why, "this character's class cannot be made in this game");
			}
		}
		Chargen5e::ScoreBounds bounds;
		bounds.min = limits.min;
		bounds.max = limits.max;

		// 3. the scores by the host's method
		const std::array<int, 6> ranks = Chargen5e::PreferenceRanks(d.classRow, d.race);
		std::array<int, 6> base {};
		int strExtra = 0;
		const Chargen5e::Method method = Chargen5e::Method(out.method);
		if (method == Chargen5e::Method::Rolled) {
			// the best of ConversionRolls rolls of the simulation's dice, the largest to the largest
			bool found = false;
			int best = 0;
			for (int n = 0; n < ConversionRolls; ++n) {
				const Roll roll = RollAbilities(limits);
				++out.rolls;
				const std::array<int, 6> assigned = Chargen5e::AssignRoll(roll.scores, out.stripped, ranks);
				if (!bounds.Inside(assigned)) {
					if (!found && n == ConversionRolls - 1) {
						base = roll.scores; // none fits when redistributed: the last roll as it fell
						strExtra = roll.scores[0] == 18 ? roll.strExtra : 0;
						found = true;
					}
					continue;
				}
				const int distance = Chargen5e::Distance(assigned, out.stripped);
				if (found && distance >= best) continue;
				found = true;
				best = distance;
				base = assigned;
				strExtra = assigned[0] == 18 ? roll.strExtra : 0;
			}
			if (!limits.strExtra) strExtra = 0;
		} else if (!Chargen5e::MapToMethod(method, out.stripped, ranks, bounds, base)) {
			return Fail(why, "no build of the host's method fits this character's class");
		}

		// 4. the background that fits best
		Chargen5e::Choice background;
		if (Chargen5e::BestBackground(rules, out.stripped, base, ranks, background))
			d.background = background;
		else
			d.background = Chargen5e::Choice();
		for (size_t i = 0; i < 6; ++i) {
			d.abilities[i] = base[i] + d.background.increases[i];
		}
		d.strExtra = strExtra;
		std::string checked;
		if (!ValidateIdentity(d, campaign, &checked)) return Fail(why, "the converted character breaks the rules: " + checked);

		// 5. what changed, for the preview
		static const char* const methods[3] = { "rolled (the best of 30 rolls)", "point buy", "the standard array" };
		std::string summary = "This character was made elsewhere, so it is converted to this game's rules: level 1, the class's starting equipment.\n";
		summary += fmt::format("STR DEX CON INT WIS CHA: {} -> {}{}\n", Scores(out.original), Scores(d.abilities), strExtra ? fmt::format(" (18/{:02d})", strExtra % 100) : "");
		summary += notes;
		summary += fmt::format("Scores by the host's method: {}.\n", methods[out.method]);
		if (!d.background.background.empty()) {
			std::string increases;
			for (size_t i = 0; i < 6; ++i) {
				if (d.background.increases[i]) increases += fmt::format("{}+{} {}", increases.empty() ? "" : ", ", d.background.increases[i], AbilityNames[i]);
			}
			summary += fmt::format("Background: {} ({}).\n", d.background.background, increases);
		}
		if (d.race != file.race) summary += fmt::format("Race: {} -> {}.\n", file.race, d.race);
		if (d.kit != file.kit) summary += "The kit is dropped" + std::string(d.classRow == "MAGE" ? ": the school comes at level 3.\n" : ".\n");
		if (summary.size() > MaxConversionSummary) {
			size_t keep = MaxConversionSummary;
			while (keep > 0 && (uint8_t(summary[keep]) & 0xC0) == 0x80) {
				--keep;
			}
			summary.resize(keep);
		}
		out.summary = summary;
		return true;
	}
}
}
