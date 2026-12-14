// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The GUI's effects and spells as commands (fork/CLIENT.md §10, the M4 left-overs): proficiencies,
// HLAs, the bard song, tracking, sequencers and contingencies, spell focus and class abilities
// (ApplyEffect, ApplySpell), spontaneous casting and loot consolidation. The host seat may apply
// any effect, as its console can; a peer only what a GUI flow applies, with the parameters that
// flow uses, on a creature it commands, and spells only from what the actor is entitled to
// (its spellbook, the HLA tables of its classes and level, its class ability tables, its
// feats, a sequencer an effect offered it).

#include "ie_feats.h"
#include "ie_stats.h"

#include "CommandVerbs.h"
#include "Effect.h"
#include "EffectQueue.h"
#include "Game.h"
#include "GameData.h"
#include "Interface.h"
#include "Map.h"
#include "SessionLevelUp.h"
#include "Spell.h"
#include "Spellbook.h"
#include "TableMgr.h"
#include "TileMap.h"

#include "GameScript/GameScript.h"
#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"

#include <algorithm>
#include <array>
#include <cctype>

namespace GemRB {

namespace CommandDetail {

	bool PlainResRef(const std::string& name)
	{
		if (name.empty() || name.size() > 8) return false;
		return std::all_of(name.begin(), name.end(), [](char c) {
			return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '#' || c == '!' || c == '$' || c == '@' || c == '-';
		});
	}

	bool PlainResRef(const ResRef& name)
	{
		return PlainResRef(std::string(name.c_str(), name.length()));
	}

	bool ParseEffectText(const std::string& text, EffectText& out)
	{
		out = EffectText();
		size_t start = 0;
		for (int part = 0; part < 4; ++part) {
			size_t end = text.find('\n', start);
			const std::string field = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
			if (part == 0) {
				// an opcode name as effects.ids/the opcode tables spell them ("Sequencer:Store")
				if (field.empty() || field.size() > 64) return false;
				for (char c : field) {
					if (!isalnum(static_cast<unsigned char>(c)) && c != ':' && c != '_' && c != '-' && c != '(' && c != ')') return false;
				}
				out.opcode = field;
			} else if (!field.empty()) {
				if (!PlainResRef(field)) return false;
				ResRef& ref = part == 1 ? out.resource2 : (part == 2 ? out.resource3 : out.source);
				ref = ResRef(field.c_str(), field.size());
			}
			if (end == std::string::npos) return true;
			start = end + 1;
		}
		return false; // more than four lines
	}

	std::string MakeEffectText(const std::string& opcode, const ResRef& resource2, const ResRef& resource3, const ResRef& source)
	{
		std::string text = opcode;
		if (resource2.IsEmpty() && resource3.IsEmpty() && source.IsEmpty()) return text;
		for (const ResRef* ref : { &resource2, &resource3, &source }) {
			text += '\n';
			text.append(ref->c_str(), ref->length());
		}
		return text;
	}

}

namespace {

	using CommandDetail::EffectText;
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

	std::string RefString(const ResRef& ref)
	{
		return std::string(ref.c_str(), ref.length());
	}

	AutoTable Table(const char* name)
	{
		if (!gamedata->Exists(ResRef(name), IE_2DA_CLASS_ID, true)) return nullptr;
		return gamedata->LoadTable(ResRef(name), true);
	}

	// --- the actor's classes and kit as the GUI's tables name them --------------------------

	std::string ClassRowName(ieDword classID)
	{
		for (const char* name : { "clastext", "classes" }) {
			AutoTable table = Table(name);
			if (!table) continue;
			const TableMgr::index_t column = table->GetColumnIndex("CLASSID");
			if (column == TableMgr::npos) continue;
			const TableMgr::index_t row = table->FindTableValue(column, long(classID));
			if (row != TableMgr::npos) return table->GetRowName(row);
		}
		return {};
	}

	// the class row and, for a multiclass ("FIGHTER_MAGE"), its parts
	std::vector<std::string> ClassRows(const Actor* actor)
	{
		std::vector<std::string> rows;
		const std::string name = ClassRowName(actor->GetBase(IE_CLASS));
		if (name.empty()) return rows;
		rows.push_back(name);
		AutoTable classes = Table("clastext");
		if (!classes) classes = Table("classes");
		if (!classes || name.find('_') == std::string::npos) return rows;
		size_t start = 0;
		while (start <= name.size()) {
			const size_t end = std::min(name.find('_', start), name.size());
			const std::string part = name.substr(start, end - start);
			if (!part.empty() && classes->GetRowIndex(part) != TableMgr::npos) rows.push_back(part);
			start = end + 1;
		}
		return rows;
	}

	TableMgr::index_t KitRow(const Actor* actor)
	{
		const TableMgr::index_t row = actor->BaseKitIndex();
		return row == TableMgr::npos ? 0 : row;
	}

	ieDword HighestLevel(const Actor* actor)
	{
		return std::max({ actor->GetBase(IE_LEVEL), actor->GetBase(IE_LEVEL2), actor->GetBase(IE_LEVEL3) });
	}

	// --- HLAs: lu<abbrev>.2da of the actor's classes or kit ---------------------------------

	EffectRef& HLARef()
	{
		static EffectRef ref = { "HLA", -1 };
		return ref;
	}

	// HLA effects with resource ref the actor has, plus those the batch applies before
	unsigned int HLACount(const Actor* actor, const std::string& ref, const std::vector<Command>* earlier)
	{
		if (ref.empty() || ref == "*") return 0;
		const ResRef resource(ref.c_str(), std::min<size_t>(ref.size(), 8));
		unsigned int count = actor->fxqueue.CountEffects(HLARef(), ieDword(-1), ieDword(-1), resource);
		if (!earlier) return count;
		for (const Command& part : *earlier) {
			EffectText parsed;
			if (part.verb != CommandVerb::ApplyEffect || part.ints[0] != int32_t(EffectOp::Apply) || part.actors.empty() || part.actors[0] != actor->GetGlobalID()) continue;
			if (CommandDetail::ParseEffectText(part.text, parsed) && SameName(parsed.opcode, "HLA") && part.resref == resource) ++count;
		}
		return count;
	}

	// the actor's levels 1-3 after the batch's earlier SetStats (a level-up batch sets them first)
	std::array<int, 3> LevelsAfter(const Actor* actor, const std::vector<Command>* earlier)
	{
		static const std::array<unsigned int, 3> stats = { IE_LEVEL, IE_LEVEL2, IE_LEVEL3 };
		std::array<int, 3> levels {};
		for (size_t i = 0; i < stats.size(); ++i) {
			levels[i] = int(actor->GetBase(stats[i]));
		}
		if (!earlier) return levels;
		// a LevelUp opens its batch
		if (CommandDetail::EarlierLevelUp(actor, earlier)) levels = SessionLevelUp::LevelStatsAfter(*actor);
		for (const Command& part : *earlier) {
			if (part.verb != CommandVerb::SetStat || part.actors.size() != 1 || part.actors[0] != actor->GetGlobalID()) continue;
			for (size_t i = 0; i < stats.size(); ++i) {
				if (part.ints[0] == int32_t(stats[i])) levels[i] = part.ints[1];
			}
		}
		return levels;
	}

	int HighestLevelAfter(const Actor* actor, const std::vector<Command>* earlier)
	{
		const std::array<int, 3> levels = LevelsAfter(actor, earlier);
		return std::max({ levels[0], levels[1], levels[2] });
	}

	// whether a 5e per-class level is being taken or was: LevelUp.py offers no HLAs then
	bool PerClassLevels(const Actor* actor, const std::vector<Command>* earlier)
	{
		if (actor->CurrentClassLevels5e().Taken().size() > 1) return true;
		if (!earlier) return false;
		return std::any_of(earlier->begin(), earlier->end(), [actor](const Command& part) {
			return part.verb == CommandVerb::TakeClassLevel && part.actors.size() == 1 && part.actors[0] == actor->GetGlobalID();
		});
	}

	/**
	 * The HLAs the actor's levels allow in all (LevelUp.py, lunumab.2da): every level of each class
	 * from FIRST_LEVEL up (a multiclass's MULTI<n><CLASS> rows, all classes past it), divided by the
	 * class's RATE. LevelUp.py counts per level-up and rounds down each time, so the sum of what it
	 * offered never exceeds this. A dual-class counts as its better single class at its highest
	 * level (an upper bound). -1: no lunumab.2da (no HLAs in the game: the per-pick rules alone).
	 */
	int HLAAllowance(const Actor* actor, const std::vector<Command>* earlier)
	{
		AutoTable table = Table("lunumab");
		if (!table) return -1;
		if (PerClassLevels(actor, earlier)) return 0;
		const std::vector<std::string> rows = ClassRows(actor);
		if (rows.empty()) return 0;
		const std::array<int, 3> levels = LevelsAfter(actor, earlier);
		const auto field = [&table](const std::string& row, const char* column) {
			const TableMgr::index_t at = table->GetRowIndex(row);
			const TableMgr::index_t col = table->GetColumnIndex(StringView(column));
			if (at == TableMgr::npos || col == TableMgr::npos) return -1;
			return table->QueryFieldSigned<int>(at, col);
		};
		const auto single = [&field](const std::string& row, int level) {
			const int first = field(row, "FIRST_LEVEL");
			const int rate = field(row, "RATE");
			if (first <= 0 || rate <= 0 || level < first) return 0;
			return (level - first + 1) / rate;
		};
		const int highest = std::max({ levels[0], levels[1], levels[2] });
		if (rows.size() == 1) return single(rows[0], highest);
		if (actor->IsDualClassed()) {
			int best = 0;
			for (size_t i = 1; i < rows.size(); ++i) {
				best = std::max(best, single(rows[i], highest));
			}
			return best;
		}
		const int rate = field(rows[0], "RATE");
		if (rate <= 0) return 0;
		const size_t parts = rows.size() - 1;
		int total = 0;
		for (size_t i = 0; i < parts && i < levels.size(); ++i) {
			const int first = field("MULTI" + std::to_string(parts) + rows[i + 1], "FIRST_LEVEL");
			if (first <= 0 || levels[i] < first) return 0;
			total += levels[i] - first + 1;
		}
		return total / rate;
	}

	// all HLA effects of the actor and the batch's earlier ones
	unsigned int HLATotal(const Actor* actor, const std::vector<Command>* earlier)
	{
		unsigned int count = actor->fxqueue.CountEffects(HLARef(), ieDword(-1), ieDword(-1));
		if (!earlier) return count;
		for (const Command& part : *earlier) {
			EffectText parsed;
			if (part.verb != CommandVerb::ApplyEffect || part.ints[0] != int32_t(EffectOp::Apply) || part.actors.empty() || part.actors[0] != actor->GetGlobalID()) continue;
			if (CommandDetail::ParseEffectText(part.text, parsed) && SameName(parsed.opcode, "HLA")) ++count;
		}
		return count;
	}

	// whether ref is an HLA the actor may take now (LUHLASelection.GetHLAs' rules)
	bool HLAEntitled(const Actor* actor, const ResRef& ref, const std::vector<Command>* earlier, std::string* reason)
	{
		AutoTable abbreviations = Table("luabbr");
		if (!abbreviations) return Refuse(reason, "no HLA tables");
		std::vector<std::string> rows = ClassRows(actor);
		AutoTable kits = Table("kitlist");
		const TableMgr::index_t kit = KitRow(actor);
		if (kits && kit) {
			const TableMgr::index_t column = kits->GetColumnIndex("ROWNAME");
			if (column != TableMgr::npos) rows.push_back(kits->QueryField(kit, column));
		}
		const int level = HighestLevelAfter(actor, earlier);
		const std::string wanted = RefString(ref);
		for (const std::string& row : rows) {
			const TableMgr::index_t at = abbreviations->GetRowIndex(row);
			if (at == TableMgr::npos) continue;
			const std::string abbrev = abbreviations->QueryField(at, 0);
			if (abbrev.empty() || abbrev.size() > 6 || !PlainResRef(abbrev)) continue;
			AutoTable hlas = Table(("lu" + abbrev).c_str());
			if (!hlas || hlas->GetColumnCount() < 8) continue;
			for (TableMgr::index_t j = 0; j < hlas->GetRowCount(); ++j) {
				const std::string& ability = hlas->QueryField(j, 0);
				if (ability == "*") break;
				if (ability.size() < 4 || !SameName(ability.substr(3), wanted)) continue;
				if (hlas->QueryFieldSigned<int>(j, 3) > level || hlas->QueryFieldSigned<int>(j, 4) < level) {
					return Refuse(reason, "HLA not for this level");
				}
				// the GUI's alignment rule, as it reads
				const std::string& align = hlas->GetColumnCount() > 8 ? hlas->QueryField(j, 8) : std::string();
				const ieDword alignment = actor->GetStat(IE_ALIGNMENT);
				if ((align == "ALL_EVIL" && alignment < 6) || (align == "ALL_GOOD" && alignment > 2)) {
					return Refuse(reason, "HLA not for this alignment");
				}
				if (int(HLACount(actor, wanted, earlier)) >= hlas->QueryFieldSigned<int>(j, 5)) {
					return Refuse(reason, "HLA taken as often as allowed");
				}
				const std::string& excluded = hlas->QueryField(j, 7);
				if (excluded != "*" && excluded.size() > 3 && HLACount(actor, excluded.substr(3), earlier)) {
					return Refuse(reason, "HLA excluded by another");
				}
				const std::string& prerequisite = hlas->QueryField(j, 6);
				if (prerequisite != "*" && (prerequisite.size() <= 3 || !HLACount(actor, prerequisite.substr(3), earlier))) {
					return Refuse(reason, "HLA prerequisite missing");
				}
				return true;
			}
		}
		return Refuse(reason, "not an HLA of the actor's classes");
	}

	// --- class abilities: the ABILITIES tables of clskills.2da and kitlist.2da -------------

	// prefix "AP_" (applied) or "GA_" (gained: learnt as an innate; SPIN entries count as GA_)
	bool ClassAbility(const Actor* actor, const ResRef& ref, bool anyLevel, const char* prefix = "AP_")
	{
		std::vector<std::string> tables;
		if (AutoTable skills = Table("clskills")) {
			const TableMgr::index_t column = skills->GetColumnIndex("ABILITIES");
			for (const std::string& row : ClassRows(actor)) {
				const TableMgr::index_t at = skills->GetRowIndex(row);
				if (column != TableMgr::npos && at != TableMgr::npos) tables.push_back(skills->QueryField(at, column));
			}
		}
		AutoTable kits = Table("kitlist");
		const TableMgr::index_t kit = KitRow(actor);
		if (kits && kit) {
			const TableMgr::index_t column = kits->GetColumnIndex("ABILITIES");
			if (column != TableMgr::npos) tables.push_back(kits->QueryField(kit, column));
		}
		const std::string wanted = prefix + RefString(ref);
		const bool spin = SameName(prefix, "GA_") && ref.length() > 4 && SameName(RefString(ref).substr(0, 4), "SPIN");
		const TableMgr::index_t level = anyLevel ? TableMgr::npos : TableMgr::index_t(HighestLevel(actor));
		for (const std::string& name : tables) {
			if (!PlainResRef(name)) continue;
			AutoTable table = Table(name.c_str());
			if (!table) continue;
			for (TableMgr::index_t row = 0; row < table->GetRowCount(); ++row) {
				const TableMgr::index_t columns = std::min(table->GetColumnCount(row), level);
				for (TableMgr::index_t col = 0; col < columns; ++col) {
					const std::string& entry = table->QueryField(row, col);
					if (SameName(entry, wanted) || (spin && SameName(entry, RefString(ref)))) return true;
				}
			}
		}
		return false;
	}

	// iwd2 feats with a spell payload (IDLUCommon.LearnFeatInnates): FEATxx for feat xx the actor has
	bool FeatSpell(const Actor* actor, const ResRef& ref)
	{
		const std::string name = RefString(ref);
		if (name.size() != 6 || !SameName(name.substr(0, 4), "FEAT") || !isxdigit(static_cast<unsigned char>(name[4])) || !isxdigit(static_cast<unsigned char>(name[5]))) {
			return false;
		}
		const unsigned long feat = std::stoul(name.substr(4), nullptr, 16);
		return feat < unsigned(Feat::count) && actor->HasFeat(Feat(feat));
	}

	// --- the individual GUI effects ---------------------------------------------------------

	bool NoResources(const Command& cmd, const EffectText& text)
	{
		return cmd.resref.IsEmpty() && text.resource2.IsEmpty() && text.resource3.IsEmpty() && text.source.IsEmpty();
	}

	bool ProficiencyStat(int32_t stat)
	{
		return stat >= IE_PROFICIENCYBASTARDSWORD && stat <= IE_PROFICIENCYCLUB;
	}

	// the known songs as Spellbook.GetKnownSpells lists them, of both song book types
	bool BardSong(Actor* actor, int32_t index, const ResRef& song)
	{
		const Spellbook& book = actor->spellbook;
		for (int type : { int(IE_SPELL_TYPE_SONG), int(IE_IWD2_SPELL_SONG) }) {
			if (type >= book.GetTypes()) continue;
			std::vector<ResRef> songs;
			for (unsigned int level = 0; level < book.GetSpellLevelCount(type) && level < 9; ++level) {
				for (unsigned int i = 0; i < book.GetKnownSpellsCount(type, level); ++i) {
					auto known = book.GetKnownSpell(type, level, i);
					if (known && std::find(songs.begin(), songs.end(), known->SpellResRef) == songs.end()) songs.push_back(known->SpellResRef);
				}
			}
			if (index >= 0 && size_t(index) < songs.size() && songs[size_t(index)] == song) return true;
		}
		return false;
	}

	TableMgr::index_t RowCount(const char* name, TableMgr::index_t fallback)
	{
		AutoTable table = Table(name);
		return table ? table->GetRowCount() : fallback;
	}

	// a sequencer or contingency the actor was offered (fx_create_spell_sequencer,
	// fx_create_contingency): its source, its spells memorised and of a level it takes
	bool CheckSequencer(const Game& game, Actor* actor, const Command& cmd, const EffectText& text, bool sequencer, std::string* reason)
	{
		const Game::SequencerOffer* offer = game.GetSequencerOffer(actor->GetGlobalID());
		if (!offer || text.source.IsEmpty() || offer->source != text.source) return Refuse(reason, "no sequencer offered");
		if (((offer->param2 >> 16) == 2) != sequencer) return Refuse(reason, "not that kind of sequencer");
		if (cmd.ints[3] != FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES) return Refuse(reason, "timing");
		if (sequencer) {
			if (cmd.ints[1] || cmd.ints[2]) return Refuse(reason, "sequencer parameters");
		} else {
			const ieDword target = (offer->param2 >> 16) & 0xFF;
			if (cmd.ints[1] < 0 || TableMgr::index_t(cmd.ints[1]) >= RowCount("conttarg", 2) || (target == 1 && cmd.ints[1] > 1)) {
				return Refuse(reason, "contingency target");
			}
			if (cmd.ints[2] < 0 || TableMgr::index_t(cmd.ints[2]) >= RowCount("contcond", 16)) return Refuse(reason, "contingency condition");
		}
		const size_t count = std::min<size_t>(offer->param2 & 0xFF, 3);
		const std::array<ResRef, 3> spells = { cmd.resref, text.resource2, text.resource3 };
		size_t used = 0;
		for (size_t i = 0; i < spells.size(); ++i) {
			if (spells[i].IsEmpty()) continue;
			if (i != used) return Refuse(reason, "sequencer spells with a gap");
			++used;
			const Spell* spell = gamedata->GetSpell(spells[i], true);
			if (!spell) return Refuse(reason, "no such spell");
			const bool fits = spell->SpellLevel >= 1 && spell->SpellLevel <= offer->level && (spell->SpellType == IE_SPL_WIZARD || spell->SpellType == IE_SPL_PRIEST);
			gamedata->FreeSpell(spell, spells[i], false);
			if (!fits) return Refuse(reason, "spell does not fit the sequencer");
			// memorised and ready, once per use (the effect depletes them)
			const auto uses = size_t(std::count(spells.begin(), spells.end(), spells[i]));
			if (actor->spellbook.GetMemorizedSpellsCount(spells[i], -1, true) < uses) return Refuse(reason, "sequencer spell not memorised");
		}
		if (used == 0 || used > count) return Refuse(reason, "sequencer spell count");
		return true;
	}

	bool CheckApply(const Game& game, Actor* actor, const Command& cmd, const EffectText& text, const std::vector<Command>* earlier, std::string* reason)
	{
		const int32_t p1 = cmd.ints[1];
		const int32_t p2 = cmd.ints[2];
		const int32_t timing = cmd.ints[3];
		const std::string& op = text.opcode;
		if (SameName(op, "Proficiency")) { // LUProfsSelection, LevelUp
			if (!ProficiencyStat(p2) || p1 < 0 || p1 > 0x3f || !NoResources(cmd, text) || timing != FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES) {
				return Refuse(reason, "proficiency out of range");
			}
			// where the simulation computes level-ups, no more stars than the actor has (the GUI reapplies them)
			if (!CommandDetail::LevelUpStatsBounded(actor) && ieDword(p1) > actor->GetBase(ieDword(p2))) return Refuse(reason, "a level-up's gains come from the LevelUp command");
			if ((p1 & 7) > 5 || ((p1 >> 3) & 7) > 5) return Refuse(reason, "proficiency out of range");
			return true;
		}
		if (SameName(op, "HLA")) { // LUHLASelection: the count of the ability picked so far
			if (p1 < 0 || p1 > 99 || p2 != 0 || !text.resource2.IsEmpty() || !text.resource3.IsEmpty() || !text.source.IsEmpty() || timing != FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES) {
				return Refuse(reason, "HLA parameters");
			}
			if (!HLAEntitled(actor, cmd.resref, earlier, reason)) return false;
			if (SessionLevelUp::Supported() && !PerClassLevels(actor, earlier)) {
				// the HLAs of the level-up that opens the batch (LevelUp.py's HLACount)
				const Command* levelUp = CommandDetail::EarlierLevelUp(actor, earlier);
				SessionLevelUp::Offer offer;
				if (!levelUp || !SessionLevelUp::Offered(*actor, offer, nullptr)) return Refuse(reason, "HLAs come with a level-up");
				int picked = 0;
				for (const Command& part : *earlier) {
					EffectText parsed;
					if (part.verb != CommandVerb::ApplyEffect || part.ints[0] != int32_t(EffectOp::Apply) || part.actors.size() != 1 || part.actors[0] != actor->GetGlobalID()) continue;
					if (CommandDetail::ParseEffectText(part.text, parsed) && SameName(parsed.opcode, "HLA")) ++picked;
				}
				if (picked >= offer.hlaCount) return Refuse(reason, "no HLA picks left");
			}
			// the total the levels allow (LevelUp.py's HLACount summed over the level-ups)
			const int allowance = HLAAllowance(actor, earlier);
			if (allowance >= 0 && int(HLATotal(actor, earlier)) >= allowance) return Refuse(reason, "no HLA picks left");
			return true;
		}
		if (SameName(op, "ChangeBardSong")) { // ActionsWindow.SelectBardSong
			if (p1 != 0 || timing != FX_DURATION_INSTANT_PERMANENT || !text.resource2.IsEmpty() || !text.resource3.IsEmpty() || !text.source.IsEmpty()) {
				return Refuse(reason, "bard song parameters");
			}
			if (!BardSong(actor, p2, cmd.resref)) return Refuse(reason, "not a song the actor knows");
			return true;
		}
		if (SameName(op, "Reveal:Tracks")) { // ActionsWindow.ActionWildernessPressed
			if (p1 != 0 || p2 != 0 || !NoResources(cmd, text) || timing != FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES) return Refuse(reason, "tracking parameters");
			return true;
		}
		if (SameName(op, "Sequencer:Store")) return CheckSequencer(game, actor, cmd, text, true, reason); // GUIMG.ContingencyOk
		if (SameName(op, "CastSpellOnCondition")) return CheckSequencer(game, actor, cmd, text, false, reason);
		if (SameName(op, "SpellFocus")) { // iwd2 IDLUCommon.SetSpellFocus
			if (timing != FX_DURATION_INSTANT_PERMANENT || !cmd.resref.IsEmpty() || !text.resource2.IsEmpty() || !text.resource3.IsEmpty() || !SameName(RefString(text.source), "SPLFOCUS")) {
				return Refuse(reason, "spell focus parameters");
			}
			AutoTable focus = Table("splfocus");
			if (!focus || p2 < 0 || TableMgr::index_t(p2) >= focus->GetRowCount()) return Refuse(reason, "spell focus school");
			const TableMgr::index_t statColumn = focus->GetColumnIndex("STAT");
			if (statColumn == TableMgr::npos) return Refuse(reason, "spell focus table");
			const ieDword stat = core->TranslateStat(focus->QueryField(TableMgr::index_t(p2), statColumn));
			const ieDword column = stat < MAX_STATS ? actor->GetStat(stat) : 0;
			if (!column || column >= focus->GetColumnCount() || p1 != focus->QueryFieldSigned<int32_t>(TableMgr::index_t(p2), column)) {
				return Refuse(reason, "spell focus bonus");
			}
			return true;
		}
		return Refuse(reason, "effect not allowed: " + op);
	}

	bool CheckDispel(const Command& cmd, const EffectText& text, std::string* reason)
	{
		const int32_t p2 = cmd.ints[2];
		if (!NoResources(cmd, text)) return Refuse(reason, "dispel takes no resources");
		if (SameName(text.opcode, "Proficiency")) { // LUProfsSelection
			return ProficiencyStat(p2) ? true : Refuse(reason, "proficiency out of range");
		}
		if (SameName(text.opcode, "CastSpellOnCondition")) { // GUIMG: a contingency's condition
			return p2 >= 0 && p2 <= 0xFFFF ? true : Refuse(reason, "contingency condition");
		}
		if (SameName(text.opcode, "SpellFocus")) { // iwd2 IDLUCommon
			return p2 >= 0 && TableMgr::index_t(p2) < RowCount("splfocus", 0) ? true : Refuse(reason, "spell focus school");
		}
		return Refuse(reason, "dispel not allowed: " + text.opcode);
	}

}

namespace CommandDetail {

	bool ClassAbilityEntitled(const Actor* actor, const ResRef& ref, bool gained)
	{
		return ClassAbility(actor, ref, false, gained ? "GA_" : "AP_");
	}

	bool HLAEntitledNow(const Actor* actor, const ResRef& ref, const std::vector<Command>* earlier, std::string* reason)
	{
		return HLAEntitled(actor, ref, earlier, reason);
	}

	std::vector<std::string> ActorClassRows(const Actor* actor)
	{
		return ClassRows(actor);
	}

	std::string ClassRowName(ieDword classID)
	{
		return ::GemRB::ClassRowName(classID);
	}

	int LevelDue(const Actor* actor, ieDword xp)
	{
		AutoTable table = Table("xplevel");
		if (!table || !table->GetColumnCount()) return -1;
		const std::vector<std::string> rows = ClassRows(actor);
		if (rows.empty()) return -1;
		const TableMgr::index_t columns = table->GetColumnCount();
		int due = 0;
		// a multi- or dual-class: its classes' rows (the XP share is at most all of it)
		for (size_t i = rows.size() > 1 ? 1 : 0; i < rows.size(); ++i) {
			const TableMgr::index_t row = table->GetRowIndex(rows[i]);
			if (row == TableMgr::npos) return -1; // a table this rule does not understand
			// LUCommon.GetNextLevelFromExp
			int level = int(columns);
			for (TableMgr::index_t column = 1; column < columns; ++column) {
				if (int64_t(xp) < int64_t(table->QueryFieldSigned<int>(row, column))) {
					level = int(column);
					break;
				}
			}
			due = std::max(due, level);
		}
		return due;
	}

	bool CheckPeerEffect(const Game& game, const Command& cmd, const std::vector<Command>* earlier, std::string* reason)
	{
		Actor* actor = cmd.actors.empty() ? nullptr : FindCommandable(game, cmd.actors[0]);
		if (!actor) return Refuse(reason, "no such commandable actor");
		if (cmd.actors.size() != 1 || cmd.target) return Refuse(reason, "one actor, no target");
		if (!cmd.resref.IsEmpty() && !PlainResRef(cmd.resref)) return Refuse(reason, "resource name");
		switch (EffectOp(cmd.ints[0])) {
			case EffectOp::Apply:
			case EffectOp::Dispel:
				{
					EffectText text;
					if (!ParseEffectText(cmd.text, text)) return Refuse(reason, "malformed effect");
					return EffectOp(cmd.ints[0]) == EffectOp::Apply ? CheckApply(game, actor, cmd, text, earlier, reason) : CheckDispel(cmd, text, reason);
				}
			case EffectOp::RemoveBySource:
				// GUICommon.RemoveClassAbility (dual-classing): a class ability the actor's tables list
				if (!cmd.text.empty() || cmd.resref.IsEmpty() || !ClassAbility(actor, cmd.resref, true)) {
					return Refuse(reason, "not a class ability of the actor");
				}
				return true;
			case EffectOp::Count:
				break;
		}
		return Refuse(reason, "unknown effect operation");
	}

	bool IsHLAPick(const Command* next, const Actor* actor, const ResRef& ref)
	{
		if (!next || !actor || next->verb != CommandVerb::ApplyEffect || next->ints[0] != int32_t(EffectOp::Apply)) return false;
		if (next->actors.size() != 1 || next->actors[0] != actor->GetGlobalID() || next->resref != ref) return false;
		EffectText parsed;
		return ParseEffectText(next->text, parsed) && SameName(parsed.opcode, "HLA");
	}

	bool CheckPeerApplySpell(const Game& game, const Command& cmd, const std::vector<Command>* earlier, std::string* reason, const Command* next)
	{
		Actor* actor = cmd.actors.empty() ? nullptr : FindCommandable(game, cmd.actors[0]);
		if (!actor || cmd.resref.IsEmpty() || !PlainResRef(cmd.resref)) return Refuse(reason, "spell not available to the actor");
		// the caster is the actor itself (a temple's cure is a store command)
		if (cmd.target && cmd.target != actor->GetGlobalID()) return Refuse(reason, "another caster");
		// an innate it has (the action bar), an HLA or class ability it is due, a feat's spell
		if (actor->spellbook.HaveSpell(cmd.resref, 0) || actor->spellbook.KnowSpell(cmd.resref)) return true;
		if (ClassAbility(actor, cmd.resref, false) || FeatSpell(actor, cmd.resref)) return true;
		// an HLA: with its HLA effect next, which counts the pick against the levels' allowance
		std::string why;
		if (IsHLAPick(next, actor, cmd.resref) && HLAEntitled(actor, cmd.resref, earlier, &why)) return true;
		return Refuse(reason, "spell not available to the actor");
	}

	int ApplyEffectCommand(Game& game, const Command& cmd, bool& applied)
	{
		if (cmd.actors.empty()) return 0;
		// the host may name any creature (iwd2 gives NPCs their feats); a peer was checked
		Actor* actor = cmd.seat == game.GetCommandQueue().hostSeat ? game.GetActorByGlobalID(cmd.actors[0]) : FindCommandable(game, cmd.actors[0]);
		if (!actor || (!cmd.resref.IsEmpty() && !PlainResRef(cmd.resref))) return 0;
		switch (EffectOp(cmd.ints[0])) {
			case EffectOp::Apply:
				{
					EffectText text;
					if (!ParseEffectText(cmd.text, text)) return 0;
					EffectRef ref = { text.opcode.c_str(), -1 };
					auto fx = EffectQueue::CreateEffect(ref, ieDword(cmd.ints[1]), ieDword(cmd.ints[2]), ieWord(cmd.ints[3]));
					if (!fx) {
						Log(ERROR, "Command", "Invalid effect name: {}", text.opcode);
						return 0;
					}
					fx->Resource = cmd.resref;
					fx->Resource2 = text.resource2;
					fx->Resource3 = text.resource3;
					fx->SourceRef = text.source;
					// the GUI's mark (sequencers deplete their spells on it)
					fx->Parameter3 = 1;
					core->ApplyEffect(std::move(fx), actor, actor);
					if (SameName(text.opcode, "Sequencer:Store") || SameName(text.opcode, "CastSpellOnCondition")) {
						game.ClearSequencerOffer(actor->GetGlobalID());
					}
					break;
				}
			case EffectOp::Dispel:
				{
					EffectText text;
					if (!ParseEffectText(cmd.text, text)) return 0;
					EffectRef ref = { text.opcode.c_str(), -1 };
					if (EffectQueue::ResolveEffect(ref) < 0) return 0;
					actor->fxqueue.RemoveAllEffectsWithParam(ref, ieDword(cmd.ints[2]));
					break;
				}
			case EffectOp::RemoveBySource:
				if (cmd.resref.IsEmpty()) return 0;
				actor->fxqueue.RemoveAllEffects(cmd.resref);
				break;
			default:
				return 0;
		}
		applied = true;
		return 1;
	}

	// --- spontaneous casting and loot (ActionsWindow) -----------------------------------------

	bool CheckSpontaneousCast(const Game& game, const Command& cmd, std::string* reason)
	{
		const Actor* actor = cmd.actors.size() == 1 ? FindCommandable(game, cmd.actors[0]) : nullptr;
		if (!actor) return Refuse(reason, "no such commandable actor");
		const Spellbook& book = actor->spellbook;
		const int type = cmd.ints[0];
		if (type < 0 || type >= book.GetTypes()) return Refuse(reason, "spell book type");
		if (cmd.ints[1] < 0 || unsigned(cmd.ints[1]) >= book.GetSpellLevelCount(type)) return Refuse(reason, "spell level");
		if (!PlainResRef(cmd.resref) || !PlainResRef(cmd.text)) return Refuse(reason, "spell names");
		const ResRef replacement(cmd.text.c_str());
		const unsigned int level = unsigned(cmd.ints[1]);
		// the replacement known and the original memorised and ready, both at that level of that book
		bool known = false;
		for (unsigned int i = 0; i < book.GetKnownSpellsCount(type, level) && !known; ++i) {
			auto ks = book.GetKnownSpell(type, level, i);
			known = ks && ks->SpellResRef == replacement;
		}
		if (!known) return Refuse(reason, "replacement not known at that level");
		for (unsigned int i = 0; i < book.GetMemorizedSpellsCount(type, level, false); ++i) {
			const CREMemorizedSpell* ms = book.GetMemorizedSpell(type, level, i);
			if (ms && ms->Flags && ms->SpellResRef == cmd.resref) return true;
		}
		return Refuse(reason, "no such ready memorisation");
	}

	int ApplyPrepareSpontaneousCast(Game& game, const Command& cmd, bool& applied)
	{
		if (!CheckSpontaneousCast(game, cmd, nullptr)) return 0;
		Actor* actor = FindCommandable(game, cmd.actors[0]);
		// deplete the original memorisation; the GUI then casts the replacement by name
		applied = actor->spellbook.UnmemorizeSpell(cmd.resref, true, 2);
		return applied ? 1 : 0;
	}

	int PredictPrepareSpontaneousCast(const Game& game, const Command& cmd)
	{
		return CheckSpontaneousCast(game, cmd, nullptr) ? 1 : 0;
	}

	bool ApplyConsolidateLoot(Game& game, const Command& cmd)
	{
		Actor* actor = cmd.actors.size() == 1 ? FindCommandable(game, cmd.actors[0]) : nullptr;
		Map* map = actor ? actor->GetCurrentArea() : nullptr;
		if (!map) return false;
		// the explored piles (the fog of war is simulation state) come to the actor's feet
		map->MoveVisibleGroundPiles(actor->Pos);
		Container* pile = map->GetPile(actor->Pos);
		core->SetCurrentContainer(actor, pile);
		actor->CommandActor(GenerateAction("UseContainer()"));
		return true;
	}
}

}
