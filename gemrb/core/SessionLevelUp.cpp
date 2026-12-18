// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "SessionLevelUp.h"

#include "ie_feats.h"
#include "ie_stats.h"

#include "SessionRules.h"

#include "Logging/Logging.h"

#include <cmath>

namespace GemRB {
namespace SessionLevelUp {

	using namespace SessionRules;

	namespace {

		constexpr size_t MaxProfChoices = 64;
		constexpr size_t MaxSkillChoices = 16;
		constexpr unsigned int LevelStats[3] = { IE_LEVEL, IE_LEVEL2, IE_LEVEL3 };

		// GemRB.GetPlayerStat (pc, stat) and (pc, stat, 1)
		long Mod(const Actor& actor, unsigned int stat)
		{
			return long(actor.GetStat(stat));
		}

		// GUICommon.GetKitIndex (from the modified IE_KIT, as GetPlayerStat reads it)
		int KitIndex(const Actor& actor)
		{
			return KitIndexOf(actor.GetStat(IE_KIT));
		}

		// GUICommon.IsDualClassedDetailed
		struct Dual {
			int status = 0; // 0 not dual-classed, 1 the old class has the kit, 3 the new one, 2 neither
			std::string oldName;
			std::string newName;
			int kitIndex = 0;
		};

		Dual DualOf(const Actor& actor)
		{
			Dual out;
			Table classes("classes");
			const std::string row = ClassRowName(long(actor.GetStat(IE_CLASS)));
			const std::string bits = classes.Get(row, "MULTI");
			const long multi = IsStar(bits) ? 0 : Num(bits);
			if (!multi) return out;
			const long from = long(actor.GetStat(IE_MC_FLAGS) & MC_WAS_ANY);
			if (!from) return out;
			const TableMgr::index_t firstRow = classes.Find("MC_WAS_ID", from);
			const std::string first = firstRow == TableMgr::npos ? std::string() : classes.RowName(firstRow);
			std::string second;
			for (int i = 1; i <= 32 && (multi >> (i - 1)); ++i) {
				if (!(multi & (1L << (i - 1)))) continue;
				const std::string name = ClassRowName(i);
				if (name == first) continue;
				second = name;
				break;
			}
			if (second.empty()) return out; // treated as a single class
			const int kit = KitIndex(actor);
			std::string kitted;
			if (kit) {
				Table kitlist("kitlist");
				kitted = ClassRowName(Num(kitlist.Get(std::to_string(kit), "CLASS")));
			}
			out.kitIndex = kit;
			out.oldName = first;
			out.newName = second;
			if (kitted == first && kit) {
				out.status = 1;
			} else if (!kitted.empty() && kitted == second) {
				out.status = 3;
			} else {
				out.status = 2;
			}
			return out;
		}

		// GUICommon.IsDualSwap: the old class comes first in the class's name
		bool DualSwap(const Actor& actor, const Dual& dual)
		{
			if (!dual.status) return false;
			const std::string name = ClassRowName(long(actor.GetStat(IE_CLASS)));
			const size_t bar = name.find('_');
			return name.substr(0, bar) == dual.oldName;
		}

		// classes.2da's row at this index (GUICommon.GetClassRowName (value, "index"))
		std::string ClassRowAtIndex(long index)
		{
			Table classes("classes");
			if (index < 0 || TableMgr::index_t(index) >= classes.Rows()) return {};
			return classes.RowName(TableMgr::index_t(index));
		}

		long ClassIDOf(const std::string& name)
		{
			Table clastext("clastext");
			return clastext.Int(name, "CLASSID");
		}

		// Spellbook.HasSorcererBook (pc, class row)
		long SorcererBook(const std::string& className)
		{
			Table clskills("clskills");
			const std::string value = clskills.Get(className, "BOOKTYPE");
			if (IsStar(value) || className.empty()) return 0;
			long type = Num(value);
			if (Rules().classBookTypes) {
				const std::string v = ClassValue5e(className, "BOOKTYPE");
				if (!v.empty() && std::all_of(v.begin(), v.end(), [](char ch) { return std::isdigit(uint8_t(ch)); })) type = Num(v);
			}
			return (type & 2) ? type : 0;
		}

		bool PreparedPriestBook(const std::string& className)
		{
			return Rules().preparedPriests && SorcererBook(className) == 3;
		}

		// LUCommon.GetNextLevelFromExp
		int NextLevelFromExp(long xp, const std::string& className, bool& ok)
		{
			Table xplevel("xplevel");
			const TableMgr::index_t row = xplevel.Row(className);
			if (row == TableMgr::npos) {
				ok = false;
				return 0;
			}
			const TableMgr::index_t columns = xplevel.Cols();
			for (TableMgr::index_t i = 1; i < columns; ++i) {
				if (xp < xplevel.Int(row, i)) return int(i);
			}
			return int(columns);
		}

		// what OpenLevelUpWindow works out about the character
		struct Plan {
			long classID = 0;
			std::string classRow; // IE_CLASS's
			std::vector<long> multi; // the classes of a multiclass
			Dual dual;
			bool swap = false;
			std::vector<long> classes; // LevelUp.py's Classes
			int numClasses = 1;
			int kitIndex = 0;
			std::string className; // LevelUp.py's ClassName when the HLAs are counted
			std::vector<long> setupClasses; // _SetupLevels' Class
			bool multi5e = false;
			bool dual5e = false;
			std::array<int, 3> level {};
			std::array<int, 3> diff {};
		};

		bool MakePlan(const Actor& actor, Plan& p, std::string* why)
		{
			if (!Supported()) return Fail(why, "level-ups are not computed for this game");
			if (Mod(actor, IE_LEVELDRAIN) > 0) return Fail(why, "drained levels");
			p.classID = long(actor.GetStat(IE_CLASS));
			p.classRow = ClassRowName(p.classID);
			if (p.classRow.empty()) return Fail(why, "no class");
			p.dual = DualOf(actor);
			p.multi = p.dual.status ? std::vector<long>() : MultiClasses(p.classID);
			if (Rules().perClassLevels && p.multi.size() < 2 && !p.dual.status) {
				// PerClassLevelUp.Eligible: the 5e per-class level-up (TakeClassLevel) instead
				return Fail(why, "per-class levels");
			}
			if (Rules().perClassLevels && !actor.CurrentClassLevels5e().Taken().empty()) return Fail(why, "per-class levels");
			p.kitIndex = KitIndex(actor);
			p.className = p.classRow;
			p.swap = DualSwap(actor, p.dual);
			if (p.multi.size() >= 2) {
				p.classes = p.multi;
				p.classes.resize(3, 0);
				p.numClasses = int(p.multi.size());
				p.setupClasses = p.multi;
			} else if (p.dual.status) {
				p.classes = { ClassIDOf(p.dual.newName), ClassIDOf(p.dual.oldName) };
				p.numClasses = 1;
				// (sic) LevelUp.py names the new class by its index in classes.2da
				p.className = ClassRowAtIndex(p.classes[0]);
				if (p.dual.status == 3) {
					Table kitlist("kitlist");
					p.setupClasses = { kitlist.Int(std::to_string(p.dual.kitIndex), "CLASS") };
				} else {
					p.setupClasses = { p.classes[0] };
				}
			} else {
				p.classes = { p.classID };
				p.numClasses = 1;
				p.setupClasses = { p.classID };
			}
			p.multi5e = Rules().multiclassTogether && p.multi.size() >= 2;
			p.dual5e = Rules().dualClass5e && p.dual.status;

			// LUCommon.GetNextLevels
			const long xp = Mod(actor, IE_XP);
			std::array<int, 3> level {};
			bool ok = true;
			if (p.dual.status) {
				level[1] = int(actor.GetStat(p.swap ? IE_LEVEL : IE_LEVEL2));
			}
			if (p.multi5e) {
				const std::vector<int> table = FifthEditionRules::LoadXPTable(ClassRowName(p.multi[0]));
				const int target = Rules().MulticlassLevelForXP(table, int(p.multi.size()), int(xp));
				for (size_t i = 0; i < p.multi.size(); ++i) {
					level[i] = std::max(target, int(actor.GetStat(LevelStats[i])));
				}
			} else if (p.dual5e) {
				const int oldLevel = int(actor.GetStat(p.swap ? IE_LEVEL : IE_LEVEL2));
				const int newLevel = int(actor.GetStat(p.swap ? IE_LEVEL2 : IE_LEVEL));
				level[0] = Rules().DualClassLevelForXP(FifthEditionRules::LoadXPTable(p.dual.oldName), oldLevel, newLevel, int(xp));
			} else {
				const int count = p.dual.status ? 1 : p.numClasses;
				for (int i = 0; i < count; ++i) {
					level[size_t(i)] = NextLevelFromExp(xp / count, ClassRowName(p.classes[size_t(i)]), ok);
				}
			}
			if (!ok) return Fail(why, "no experience table for the class");
			p.level = level;
			// LUCommon.GetLevelDiff
			for (size_t i = 0; i < 3; ++i) {
				const unsigned int stat = p.swap ? (i == 0 ? IE_LEVEL2 : (i == 1 ? IE_LEVEL : IE_LEVEL3)) : LevelStats[i];
				p.diff[i] = std::max(0, p.level[i] - int(actor.GetStat(stat)));
				// a session levels up one level at a time, as the original games do (LevelUp.py's
				// OneLevelAtATime): the rest of the experience waits for the next level-up
				if (p.diff[i] > 1) {
					p.level[i] -= p.diff[i] - 1;
					p.diff[i] = 1;
				}
			}
			if (p.diff[0] + p.diff[1] + p.diff[2] <= 0) return Fail(why, "no level is due");
			return true;
		}

		// the stats LevelUpDonePress sets the levels of
		std::array<unsigned int, 3> LevelStatsOf(const Plan& p)
		{
			if (p.swap) return { IE_LEVEL2, IE_LEVEL, IE_LEVEL3 };
			return { IE_LEVEL, IE_LEVEL2, IE_LEVEL3 };
		}

		// GameCheck.IsAnyEE
		bool AnyEE()
		{
			const std::string& type = core->config.GameType;
			return type == "bg2ee" || type == "bgee" || type == "pstee";
		}

		// LevelUp.py's HLACount (GameCheck.HasTOB: not bgee, WORLDM25)
		int HLACount(const Plan& p)
		{
			Table lunumab("lunumab");
			if (!lunumab || core->config.GameType == "bgee" || !gamedata->Exists(ResRef("worldm25"), IE_WMP_CLASS_ID, true)) return 0;
			int count = 0;
			for (int i = 0; i < p.numClasses; ++i) {
				std::string name = p.className;
				if (p.multi.size() >= 2) name = "MULTI" + std::to_string(p.numClasses) + ClassRowName(p.classes[size_t(i)]);
				const int first = int(lunumab.Int(name, "FIRST_LEVEL"));
				const int level = p.level[size_t(i)];
				if (level < first) return 0;
				if (level - p.diff[size_t(i)] < first) {
					count += level - first + 1;
				} else {
					count += p.diff[size_t(i)];
				}
			}
			const long rate = lunumab.Int(p.className, "RATE");
			if (rate <= 0) return 0; // the window would fail
			return int(std::floor(double(count) / double(rate)));
		}

		// LUCommon.SetupSavingThrows (pc, Level)
		std::array<long, 5> Saves(const Actor& actor, const Plan& p)
		{
			std::array<long, 5> out {};
			for (size_t row = 0; row < 5; ++row) {
				out[row] = long(actor.GetBase(IE_SAVEVSDEATH + unsigned(row)));
			}
			std::array<long, 3> levels { p.level[0] - 1L, p.level[1] - 1L, p.level[2] - 1L };
			const std::vector<long>& list = p.setupClasses;
			if (list.size() > levels.size()) return out;
			Table races("racedata");
			if (!races) races = Table("racetext");
			const std::string raceSave = races.Get(RaceRowName(long(actor.GetStat(IE_RACE))), "SAVE");
			Table raceTable(raceSave == "-1" || IsStar(raceSave) || raceSave.size() > 8 ? std::string() : raceSave);
			long con = 0;
			if (raceTable) {
				con = long(actor.GetBase(IE_CON)) - 1;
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
			if (saves.empty()) return out;
			const long maxLevel = long(saves[0]->Cols()) - 1;
			for (long& level : levels) {
				level = std::min(level, maxLevel);
			}
			// (sic) the first row starts from the third save stat, the others from the last class's
			size_t i = levels.size() - 1;
			for (unsigned int row = 0; row < 5; ++row) {
				long current = long(actor.GetBase(IE_SAVEVSDEATH + unsigned(i)));
				for (i = 0; i < list.size(); ++i) {
					const long tmp = saves[i]->Int(TableMgr::index_t(row), TableMgr::index_t(levels[i]));
					if (tmp && (tmp < current || i == 0)) current = tmp;
				}
				i = list.size() - 1;
				if (raceTable) current -= raceTable.Int(TableMgr::index_t(row), TableMgr::index_t(con));
				current -= bonus;
				out[row] = current;
			}
			return out;
		}

		// LUCommon.SetupThaco (pc, Level): the better THAC0, or the current one
		long Thaco(const Actor& actor, const Plan& p, bool& better)
		{
			better = false;
			long current = long(actor.GetBase(IE_TOHIT));
			std::array<long, 3> levels { p.level[0] - 1L, p.level[1] - 1L, p.level[2] - 1L };
			if (p.setupClasses.size() > levels.size()) return current;
			Table thac0("thac0");
			const long maxLevel = long(thac0.Cols()) - 1;
			for (long& level : levels) {
				level = std::min(level, maxLevel);
			}
			if (p.multi5e || p.dual5e) {
				long characterLevel = 0;
				for (long level : levels) {
					if (level + 1 > 0) characterLevel += level + 1;
				}
				for (long& level : levels) {
					level = std::min(characterLevel, maxLevel + 1) - 1;
				}
			}
			for (size_t i = 0; i < p.setupClasses.size(); ++i) {
				const long tmp = thac0.Int(ClassRowName(p.setupClasses[i]), std::to_string(levels[i] + 1));
				if (tmp < current) {
					better = true;
					current = tmp;
				}
			}
			return current;
		}

		// LUCommon.SetupLore (pc, LevelDiff)
		long Lore(const Actor& actor, const Plan& p)
		{
			long current = long(actor.GetBase(IE_LORE));
			if (p.setupClasses.size() > 3) return current;
			Table lore("lore");
			for (size_t i = 0; i < p.setupClasses.size(); ++i) {
				std::string name = ClassRowName(p.setupClasses[i]);
				if (name == "SORCERER") {
					name = "MAGE";
				} else if (name == "MONK") {
					name = "CLERIC";
				}
				current += p.diff[i] * lore.Int(name, "RATE");
			}
			return current;
		}

		// LUCommon.SetupHP (pc, Level, LevelDiff): the hit points gained (rolled with the simulation's dice)
		long HitPoints(const Actor& actor, const Plan& p)
		{
			const std::array<long, 3> levels { p.level[0], p.level[1], p.level[2] };
			std::vector<long> list = { p.classID };
			size_t numClasses = 1;
			Table kitlist("kitlist");
			if (p.multi.size() >= 2) {
				list = p.multi;
				numClasses = p.multi.size();
			} else if (p.dual.status) {
				if (levels[0] <= levels[1] && !p.dual5e) return 0;
				list = p.setupClasses;
			}
			const int kit = p.kitIndex;
			const std::string kitName = kit ? kitlist.Get(TableMgr::index_t(kit), "ROWNAME") : p.classRow;
			std::string className;
			Table classes("classes");
			if (kit && !p.dual.status && p.multi.size() < 2 && classes.HasRow(kitName)) className = kitName;
			Table conBonus("hpconbon");
			const long minRoll = conBonus.Int(TableMgr::index_t(Mod(actor, IE_CON) - 1), TableMgr::index_t(2));
			// 5e multi- and dual-classes, and with 5erules.2da HIT_DICE every single class: the 5e hit dice
			const bool gains5e = p.multi5e || p.dual5e || (Rules().hitDice && numClasses == 1 && !p.dual.status);
			std::vector<std::vector<FifthEditionRules::HitDie>> tables5e;
			std::vector<std::pair<int, int>> ranges5e;
			long currentHP = 0;
			const double divisor = double(numClasses);
			const Game* game = core->GetGame();
			const long difficulty = game ? long(game->ruleOptions.difficultyLevel) : long(core->GetDictionary().Get("Difficulty Level", 0));
			const bool rolling = difficulty >= 3 && !core->GetDictionary().Get("Maximum HP", 0);
			Table hpclass("hpclass");
			const TableMgr::index_t kitRow = kitlist.FindText("ROWNAME", kitName);
			for (size_t i = 0; i < numClasses && i < list.size(); ++i) {
				if (AnyEE() && kit && kitRow != TableMgr::npos && kitlist.Int(kitRow, "CLASS") == list[i]) className = kitName;
				if (className.empty() || numClasses > 1) className = ClassRowName(list[i]);
				const std::string tableName = hpclass.Get(className, "TABLE");
				Table hp(tableName.size() <= 8 ? tableName : std::string());
				const long maxLevel = long(hp.Rows()) - 1;
				long low = levels[i] - p.diff[i];
				long high = levels[i];
				if (low >= high) continue;
				low = std::min(std::max(low, 0L), std::max(0L, maxLevel));
				high = std::min(std::max(high, 0L), std::max(0L, maxLevel));
				if (gains5e) {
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
			if (gains5e) {
				std::vector<FifthEditionRules::ClassLevelGain> gains;
				for (size_t i = 0; i < tables5e.size(); ++i) {
					gains.push_back({ &tables5e[i], ranges5e[i].first, ranges5e[i].second });
				}
				if (p.dual.status) gains.push_back({ nullptr, p.level[1], p.level[1] });
				currentHP = FifthEditionRules::MulticlassHitPoints(gains, HitDieRoll());
			}
			return currentHP;
		}

		// LUProfsSelection.SetupProfsWindow (LUPROFS_TYPE_LEVELUP)
		struct Profs {
			int points = 0;
			std::map<int, int> base; // weapprof row: current stars
			std::map<int, int> maximum;
			std::map<int, unsigned int> stat;
		};

		Profs ProfsOf(const Actor& actor, const Plan& p)
		{
			Profs out;
			Table profs("profs");
			std::string className = p.dual.status ? p.dual.newName : p.classRow;
			const long rate = profs.Int(className, "RATE");
			const std::array<int, 3> level2 = p.level;
			const std::array<int, 3> level1 { p.level[0] - p.diff[0], p.level[1] - p.diff[1], p.level[2] - p.diff[2] };
			long points = 0;
			if (level1[0] + level1[1] + level1[2] == 0) points = profs.Int(className, "FIRST_LEVEL");
			size_t index = 0;
			if (rate > 0) {
				if (p.multi.size() >= 2) {
					if (level1[0] + level1[1] + level1[2] == 0) {
						points += long(level2[0] + level2[1] + level2[2]) / long(p.multi.size()) / rate;
					} else {
						long best = 100;
						for (size_t i = 0; i < p.multi.size(); ++i) {
							if (p.multi[i] == 0) break;
							const long classRate = profs.Int(ClassRowName(p.multi[i]), "RATE");
							if (classRate < best) {
								best = classRate;
								index = i;
							}
						}
						points += level2[index] / rate - level1[index] / rate;
					}
				} else {
					// (sic) a swapped dual-class counts its old class's levels, which don't change
					if (p.swap) index = 1;
					points += level2[index] / rate - level1[index] / rate;
				}
			}
			Table weapprof("weapprof");
			if (className == "SORCERER") className = "MAGE";
			TableMgr::index_t column;
			if (p.kitIndex && p.multi.size() < 2 && (p.dual.status == 0 || p.dual.status == 3)) {
				Table kitlist("kitlist");
				column = TableMgr::index_t(kitlist.Int(TableMgr::index_t(p.kitIndex), TableMgr::index_t(5)));
			} else {
				column = weapprof.Col(className);
			}
			long assignable = 0;
			for (TableMgr::index_t i = ProfsTableOffset; i < weapprof.Rows(); ++i) {
				const unsigned int stat = unsigned(weapprof.Int(i, TableMgr::index_t(0)));
				const int current = int(Mod(actor, stat) & 7);
				const long maxProf = weapprof.Int(i, column);
				const long name = weapprof.Int(i, TableMgr::index_t(1));
				// what ProfsLeftPress allows (the redraw hides the unnamed rows)
				int limit = int(std::min<long>(maxProf, 5));
				if (name > 0x1000000 || name < 0) limit = 0;
				out.base[int(i)] = current;
				out.maximum[int(i)] = std::max(limit, current);
				out.stat[int(i)] = stat;
				if (maxProf > current) assignable += maxProf - current;
			}
			out.points = int(std::max<long>(0, std::min(points, assignable)));
			return out;
		}

		// LUSkillsSelection.GetAvailableSkillPoints (LUSKILLS_TYPE_LEVELUP)
		struct Skills {
			bool chosen = false; // thief skills (else rangers' and bards' from their tables)
			bool save = false; // whether SkillsSave writes anything
			int points = 0;
			std::set<std::string> assignable;
			std::map<std::string, long> fixed; // rangers and bards: the skill's new base value
		};

		Skills SkillsOf(const Actor& actor, const Plan& p)
		{
			Skills out;
			Table clskills("clskills");
			Table skills("skills");
			Table thiefscl("thiefscl");
			const std::string className = p.dual.status ? p.dual.newName : p.classRow;
			const size_t numClasses = p.multi.size() >= 2 ? p.multi.size() : 1;
			std::string kitName = className;
			if (p.kitIndex && p.dual.status != 1 && p.dual.status != 2 && p.multi.size() < 2) {
				Table kitlist("kitlist");
				kitName = kitlist.Get(TableMgr::index_t(p.kitIndex), "ROWNAME");
			}
			bool hasColumn = false;
			for (TableMgr::index_t i = 0; i < thiefscl.ColNames(); ++i) {
				if (thiefscl.ColName(i) == kitName) hasColumn = true;
			}
			if (p.kitIndex && !hasColumn) kitName = className;
			int skillIndex = -1;
			for (size_t i = 0; i < numClasses; ++i) {
				const std::string name = numClasses > 1 ? ClassRowName(p.multi[i]) : className;
				if (!IsStar(clskills.Get(name, "THIEFSKILL"))) {
					skillIndex = int(i);
					break;
				}
			}
			const std::array<int, 3> level2 = p.level;
			if (skillIndex >= 0) {
				out.chosen = true;
				for (TableMgr::index_t i = 0; i < skills.Rows(); ++i) {
					if (thiefscl.Int(skills.RowName(i), kitName) != 0) out.assignable.insert(skills.RowName(i));
				}
				std::array<int, 3> diff = p.diff;
				Table thiefskl("thiefskl");
				long points = 0;
				const size_t at = size_t(skillIndex);
				if (level2[at] - p.diff[at] == 0) {
					points = thiefskl.Int(kitName, "START_POINTS");
					diff[at] -= 1;
				}
				points += long(diff[at]) * thiefskl.Int(kitName, "LEVEL_POINTS");
				if (points < 0) {
					points = 0; // and the window leaves the skills alone
				} else {
					out.save = true;
					long total = 0;
					for (TableMgr::index_t i = 0; i < skills.Rows(); ++i) {
						total += LUSkillsMax - Mod(actor, unsigned(skills.Int(i, "ID")));
					}
					points = std::min(points, total);
				}
				out.points = int(std::max<long>(0, points));
				return out;
			}
			// rangers and bards: their skills follow their level (RANGERSKILL, BARDSKILL)
			for (size_t i = 0; i < numClasses; ++i) {
				const std::string name = p.multi.size() >= 2 ? ClassRowName(p.multi[i]) : className;
				for (const char* column : { "RANGERSKILL", "BARDSKILL" }) {
					const std::string tableName = clskills.Get(name, column);
					if (IsStar(tableName)) continue;
					Table special(tableName);
					for (TableMgr::index_t c = 0; c < special.ColNames() && c < special.Cols(); ++c) {
						const std::string skill = special.ColName(c);
						out.fixed[skill] = special.Int(std::to_string(level2[i]), skill);
					}
					out.save = true;
					break;
				}
			}
			return out;
		}

		struct Full {
			Plan plan;
			Profs profs;
			Skills skills;
		};

		bool Prepare(const Actor& actor, Full& full, std::string* why)
		{
			if (!MakePlan(actor, full.plan, why)) return false;
			full.profs = ProfsOf(actor, full.plan);
			full.skills = SkillsOf(actor, full.plan);
			return true;
		}

		bool CheckChoices(const Actor& actor, const Full& full, const Choices& choices, std::string* why)
		{
			int spent = 0;
			std::set<int> seen;
			for (const auto& prof : choices.profs) {
				if (!seen.insert(prof.first).second) return Fail(why, "a proficiency twice");
				const auto base = full.profs.base.find(prof.first);
				const auto maximum = full.profs.maximum.find(prof.first);
				if (base == full.profs.base.end() || maximum == full.profs.maximum.end()) return Fail(why, "no such proficiency");
				if (prof.second < base->second) return Fail(why, "a proficiency lowered");
				if (prof.second > base->second && prof.second > maximum->second) return Fail(why, "a proficiency above the class's or kit's limit");
				spent += prof.second - base->second;
			}
			if (spent != full.profs.points) return Fail(why, fmt::format("{} proficiency points spent of {}", spent, full.profs.points));
			int skillPoints = 0;
			std::set<std::string> seenSkills;
			Table skills("skills");
			for (const auto& skill : choices.skills) {
				if (!seenSkills.insert(skill.first).second) return Fail(why, "a skill twice");
				if (!full.skills.assignable.count(skill.first)) return Fail(why, "a skill the character can't learn");
				if (skill.second <= 0) return Fail(why, "no points on a skill");
				const long value = Mod(actor, unsigned(skills.Int(skill.first, "ID")));
				if (value + skill.second > LUSkillsMax) return Fail(why, "a skill above its maximum");
				skillPoints += skill.second;
			}
			if (skillPoints != full.skills.points) return Fail(why, fmt::format("{} skill points spent of {}", skillPoints, full.skills.points));
			return true;
		}

		// GetNewSpells: the memorisable slots of the classes at their old and new levels
		struct SpellSlots {
			std::array<long, 9> oldWizard {};
			std::array<long, 9> newWizard {};
			std::array<long, 7> oldPriest {};
			std::array<long, 7> newPriest {};
			long deltaWizard = 0;
			long deltaPriest = 0;
		};

		SpellSlots NewSpells(const Plan& p)
		{
			SpellSlots s;
			Table clskills("clskills");
			Table kitlist("kitlist");
			bool haveCleric = false;
			for (size_t i = 0; i < p.classes.size() && i < 3; ++i) {
				if (p.classes[i] == 0) break;
				const std::string name = ClassRowName(p.classes[i]);
				const std::string level = std::to_string(p.level[i]);
				const std::string start = std::to_string(p.level[i] - p.diff[i]);
				const std::string druid = clskills.Get(name, "DRUIDSPELL");
				const std::string cleric = clskills.Get(name, "CLERICSPELL");
				std::string mage = clskills.Get(name, "MAGESPELL");
				// 5ekit.2da: a kit's own slot table (the Warlock's Pact Magic)
				const std::string kitTable = FifthEditionRules::Active().KitSlotTable(ieDword(p.kitIndex));
				if (!IsStar(mage) && !kitTable.empty()) mage = kitTable;
				if (!IsStar(mage)) {
					const long specialist = kitlist.Int(TableMgr::index_t(p.kitIndex), TableMgr::index_t(7)) == 1 && !Rules().noSpecialistSlot ? 1 : 0;
					Table table(mage);
					for (TableMgr::index_t j = 0; j < table.Cols() && j < 9; ++j) {
						s.newWizard[j] = table.Int(level, std::to_string(j + 1));
						s.oldWizard[j] = table.Int(start, std::to_string(j + 1));
						if (s.newWizard[j] > 0) s.newWizard[j] += specialist;
						if (s.oldWizard[j] > 0) s.oldWizard[j] += specialist;
					}
					s.deltaWizard = 0;
					for (size_t j = 0; j < 9; ++j) {
						s.deltaWizard += s.newWizard[j] - s.oldWizard[j];
					}
				} else if (!IsStar(cleric) || (!IsStar(druid) && !haveCleric)) {
					const bool isCleric = !IsStar(cleric);
					haveCleric = haveCleric || isCleric;
					Table table(isCleric ? cleric : PriestSpellTable(druid));
					for (TableMgr::index_t j = 0; j < table.Cols() && j < 7; ++j) {
						s.newPriest[j] = table.Int(level, std::to_string(j + 1));
						s.oldPriest[j] = table.Int(start, std::to_string(j + 1));
					}
					s.deltaPriest = 0;
					for (size_t j = 0; j < 7; ++j) {
						s.deltaPriest += s.newPriest[j] - s.oldPriest[j];
					}
				}
			}
			return s;
		}

		// Spellbook.LearnPriestSpells (pc, level, mask)
		void LearnPriestSpells(Steps& steps, int level, long mask)
		{
			level = std::min(7, level);
			const long alignment = Mod(steps.actor, IE_ALIGNMENT);
			for (int i = 0; i < level; ++i) {
				for (const ResRef& spell : PriestSpells(mask, alignment, i + 1)) {
					if (!steps.actor.spellbook.KnowSpell(spell, IE_SPELL_TYPE_PRIEST, i)) steps.Learn(spell);
				}
			}
		}

		// LevelUp.SaveNewSpells
		void SaveNewSpells(Steps& steps, const Plan& p, const SpellSlots& s)
		{
			if (s.deltaWizard > 0) {
				for (size_t i = 0; i < s.newWizard.size(); ++i) {
					if (s.newWizard[i] > 0) steps.Slots(IE_SPELL_TYPE_WIZARD, int(i), int(s.newWizard[i]));
				}
			}
			if (s.deltaPriest <= 0) return;
			Table clskills("clskills");
			for (size_t i = 0; i < s.newPriest.size(); ++i) {
				if (s.newPriest[i] > 0) steps.Slots(IE_SPELL_TYPE_PRIEST, int(i), int(s.newPriest[i]));
				if (steps.actor.spellbook.GetMemorizableSpellsCount(IE_SPELL_TYPE_PRIEST, unsigned(i), false) <= 0) continue;
				for (int j = 0; j < p.numClasses && size_t(j) < p.classes.size(); ++j) {
					const std::string name = ClassRowName(p.classes[size_t(j)]);
					const std::string druid = clskills.Get(name, "DRUIDSPELL");
					const std::string cleric = clskills.Get(name, "CLERICSPELL");
					if (IsStar(cleric) && IsStar(druid)) continue;
					if (PreparedPriestBook(name)) continue;
					LearnPriestSpells(steps, int(i) + 1, ClassFlag(IsStar(cleric) ? druid : cleric));
				}
			}
		}

		// LevelUp.ReactivateBaseClass
		void ReactivateBaseClass(Steps& steps, const Plan& p)
		{
			Actor& actor = steps.actor;
			const std::string className = ClassRowName(p.classes[1]);
			const long classID = long(actor.GetStat(IE_CLASS));
			steps.Apply(steps.Make(CommandVerb::SetStat, IE_CLASS, 0, 1));
			steps.Stat(IE_CLASS, classID);
			Table weapprof("weapprof");
			for (TableMgr::index_t i = ProfsTableOffset; i < weapprof.Rows(); ++i) {
				const unsigned int stat = unsigned(weapprof.Int(i, TableMgr::index_t(0)));
				long value = Mod(actor, stat);
				const long oldProf = (value & 0x38) >> 3;
				const long newProf = value & 0x07;
				if (oldProf > newProf) {
					value = (oldProf << 3) | oldProf;
					steps.Effect("Proficiency", int(value), int(stat));
				}
			}
			const int oldLevel = p.level[1];
			Table thac0("thac0");
			const long tmpThaco = thac0.Int(TableMgr::index_t(p.classes[1] - 1), TableMgr::index_t(oldLevel - 1));
			if (tmpThaco < long(actor.GetBase(IE_TOHIT))) steps.Stat(IE_TOHIT, tmpThaco);
			Table classes("classes");
			Table saves(classes.Get(className, "SAVE"));
			for (unsigned int i = 0; i < 5; ++i) {
				const long tmpSave = saves.Int(TableMgr::index_t(i), TableMgr::index_t(oldLevel - 1));
				if (tmpSave < long(actor.GetBase(IE_SAVEVSDEATH + i))) steps.Stat(IE_SAVEVSDEATH + i, tmpSave);
			}
			Table clskills("clskills");
			const std::string druid = clskills.Get(className, "DRUIDSPELL");
			const std::string cleric = clskills.Get(className, "CLERICSPELL");
			const std::string mage = clskills.Get(className, "MAGESPELL");
			if (!IsStar(mage)) {
				Table table(mage);
				for (int i = 0; i < 9; ++i) {
					const long count = table.Int(TableMgr::index_t(oldLevel - 1), TableMgr::index_t(i));
					if (count > actor.spellbook.GetMemorizableSpellsCount(IE_SPELL_TYPE_WIZARD, unsigned(i), true)) steps.Slots(IE_SPELL_TYPE_WIZARD, i, int(count));
				}
			} else if (!IsStar(cleric) || !IsStar(druid)) {
				const long mask = ClassFlag(!IsStar(cleric) ? cleric : druid);
				Table table(!IsStar(cleric) ? cleric : PriestSpellTable(druid));
				const long alignment = Mod(actor, IE_ALIGNMENT);
				for (int i = 0; i < 7; ++i) {
					const long count = table.Int(std::to_string(oldLevel), std::to_string(i + 1));
					if (!count) continue;
					if (count > actor.spellbook.GetMemorizableSpellsCount(IE_SPELL_TYPE_PRIEST, unsigned(i), true)) steps.Slots(IE_SPELL_TYPE_PRIEST, i, int(count));
					if (PreparedPriestBook(p.classRow)) continue;
					for (const ResRef& spell : PriestSpells(mask, alignment, i + 1)) {
						if (!actor.spellbook.KnowSpell(spell, IE_SPELL_TYPE_PRIEST, i)) steps.Learn(spell);
					}
				}
			}
		}

		bool IsName(const std::string& text)
		{
			if (text.empty() || text.size() > 32) return false;
			return std::all_of(text.begin(), text.end(), [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; });
		}

		bool Number(const std::string& text, int low, int high, int& out)
		{
			if (text.empty() || text.size() > 4 || (text.size() > 1 && text[0] == '0')) return false; // canonical: no leading zeros
			int value = 0;
			for (char c : text) {
				if (c < '0' || c > '9') return false;
				value = value * 10 + (c - '0');
			}
			if (value < low || value > high) return false;
			out = value;
			return true;
		}

		std::vector<std::string> Split(const std::string& text, char separator)
		{
			std::vector<std::string> out;
			if (text.empty()) return out;
			size_t at = 0;
			while (true) {
				const size_t next = text.find(separator, at);
				out.push_back(text.substr(at, next == std::string::npos ? std::string::npos : next - at));
				if (next == std::string::npos) break;
				at = next + 1;
			}
			return out;
		}
	}

	bool Choices::operator==(const Choices& other) const
	{
		return profs == other.profs && skills == other.skills;
	}

	std::string Encode(const Choices& choices)
	{
		std::string out = fmt::format("v={}\npf=", ChoicesVersion);
		for (size_t i = 0; i < choices.profs.size(); ++i) {
			out += fmt::format("{}{}:{}", i ? "," : "", choices.profs[i].first, choices.profs[i].second);
		}
		out += "\nsk=";
		for (size_t i = 0; i < choices.skills.size(); ++i) {
			out += fmt::format("{}{}:{}", i ? "," : "", choices.skills[i].first, choices.skills[i].second);
		}
		out += "\n";
		return out;
	}

	bool Decode(const std::string& text, Choices& out, std::string* why)
	{
		out = Choices();
		if (text.size() > MaxChoices) return Fail(why, "choices too long");
		if (text.empty() || text.back() != '\n') return Fail(why, "malformed choices");
		const std::vector<std::string> lines = Split(text.substr(0, text.size() - 1), '\n');
		static const char* keys[] = { "v", "pf", "sk" };
		if (lines.size() != 3) return Fail(why, "malformed choices");
		for (size_t i = 0; i < lines.size(); ++i) {
			const std::string& line = lines[i];
			const size_t eq = line.find('=');
			if (eq == std::string::npos || line.substr(0, eq) != keys[i]) return Fail(why, "malformed choices");
			const std::string value = line.substr(eq + 1);
			if (i == 0) {
				int version = 0;
				if (!Number(value, ChoicesVersion, ChoicesVersion, version)) return Fail(why, "unknown choices version");
				continue;
			}
			const std::vector<std::string> entries = Split(value, ',');
			if (entries.size() > (i == 1 ? MaxProfChoices : MaxSkillChoices)) return Fail(why, "too many choices");
			for (const std::string& entry : entries) {
				const size_t colon = entry.find(':');
				if (colon == std::string::npos) return Fail(why, "malformed choice");
				const std::string name = entry.substr(0, colon);
				int number = 0;
				if (i == 1) {
					int row = 0;
					if (!Number(name, int(ProfsTableOffset), 255, row) || !Number(entry.substr(colon + 1), 0, 5, number)) return Fail(why, "proficiency out of range");
					for (const auto& prof : out.profs) {
						if (prof.first == row) return Fail(why, "a proficiency twice");
					}
					out.profs.emplace_back(row, number);
				} else {
					if (!IsName(name) || !Number(entry.substr(colon + 1), 1, LUSkillsMax, number)) return Fail(why, "skill out of range");
					for (const auto& skill : out.skills) {
						if (skill.first == name) return Fail(why, "a skill twice");
					}
					out.skills.emplace_back(name, number);
				}
			}
		}
		return true;
	}

	bool Supported()
	{
		if (!core || !gamedata) return false;
		if (core->HasFeature(GFFlags::RULES_3ED) || core->HasFeature(GFFlags::PST_STATE_FLAGS)) return false;
		for (const char* table : { "xplevel", "hpclass", "thac0", "profs", "weapprof", "skills", "clskills", "clastext", "classes", "lore" }) {
			if (!HasTable(table)) return false;
		}
		return true;
	}

	bool Offered(const Actor& actor, Offer& out, std::string* why)
	{
		out = Offer();
		Full full;
		if (!Prepare(actor, full, why)) return false;
		out.levels = full.plan.level;
		out.diffs = full.plan.diff;
		out.levelStats = LevelStatsOf(full.plan);
		out.hlaCount = HLACount(full.plan);
		out.profPoints = full.profs.points;
		out.profBase = full.profs.base;
		out.profMax = full.profs.maximum;
		out.skillPoints = full.skills.points;
		out.skills = full.skills.assignable;
		return true;
	}

	bool Check(const Actor& actor, const Choices& choices, std::string* why)
	{
		Full full;
		if (!Prepare(actor, full, why)) return false;
		return CheckChoices(actor, full, choices, why);
	}

	bool Apply(Game& game, Actor& actor, const Choices& choices, std::string* why)
	{
		Full full;
		if (!Prepare(actor, full, why) || !CheckChoices(actor, full, choices, why)) return false;
		const Plan& p = full.plan;
		const SpellSlots slots = NewSpells(p);
		Steps steps(game, actor);

		// OpenLevelUpWindow: saving throws, THAC0, lore and hit points
		const std::array<long, 5> saves = Saves(actor, p);
		for (unsigned int i = 0; i < 5; ++i) {
			steps.Stat(IE_SAVEVSDEATH + i, saves[i]);
		}
		bool better = false;
		const long thac0 = Thaco(actor, p, better);
		if (better) steps.Stat(IE_TOHIT, thac0);
		steps.Stat(IE_LORE, Lore(actor, p));
		if (!p.dual.status || p.level[0] > p.level[1] || p.dual5e) {
			const long gained = HitPoints(actor, p);
			const long oldHP = long(actor.GetBase(IE_MAXHITPOINTS));
			steps.Stat(IE_MAXHITPOINTS, gained + oldHP);
			steps.Stat(IE_HITPOINTS, gained + Mod(actor, IE_HITPOINTS));
		}

		// LevelUpDonePress: LUProfsSelection.ProfsSave
		std::map<int, int> stars = full.profs.base;
		for (const auto& prof : choices.profs) {
			stars[prof.first] = prof.second;
		}
		for (const auto& entry : stars) {
			const unsigned int stat = full.profs.stat[entry.first];
			const long save = (Mod(actor, stat) & 0x38) | entry.second;
			steps.Stat(stat, save);
			if (save) steps.Effect("Proficiency", int(save), int(stat));
		}
		// LUSkillsSelection.SkillsSave
		if (full.skills.save) {
			Table skills("skills");
			for (TableMgr::index_t i = 0; i < skills.Rows(); ++i) {
				const std::string row = skills.RowName(i);
				const unsigned int id = unsigned(skills.Int(i, "ID"));
				long value = 0;
				if (full.skills.chosen) {
					value = long(actor.GetBase(id));
					for (const auto& skill : choices.skills) {
						if (skill.first == row) value += skill.second;
					}
				} else {
					const auto fixed = full.skills.fixed.find(row);
					if (fixed != full.skills.fixed.end()) value = fixed->second;
				}
				if (value > 0) steps.Stat(id, value);
			}
		}
		// the levels
		const std::array<unsigned int, 3> stats = LevelStatsOf(p);
		for (size_t i = 0; i < 3; ++i) {
			steps.Stat(stats[i], p.level[i]);
		}
		SaveNewSpells(steps, p, slots);
		// a dual-class's new class passing the old one gets the old one back
		if (p.dual.status && !Rules().dualClass5e && p.level[0] - p.diff[0] <= p.level[1] && p.level[0] > p.level[1]) {
			ReactivateBaseClass(steps, p);
		}
		return true;
	}

	bool PreviewOf(const Actor& actor, Preview& out, std::string* why)
	{
		Plan p;
		if (!MakePlan(actor, p, why)) return false;
		out.saves = Saves(actor, p);
		bool better = false;
		out.thac0 = Thaco(actor, p, better);
		out.lore = Lore(actor, p);
		return true;
	}

	std::array<int, 3> LevelStatsAfter(const Actor& actor)
	{
		std::array<int, 3> out { int(actor.GetBase(IE_LEVEL)), int(actor.GetBase(IE_LEVEL2)), int(actor.GetBase(IE_LEVEL3)) };
		Plan p;
		if (!MakePlan(actor, p, nullptr)) return out;
		const std::array<unsigned int, 3> stats = LevelStatsOf(p);
		for (size_t i = 0; i < 3; ++i) {
			const size_t at = stats[i] == IE_LEVEL ? 0 : (stats[i] == IE_LEVEL2 ? 1 : 2);
			out[at] = p.level[i];
		}
		return out;
	}
}
}
