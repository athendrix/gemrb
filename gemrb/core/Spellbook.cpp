// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Spellbook.h"

#include "ActorMgr.h"
#include "DetMath.h"
#include "GameData.h"
#include "Interface.h"
#include "PluginMgr.h"
#include "Rules5e.h"
#include "Spell.h"

#include "Logging/Logging.h"
#include "Scriptable/Actor.h"

#include <algorithm>

namespace GemRB {

static bool SBInitialized = false;
static int NUM_BOOK_TYPES = 3;
static bool IWD2Style = false;

//spell header-->spell book type conversion (iwd2 is different)
static const ieWord spelltypes[NUM_SPELL_TYPES] = {
	IE_SPELL_TYPE_INNATE, IE_SPELL_TYPE_WIZARD, IE_SPELL_TYPE_PRIEST,
	IE_SPELL_TYPE_WIZARD, IE_SPELL_TYPE_INNATE, IE_SPELL_TYPE_SONG
};

Spellbook::Spellbook()
{
	if (!SBInitialized) {
		InitializeSpellbook();
	}
	spells.resize(NUM_BOOK_TYPES);

	if (IWD2Style) {
		innate = 1 << IE_IWD2_SPELL_INNATE;
	} else {
		innate = 1 << IE_SPELL_TYPE_INNATE;
	}
}

void Spellbook::InitializeSpellbook()
{
	if (!SBInitialized) {
		SBInitialized = true;
		if (core->HasFeature(GFFlags::HAS_SPELLLIST)) {
			NUM_BOOK_TYPES = NUM_IWD2_SPELLTYPES; //iwd2 spell types
			IWD2Style = true;
		} else {
			NUM_BOOK_TYPES = NUM_SPELLTYPES; //bg/pst/iwd1 spell types
			if (core->HasFeature(GFFlags::IWD_MAP_DIMENSIONS)) NUM_BOOK_TYPES++; // make iwd songs full members
			IWD2Style = false;
		}
	}
}

void Spellbook::ReleaseMemory()
{
	SBInitialized = false;
}

Spellbook::~Spellbook()
{
	ClearSpellInfo();
}

void Spellbook::CopyFrom(const Actor* source)
{
	if (!source) {
		return;
	}

	// clear it first
	spells.clear();
	spells.resize(NUM_BOOK_TYPES);
	ClearSpellInfo();

	// ees exclude some spells
	auto CannotCopy = [](const ResRef& spellRef) {
		return gamedata->GetSpecialSpell(spellRef) & SpecialSpell::NoClone;
	};
	const Spellbook& wikipedia = source->spellbook;

	for (int t = 0; t < NUM_BOOK_TYPES; t++) {
		for (const auto& wm : wikipedia.spells[t]) {
			unsigned int k;
			auto sm = MakeHolder<CRESpellMemorization>();
			spells[t].push_back(sm);
			sm->Level = wm->Level;
			sm->SlotCount = wm->SlotCount;
			sm->SlotCountWithBonus = wm->SlotCountWithBonus;
			sm->Type = wm->Type;
			for (k = 0; k < wm->knownSpells.size(); k++) {
				if (CannotCopy(wm->knownSpells[k]->SpellResRef)) continue;
				sm->knownSpells.emplace_back(wm->knownSpells[k]);
			}
			for (k = 0; k < wm->memorizedSpells.size(); k++) {
				if (CannotCopy(wm->memorizedSpells[k]->SpellResRef)) continue;
				sm->memorizedSpells.emplace_back(wm->memorizedSpells[k]);
			}
		}
	}

	sorcerer = wikipedia.sorcerer;
}

//ITEM, SPPR, SPWI, SPIN, SPCL
const int sections[] = { 3, 0, 1, 2, 2 };
// domain spells are of all types, so look them up in all cases
// ignore songs and shapes altogether
const int arcanetypes[] = { IE_IWD2_SPELL_BARD, IE_IWD2_SPELL_SORCERER, IE_IWD2_SPELL_WIZARD, IE_IWD2_SPELL_DOMAIN };
const int divinetypes[] = { IE_IWD2_SPELL_CLERIC, IE_IWD2_SPELL_DRUID, IE_IWD2_SPELL_PALADIN, IE_IWD2_SPELL_RANGER, IE_IWD2_SPELL_DOMAIN };
const int* const alltypes[2] = { divinetypes, arcanetypes };

int inline GetType(int spellid, unsigned int& bookcount, int& idx)
{
	int type = spellid / 1000;
	if (type > 4) {
		return -1;
	}
	if (IWD2Style) {
		if (type == 1) {
			// check divine
			idx = 0;
			bookcount = sizeof(divinetypes) / sizeof(int);
		} else if (type == 2) {
			// check arcane
			idx = 1;
			bookcount = sizeof(arcanetypes) / sizeof(int);
		} else if (type == 3) {
			type = IE_IWD2_SPELL_INNATE;
		}
	} else {
		type = sections[type];
		if (type >= NUM_BOOK_TYPES) {
			return -1;
		}
	}
	return type;
}

//flags bits
// 1 - unmemorize it
bool Spellbook::HaveSpell(int spellid, ieDword flags)
{
	int idx = -1;
	unsigned int bookcount;
	int type = GetType(spellid, bookcount, idx);
	if (type == -1) {
		return false;
	}

	spellid = spellid % 1000;

	if (idx == -1) {
		return HaveSpell(spellid, type, flags);
	} else {
		for (unsigned int book = 0; book < bookcount; book++) {
			if (HaveSpell(spellid, alltypes[idx][book], flags)) {
				return true;
			}
		}
	}
	return false;
}
bool Spellbook::HaveSpell(int spellid, int type, ieDword flags)
{
	unsigned int count = GetSpellLevelCount(type);
	for (unsigned int j = 0; j < count; j++) {
		auto sm = spells[type][j];
		const bool freePrepared = FreePrepared(type);
		for (const auto& ms : sm->memorizedSpells) {
			if (!ms->Flags && !freePrepared) continue;
			if (atoi(ms->SpellResRef.c_str() + 4) != spellid) continue;
			if (freePrepared) {
				// a prepared spell: castable while a slot of its level or higher is ready; a cast spends its level's
				// (Combat5e::CastPrepared spends a higher one)
				if (!(flags & HS_DEPLETE)) {
					if (ReadySlotsFrom(type, j) > 0) return true;
					break;
				}
				if (DepleteLevelCharge(type, j)) return true;
				break;
			}

			if (!(flags & HS_DEPLETE)) return true;

			if (DepleteSpell(ms.get()) && (sorcerer & (1 << type))) {
				DepleteLevel(std::move(sm), ms->SpellResRef);
			}
			return true;
		}
	}
	return false;
}

//returns count of memorized spells of a given name/type
int Spellbook::CountSpells(const ResRef& resref, unsigned int type, int flag) const
{
	int i = type;
	int max = i + 1;
	int count = 0;

	if (resref.IsEmpty()) {
		return 0;
	}

	if (type == 0xffffffff) {
		i = 0;
		max = NUM_BOOK_TYPES;
	}

	while (i < max) {
		for (const auto& spellMemo : spells[i]) {
			for (const auto& spell : spellMemo->memorizedSpells) {
				if (spell->SpellResRef != resref) continue;

				if (flag || spell->Flags) {
					count++;
				}
			}
		}
		i++;
	}
	return count;
}

bool Spellbook::KnowSpell(int spellid) const
{
	int idx = -1;
	unsigned int bookcount;
	int type = GetType(spellid, bookcount, idx);
	if (type == -1) {
		return false;
	}
	spellid = spellid % 1000;

	if (idx == -1) {
		return KnowSpell(spellid, type);
	} else {
		for (unsigned int book = 0; book < bookcount; book++) {
			if (KnowSpell(spellid, alltypes[idx][book])) {
				return true;
			}
		}
	}
	return false;
}

bool Spellbook::KnowSpell(int spellid, int type) const
{
	for (unsigned int j = 0; j < GetSpellLevelCount(type); j++) {
		const CRESpellMemorization* sm = spells[type][j].get();
		for (const auto& knownSpell : sm->knownSpells) {
			if (atoi(knownSpell->SpellResRef.c_str() + 4) == spellid) {
				return true;
			}
		}
	}
	return false;
}

//if resref=="" then it is a knownanyspell
bool Spellbook::KnowSpell(const ResRef& resref, int type, int level) const
{
	auto SubKnowSpell = [&](int i) {
		for (const auto& spellMemo : spells[i]) {
			for (const auto& knownSpell : spellMemo->knownSpells) {
				if (level != -1 && knownSpell->Level != level) {
					continue;
				}
				if (knownSpell->SpellResRef != resref) {
					continue;
				}
				return true;
			}
		}
		return false;
	};

	if (type == -1) {
		for (int i = 0; i < NUM_BOOK_TYPES; i++) {
			if (SubKnowSpell(i)) return true;
		}
	} else {
		if (SubKnowSpell(type)) return true;
	}
	return false;
}

bool Spellbook::HaveSpell(const ResRef& resref, ieDword flags)
{
	for (int i = 0; i < NUM_BOOK_TYPES; i++) {
		const bool freePrepared = FreePrepared(i);
		for (const auto& sm : spells[i]) {
			for (const auto& ms : sm->memorizedSpells) {
				if (!ms->Flags && !freePrepared) continue;
				if (ms->SpellResRef != resref) {
					continue;
				}
				if (freePrepared) {
					if (!(flags & HS_DEPLETE)) {
						if (ReadySlotsFrom(i, sm->Level) > 0) return true;
						break;
					}
					if (DepleteLevelCharge(i, sm->Level)) return true;
					break;
				}

				if (!(flags & HS_DEPLETE)) return true;

				if (DepleteSpell(ms.get()) && (sorcerer & (1 << i))) {
					DepleteLevel(sm, ms->SpellResRef);
				}
				return true;
			}
		}
	}
	return false;
}

int Spellbook::GetTypes() const
{
	return NUM_BOOK_TYPES;
}

bool Spellbook::IsIWDSpellBook() const
{
	return IWD2Style;
}

unsigned int Spellbook::GetSpellLevelCount(int type) const
{
	assert(type < NUM_BOOK_TYPES);
	return (unsigned int) spells[type].size();
}

unsigned int Spellbook::GetTotalPageCount() const
{
	unsigned int total = 0;
	for (int type = 0; type < NUM_BOOK_TYPES; type++) {
		total += GetSpellLevelCount(type);
	}
	return total;
}

unsigned int Spellbook::GetTotalKnownSpellsCount() const
{
	unsigned int total = 0;
	for (int type = 0; type < NUM_BOOK_TYPES; type++) {
		unsigned int level = GetSpellLevelCount(type);
		while (level--) {
			total += GetKnownSpellsCount(type, level);
		}
	}
	return total;
}

unsigned int Spellbook::GetTotalMemorizedSpellsCount() const
{
	unsigned int total = 0;
	for (int type = 0; type < NUM_BOOK_TYPES; type++) {
		unsigned int level = GetSpellLevelCount(type);
		while (level--) {
			total += GetMemorizedSpellsCount(type, level, false);
		}
	}
	return total;
}

// returns the number of known spells of level (level+1)
unsigned int Spellbook::GetKnownSpellsCount(int type, unsigned int level) const
{
	if (type >= NUM_BOOK_TYPES || level >= GetSpellLevelCount(type))
		return 0;
	return (unsigned int) spells[type][level]->knownSpells.size();
}

//called when a spell was removed from spellbook
//this one purges all instances of known spells of the same name from memory
void Spellbook::RemoveMemorization(Holder<CRESpellMemorization> sm, const ResRef& resRef)
{
	for (auto ms = sm->memorizedSpells.begin(); ms != sm->memorizedSpells.end();) {
		if (resRef != (*ms)->SpellResRef) {
			++ms;
			continue;
		}
		ms = sm->memorizedSpells.erase(ms);
	}
}

//removes one instance of spell (from creknownspell)
bool Spellbook::RemoveSpell(const CREKnownSpell* spell)
{
	for (int i = 0; i < NUM_BOOK_TYPES; i++) {
		for (const auto& spellMemo : spells[i]) {
			for (auto ks = spellMemo->knownSpells.begin(); ks != spellMemo->knownSpells.end(); ++ks) {
				if (ks->get() == spell) {
					ResRef resRef = (*ks)->SpellResRef;
					spellMemo->knownSpells.erase(ks);
					RemoveMemorization(spellMemo, resRef);
					ClearSpellInfo();
					return true;
				}
			}
		}
	}
	return false;
}

//removes all instances of spellid (probably not needed)
//IWD2 clab files use it
void Spellbook::RemoveSpell(int spellid)
{
	int idx = -1;
	unsigned int bookcount;
	int type = GetType(spellid, bookcount, idx);
	if (type == -1) {
		return;
	}
	spellid = spellid % 1000;

	if (idx == -1) {
		RemoveSpell(spellid, type);
	} else {
		for (unsigned int book = 0; book < bookcount; book++) {
			RemoveSpell(spellid, alltypes[idx][book]);
		}
	}
}

void Spellbook::RemoveSpell(int spellid, int type)
{
	for (const auto& spellMemo : spells[type]) {
		for (auto ks = spellMemo->knownSpells.begin(); ks != spellMemo->knownSpells.end(); ++ks) {
			if (atoi((*ks)->SpellResRef.c_str() + 4) == spellid) {
				ResRef resRef = (*ks)->SpellResRef;
				ks = spellMemo->knownSpells.erase(ks);
				RemoveMemorization(spellMemo, resRef);
				--ks;
				ClearSpellInfo();
			}
		}
	}
}

//removes spell from both memorized/book
void Spellbook::RemoveSpell(const ResRef& resRef, bool onlyknown)
{
	for (int type = 0; type < NUM_BOOK_TYPES; type++) {
		for (const auto& spellMemo : spells[type]) {
			for (auto ks = spellMemo->knownSpells.begin(); ks != spellMemo->knownSpells.end();) {
				if ((*ks)->SpellResRef != resRef) {
					++ks;
					continue;
				}
				ks = spellMemo->knownSpells.erase(ks);
				if (!onlyknown) RemoveMemorization(spellMemo, resRef);
				ClearSpellInfo();
			}
		}
	}
}

void Spellbook::SetBookType(int bt)
{
	sorcerer |= bt;
}

//returns the page group of the spellbook this spelltype belongs to
//psionics are stored in the mage spell list
//wizard/priest are trivial
//songs are stored elsewhere
//wildshapes are marked as innate, they need some hack to get stored
//in the right group
//the rest are stored as innate

int Spellbook::LearnSpell(const Spell* spell, int memo, unsigned int clsmsk, unsigned int kit, int level)
{
	auto spl = MakeHolder<CREKnownSpell>();
	spl->SpellResRef = spell->Name;
	spl->Level = 0;
	if (IWD2Style) {
		auto gm = GetImporter<ActorMgr>(IE_CRE_CLASS_ID);
		// is there an override (domain spells)?
		if (level == -1) {
			level = spell->SpellLevel - 1;
		}
		spl->Level = static_cast<ieWord>(level);
		// just use clsmsk directly as a book type if we passed it on
		// or if it has only one bit set by chance
		if (CountBits(clsmsk) == 1) {
			spl->Type = DetMath::FloorLog2(clsmsk);
		} else {
			spl->Type = gm->FindSpellType(spell->Name, spl->Level, clsmsk, kit);
		}
		// only add memo and bail out if spell is already known
		// make sure the level and type match, so domain spells are handled properly
		// we should probably be idempotent like that in other games as well
		if (KnowSpell(spl->SpellResRef, spl->Type, level)) {
			int ret = MemorizeSpell(std::move(spl), memo);
			return ret ? spell->SpellLevel : 0;
		} // else learn normally
	} else {
		//not IWD2
		if (spell->SpellType < 6) {
			spl->Type = spelltypes[spell->SpellType];
			spl->Level = static_cast<ieWord>(std::max(1U, spell->SpellLevel) - 1);
		} else {
			spl->Type = IE_SPELL_TYPE_INNATE;
		}
	}

	bool ret = AddKnownSpell(std::move(spl), memo);
	if (!ret) {
		return 0;
	}
	return spell->SpellLevel; // return only the spell level (xp is based on xpbonus)
}

//if flg is set, it will be also memorized
bool Spellbook::AddKnownSpell(Holder<CREKnownSpell> spl, int flg)
{
	int type = spl->Type;
	if (type >= NUM_BOOK_TYPES) {
		return false;
	}
	unsigned int level = spl->Level;
	if (level >= GetSpellLevelCount(type)) {
		auto sm = MakeHolder<CRESpellMemorization>();
		sm->Type = (ieWord) type;
		sm->Level = (ieWord) level;
		sm->SlotCount = sm->SlotCountWithBonus = 0;
		if (!AddSpellMemorization(std::move(sm))) {
			return false;
		}
	}

	auto GetSpellName = [](const ResRef& spellRef) {
		const Spell* spell = gamedata->GetSpell(spellRef, true);
		return core->GetString(spell->SpellName);
	};

	// bg2 was the only one that complicated by storing them in descending spell name order
	// this only comes into play when learning in-game, since CREImporter preserves order
	if (core->HasFeature(GFFlags::ORDERED_KNOWN_SPELLS)) {
		auto& knownSpells = spells[type][level]->knownSpells;
		auto pos = knownSpells.begin();
		String newSpellName = GetSpellName(spl->SpellResRef);
		while (pos != knownSpells.end()) {
			String curName = GetSpellName((*pos)->SpellResRef);
			if (newSpellName.compare(curName) > 0) {
				break;
			}
			++pos;
		}
		knownSpells.insert(pos, spl);
	} else {
		spells[type][level]->knownSpells.push_back(spl);
	}
	if (1 << type == innate || type == IE_IWD2_SPELL_SONG || type == IE_SPELL_TYPE_SONG) {
		spells[type][level]->SlotCount++;
		spells[type][level]->SlotCountWithBonus++;
	}
	if (flg) {
		MemorizeSpell(std::move(spl), true);
	}
	return true;
}

Holder<CREKnownSpell> Spellbook::GetKnownSpell(int type, unsigned int level, unsigned int index) const
{
	if (type >= NUM_BOOK_TYPES || level >= GetSpellLevelCount(type)) {
		return nullptr;
	}
	if (index >= spells[type][level]->knownSpells.size()) {
		return nullptr;
	}
	return spells[type][level]->knownSpells[index];
}

unsigned int Spellbook::GetMemorizedSpellsCount(int type, bool real) const
{
	unsigned int count = 0;
	for (const auto& spellMemo : spells[type]) {
		if (!real) {
			count += (unsigned int) spellMemo->memorizedSpells.size();
			continue;
		}

		for (const auto& memorized : spellMemo->memorizedSpells) {
			if (memorized->Flags) count++;
		}
	}
	return count;
}

unsigned int Spellbook::GetMemorizedSpellsCount(int type, unsigned int level, bool real) const
{
	if (type >= NUM_BOOK_TYPES) return 0;
	if (level >= GetSpellLevelCount(type)) return 0;

	if (real) {
		unsigned int count = 0;
		for (const auto& memorized : spells[type][level]->memorizedSpells) {
			if (memorized->Flags) count++;
		}
		return count;
	}
	return (unsigned int) spells[type][level]->memorizedSpells.size();
}

unsigned int Spellbook::GetMemorizedSpellsCount(const ResRef& name, int type, bool real) const
{
	if (type >= NUM_BOOK_TYPES)
		return 0;
	int t;
	if (type < 0) {
		t = NUM_BOOK_TYPES - 1;
	} else {
		t = type;
	}

	int j = 0;
	while (t >= 0) {
		for (const auto& spellMemo : spells[t]) {
			for (const auto& cms : spellMemo->memorizedSpells) {
				if (cms->SpellResRef != name) continue;
				if (!real || cms->Flags) j++;
			}
		}
		if (type >= 0) break;
		t--;
	}
	return j;
}

CREMemorizedSpell* Spellbook::GetMemorizedSpell(int type, unsigned int level, unsigned int index) const
{
	if (type >= NUM_BOOK_TYPES || level >= GetSpellLevelCount(type)) {
		return nullptr;
	}
	if (index >= spells[type][level]->memorizedSpells.size()) {
		return nullptr;
	}
	return spells[type][level]->memorizedSpells[index].get();
}

//creates a spellbook level
bool Spellbook::AddSpellMemorization(Holder<CRESpellMemorization> sm)
{
	if (sm->Type >= NUM_BOOK_TYPES) {
		return false;
	}
	auto s = &spells[sm->Type];
	//when loading, level starts on 0
	unsigned int level = sm->Level;
	if (level > MAX_SPELL_LEVEL) {
		return false;
	}

	while (s->size() < level) {
		// this code previously added NULLs, leading to crashes,
		// so this is an attempt to make it not broken
		auto newsm = MakeHolder<CRESpellMemorization>();
		newsm->Type = sm->Type;
		newsm->Level = (ieWord) s->size();
		newsm->SlotCount = newsm->SlotCountWithBonus = 0;
		s->push_back(std::move(newsm));
	}

	// only add this one if necessary
	assert(s->size() == level);
	s->push_back(std::move(sm));
	return true;
}

// apply the (wisdom) bonus on all spell levels for type
void Spellbook::BonusSpells(int type, int abilityLevel)
{
	const auto& bonuses = gamedata->GetBonusSpells(abilityLevel);
	if (bonuses.empty() || bonuses[0] == 0) return;

	unsigned int level = GetSpellLevelCount(type);
	assert(level <= bonuses.size());
	for (unsigned int i = 0; i < level; i++) {
		CRESpellMemorization* sm = GetSpellMemorization(type, i);
		// don't give access to new spell levels through these boni
		if (sm->SlotCountWithBonus) {
			sm->SlotCountWithBonus += bonuses[i];
		}
	}
}

//call this in every ai cycle when recalculating spell bonus
//TODO:add in wisdom bonus here
void Spellbook::ClearBonus()
{
	for (int type = 0; type < NUM_BOOK_TYPES; type++) {
		int level = GetSpellLevelCount(type);
		for (int i = 0; i < level; i++) {
			CRESpellMemorization* sm = GetSpellMemorization(type, i);
			sm->SlotCountWithBonus = sm->SlotCount;
		}
	}
}

CRESpellMemorization* Spellbook::GetSpellMemorization(unsigned int type, unsigned int level)
{
	if (type >= (unsigned int) NUM_BOOK_TYPES) {
		return nullptr;
	}

	Holder<CRESpellMemorization> sm;
	if (level >= GetSpellLevelCount(type)) {
		sm = MakeHolder<CRESpellMemorization>();
		sm->Type = (ieWord) type;
		sm->Level = (ieWord) level;
		sm->SlotCount = sm->SlotCountWithBonus = 0;
		if (!AddSpellMemorization(sm)) {
			return nullptr;
		}
		assert(sm == spells[type][level]);
	} else {
		sm = spells[type][level];
	}
	return sm.get();
}
//if bonus is not set, then sets the base value (adjusts bonus too)
//if bonus is set, then sets only the bonus
//if the bonus value is 0, then the bonus is double base value
//bonus is cumulative, but not saved
void Spellbook::SetMemorizableSpellsCount(int Value, int type, unsigned int level, bool bonus)
{
	if (type >= NUM_BOOK_TYPES) {
		return;
	}

	CRESpellMemorization* sm = GetSpellMemorization(type, level);
	if (bonus) {
		if (!Value) {
			Value = sm->SlotCountWithBonus;
		}
		// if can't cast w/o a bonus then can't cast at all!
		if (sm->SlotCount) {
			sm->SlotCountWithBonus = (ieWord) (sm->SlotCountWithBonus + Value);
		}
	} else {
		int oldBonus = sm->SlotCountWithBonus - sm->SlotCount;
		sm->SlotCount = (ieWord) Value;
		sm->SlotCountWithBonus = (ieWord) (Value + oldBonus);
	}
}

int Spellbook::GetMemorizableSpellsCount(int type, unsigned int level, bool bonus) const
{
	if (type >= NUM_BOOK_TYPES || level >= GetSpellLevelCount(type))
		return 0;
	auto sm = spells[type][level];
	if (bonus)
		return sm->SlotCountWithBonus;
	return sm->SlotCount;
}

bool Spellbook::CanMemorize(const CREKnownSpell& spell) const
{
	ieWord spellType = spell.Type;
	if (spellType >= spells.size() || spell.Level >= spells[spellType].size()) return false;
	const CRESpellMemorization* sm = spells[spellType][spell.Level].get();
	if (sm->SlotCountWithBonus <= sm->memorizedSpells.size() && !(innate & (1 << spellType))) {
		//it is possible to have sorcerer type spellbooks for any spellbook type
		if (!(sorcerer & (1 << spellType)))
			return false;
	}
	return true;
}

bool Spellbook::MemorizeSpell(Holder<CREKnownSpell> spell, bool usable)
{
	if (!CanMemorize(*spell)) return false;
	CRESpellMemorization* sm = spells[spell->Type][spell->Level].get();

	auto memSpl = MakeHolder<CREMemorizedSpell>();
	memSpl->SpellResRef = spell->SpellResRef;
	memSpl->Flags = usable ? 1 : 0;

	sm->memorizedSpells.push_back(std::move(memSpl));
	ClearSpellInfo();
	return true;
}

bool Spellbook::UnmemorizeSpell(const CREMemorizedSpell* spell)
{
	for (int i = 0; i < NUM_BOOK_TYPES; i++) {
		for (const auto& spellMemo : spells[i]) {
			for (auto s = spellMemo->memorizedSpells.begin(); s != spellMemo->memorizedSpells.end(); ++s) {
				if (s->get() == spell) {
					spellMemo->memorizedSpells.erase(s);
					ClearSpellInfo();
					return true;
				}
			}
		}
	}

	return false;
}

bool Spellbook::UnmemorizeSpell(const ResRef& spellRef, bool deplete, uint8_t flags)
{
	for (int type = 0; type < NUM_BOOK_TYPES; type++) {
		for (const auto& sm : spells[type]) {
			for (auto s = sm->memorizedSpells.begin(); s != sm->memorizedSpells.end(); ++s) {
				if (spellRef != (*s)->SpellResRef) {
					continue;
				}
				// only depleted?
				if (flags == 1 && (*s)->Flags != 0) {
					continue;
				}
				// only non-depleted?
				if (flags == 2 && (*s)->Flags == 0) {
					continue;
				}

				if (deplete && FreePrepared(type)) {
					if (!DepleteLevelCharge(type, sm->Level)) return false;
				} else if (deplete) {
					(*s)->Flags = 0;
				} else {
					sm->memorizedSpells.erase(s);
				}
				ClearSpellInfo();
				return true;
			}
		}
	}

	return false;
}

//bitfield disabling type: 1 - mage, 2 - cleric etc
//level: if set, then finds that level only
CREMemorizedSpell* Spellbook::FindUnchargedSpell(int type, int level) const
{
	int mask = 1;

	for (int i = 0; i < NUM_BOOK_TYPES; i++) {
		if (type & mask) {
			mask <<= 1;
			continue;
		}
		mask <<= 1;
		for (const auto& spellMemo : spells[i]) {
			if (level && (spellMemo->Level != level - 1)) {
				continue;
			}

			for (auto spell : spellMemo->memorizedSpells) {
				if (spell->Flags != 0) continue;
				return spell.get();
			}
		}
	}
	return nullptr;
}

//creates sorcerer style memory for the given spell type
void Spellbook::CreateSorcererMemory(int type)
{
	for (auto spellMemo : spells[type]) {
		spellMemo->memorizedSpells.clear();
		for (const auto& ck : spellMemo->knownSpells) {
			size_t cnt = spellMemo->SlotCountWithBonus;
			while (cnt--) {
				MemorizeSpell(ck, true);
			}
		}
	}
}

void Spellbook::ChargeAllSpells()
{
	int j = 1;
	for (int i = 0; i < NUM_BOOK_TYPES; j += j, i++) {
		//this spellbook page type is sorcerer-like
		if (sorcerer & j) {
			CreateSorcererMemory(i);
			continue;
		}

		for (const auto& spellMemo : spells[i]) {
			for (const auto& memorizedSpell : spellMemo->memorizedSpells) {
				ChargeSpell(memorizedSpell.get());
			}
			// a free-prepared book's pool is full again
			if (owner5e) owner5e->combat5e.poolsUsed.erase(SpentSlotsKey(i, spellMemo->Level));
		}
	}
}

//unmemorizes the highest level spell possible
//returns true if successful
bool Spellbook::DepleteSpell(int type)
{
	if (type >= NUM_BOOK_TYPES) {
		return false;
	}
	size_t j = GetSpellLevelCount(type);
	while (j--) {
		auto sm = spells[type][j];
		if (FreePrepared(type)) {
			if (DepleteLevelCharge(type, unsigned(j))) return true;
			continue;
		}

		for (const auto& spell : sm->memorizedSpells) {
			if (!DepleteSpell(spell.get())) continue;

			if (sorcerer & (1 << type)) {
				DepleteLevel(std::move(sm), spell->SpellResRef);
			}
			return true;
		}
	}
	return false;
}

void Spellbook::DepleteLevel(Holder<CRESpellMemorization> sm, const ResRef& except) const
{
	ResRef last;

	for (const auto& cms : sm->memorizedSpells) {
		//sorcerer spells are created in orderly manner
		if (cms->Flags && last != cms->SpellResRef && except != cms->SpellResRef) {
			last = cms->SpellResRef;
			cms->Flags = 0;
		}
	}
}

int Spellbook::ReadyCharges(int type, unsigned int level) const
{
	if (type < 0 || type >= NUM_BOOK_TYPES || level >= spells[type].size()) return 0;
	const auto& sm = spells[type][level];
	if (!sm) return 0;
	if (FreePrepared(type)) return std::max(0, int(sm->SlotCountWithBonus) - SpentSlots(type, level));
	if (sm->memorizedSpells.empty()) return 0;
	int ready = 0;
	if (sorcerer & (1 << type)) {
		// every spell of the page has the same charges: count the first one's
		const ResRef first = sm->memorizedSpells.front()->SpellResRef;
		for (const auto& ms : sm->memorizedSpells) {
			if (ms->SpellResRef == first && ms->Flags) ++ready;
		}
		return ready;
	}
	for (const auto& ms : sm->memorizedSpells) {
		if (ms->Flags) ++ready;
	}
	return ready;
}

bool Spellbook::DepleteLevelCharge(int type, unsigned int level)
{
	if (type < 0 || type >= NUM_BOOK_TYPES || level >= spells[type].size()) return false;
	const auto& sm = spells[type][level];
	if (!sm) return false;
	if (FreePrepared(type)) {
		if (ReadyCharges(type, level) <= 0) return false;
		owner5e->combat5e.poolsUsed[SpentSlotsKey(type, level)] = uint8_t(std::min(255, SpentSlots(type, level) + 1));
		ClearSpellInfo();
		return true;
	}
	for (const auto& ms : sm->memorizedSpells) {
		if (!ms->Flags) continue;
		const ResRef name = ms->SpellResRef;
		ms->Flags = 0;
		if (sorcerer & (1 << type)) DepleteLevel(sm, name);
		ClearSpellInfo();
		return true;
	}
	return false;
}

bool Spellbook::ChargeLevelOnce(int type, unsigned int level)
{
	if (type < 0 || type >= NUM_BOOK_TYPES || level >= spells[type].size()) return false;
	const auto& sm = spells[type][level];
	if (!sm) return false;
	if (FreePrepared(type)) {
		const int spent = SpentSlots(type, level);
		if (spent <= 0) return false;
		auto& used = owner5e->combat5e.poolsUsed;
		if (spent == 1) {
			used.erase(SpentSlotsKey(type, level));
		} else {
			used[SpentSlotsKey(type, level)] = uint8_t(spent - 1);
		}
		ClearSpellInfo();
		return true;
	}
	bool charged = false;
	ResRef last;
	for (const auto& ms : sm->memorizedSpells) {
		if (ms->Flags) continue;
		if (charged && !(sorcerer & (1 << type))) break;
		// a sorcerer page: one charge of each spell (they are created in order)
		if (charged && last == ms->SpellResRef) continue;
		last = ms->SpellResRef;
		ms->Flags = 1;
		charged = true;
	}
	if (charged) ClearSpellInfo();
	return charged;
}

void Spellbook::ChargeType(int type)
{
	if (type < 0 || type >= NUM_BOOK_TYPES) return;
	for (const auto& sm : spells[type]) {
		for (const auto& ms : sm->memorizedSpells) {
			ms->Flags = 1;
		}
		if (owner5e) owner5e->combat5e.poolsUsed.erase(SpentSlotsKey(type, sm->Level));
	}
	ClearSpellInfo();
}

bool Spellbook::ChargeSpell(CREMemorizedSpell* spl)
{
	spl->Flags = 1;
	ClearSpellInfo();
	return true;
}

void Spellbook::ChargeSpell(const ResRef& spellRef, int type)
{
	for (const auto& spellMemo : spells[type]) {
		for (const auto& memorizedSpell : spellMemo->memorizedSpells) {
			if (memorizedSpell->SpellResRef == spellRef) {
				ChargeSpell(memorizedSpell.get());
				break;
			}
		}
	}
}

bool Spellbook::DepleteSpell(CREMemorizedSpell* spl)
{
	if (spl->Flags) {
		spl->Flags = 0;
		ClearSpellInfo();
		return true;
	}
	return false;
}

void Spellbook::ClearSpellInfo()
{
	spellinfo.clear();
}

bool Spellbook::GetSpellInfo(SpellExtHeader& array, int type, int startindex)
{
	if (spellinfo.empty()) {
		GenerateSpellInfo();
	}
	for (const auto& extHeader : spellinfo) {
		if (!(type & (1 << extHeader->type))) {
			continue;
		}
		if (startindex > 0) {
			startindex--;
			continue;
		}
		array = *extHeader.get();
		return true;
	}
	return false;
}

// returns the size of spellinfo vector, if type is nonzero it is used as filter
// for example type==1 lists the number of different mage spells
unsigned int Spellbook::GetSpellInfoSize(int type)
{
	size_t i = spellinfo.size();
	if (!i) {
		GenerateSpellInfo();
		i = spellinfo.size();
	}
	if (!type) {
		return (unsigned int) i;
	}
	unsigned int count = 0;
	while (i--) {
		if (1 << (spellinfo[i]->type) & type) {
			count++;
		}
	}
	return count;
}

//type = 0 means any type
int Spellbook::FindSpellInfo(SpellExtHeader& array, const ResRef& spellName, unsigned int type)
{
	if (spellinfo.empty()) {
		GenerateSpellInfo();
	}
	int offset = 0;
	for (unsigned int i = 0; i < spellinfo.size(); i++) {
		// take the offset into account, since we need per-type indices
		if (type && !(1 << (spellinfo[i]->type) & type)) {
			offset++;
			continue;
		}
		if (spellName != spellinfo[i]->spellName) continue;
		array = *spellinfo[i].get();
		return i - offset + 1;
	}
	return 0;
}

Holder<SpellExtHeader> Spellbook::FindSpellInfo(unsigned int level, unsigned int type, const ResRef& spellname) const
{
	size_t i = spellinfo.size();
	while (i--) {
		if (spellinfo[i]->level != level) continue;
		if (spellinfo[i]->type != type) continue;
		if (spellinfo[i]->spellName == spellname) {
			return spellinfo[i];
		}
	}
	return nullptr;
}

void Spellbook::AddSpellInfo(unsigned int sm_level, unsigned int sm_type, const ResRef& spellname, unsigned int idx)
{
	const Spell* spl = gamedata->GetSpell(spellname, true);
	if (!spl)
		return;
	if (spl->ext_headers.size() < 1)
		return;

	ieDword level = 0;
	Holder<SpellExtHeader> seh = FindSpellInfo(sm_level, sm_type, spellname);
	if (seh) {
		seh->count++;
		return;
	}

	seh = MakeHolder<SpellExtHeader>();
	spellinfo.push_back(seh);

	seh->spellName = spellname;
	size_t ehc = 0;

	for (; ehc < spl->ext_headers.size() - 1; ++ehc) {
		if (level < spl->ext_headers[ehc + 1].RequiredLevel) {
			break;
		}
	}

	const SPLExtHeader* ext_header = &spl->ext_headers[ehc];
	seh->headerindex = ehc;
	seh->level = sm_level;
	seh->type = sm_type;
	seh->slot = idx;
	seh->count = 1;
	seh->SpellForm = ext_header->SpellForm;
	seh->memorisedIcon = ext_header->memorisedIcon;
	seh->Target = ext_header->Target;
	seh->TargetNumber = ext_header->TargetNumber;
	seh->Range = ext_header->Range;
	seh->Projectile = ext_header->ProjectileAnimation;
	seh->CastingTime = (ieWord) ext_header->CastingTime;
	seh->strref = spl->SpellName;
	gamedata->FreeSpell(spl, spellname, false);
}

void Spellbook::SetCustomSpellInfo(const std::vector<ResRef>& data, const ResRef& spell, int type)
{
	ClearSpellInfo();
	if (!data.empty()) {
		for (const auto& datum : data) {
			AddSpellInfo(0, 0, datum, -1);
		}
		return;
	}

	//if data is not set, use the known spells list to set up the spellinfo list
	for (int i = 0; i < NUM_BOOK_TYPES; i++) {
		if (!((1 << i) & type)) continue;

		for (const auto& spellMemo : spells[i]) {
			for (const auto& slot : spellMemo->knownSpells) {
				if (!slot) continue;
				// skip the spell itself
				if (slot->SpellResRef == spell) continue;

				AddSpellInfo(spellMemo->Level, spellMemo->Type, slot->SpellResRef, -1);
			}
		}
	}
}

// grouping the castable spells
void Spellbook::GenerateSpellInfo()
{
	ClearSpellInfo(); //just in case
	// 5e prepared casting: a prepared spell can be cast while any slot of its level or higher is ready
	const bool prepared = FifthEditionRules::Active().upcasting;
	for (int i = 0; i < NUM_BOOK_TYPES; i++) {
		const bool preparedBook = prepared && IsPreparedBook(i);
		const bool freePrepared = FreePrepared(i);
		for (const auto& spellMemo : spells[i]) {
			const size_t first = spellinfo.size();
			// a free-prepared book's memorisations are castable while its pool has a slot of their level or higher
			if (freePrepared && ReadySlotsFrom(i, spellMemo->Level) <= 0) continue;
			for (unsigned int k = 0; k < spellMemo->memorizedSpells.size(); k++) {
				const auto slot = spellMemo->memorizedSpells[k];
				if (!slot)
					continue;
				if (!slot->Flags && !freePrepared)
					continue;
				AddSpellInfo(spellMemo->Level, spellMemo->Type, slot->SpellResRef, k);
			}
			if (!preparedBook) continue;
			const int ready = ReadySlotsFrom(i, spellMemo->Level);
			if (!ready) continue;
			for (unsigned int k = 0; k < spellMemo->memorizedSpells.size(); k++) {
				const auto slot = spellMemo->memorizedSpells[k];
				if (!slot || slot->Flags || FindSpellInfo(spellMemo->Level, spellMemo->Type, slot->SpellResRef)) continue;
				AddSpellInfo(spellMemo->Level, spellMemo->Type, slot->SpellResRef, k);
			}
			// the casts left: every ready slot of this level and above
			for (size_t n = first; n < spellinfo.size(); ++n) {
				spellinfo[n]->count = ieDword(ready);
			}
		}
	}
}

bool Spellbook::IsPreparedBook(int type) const
{
	return (type == IE_SPELL_TYPE_PRIEST || type == IE_SPELL_TYPE_WIZARD) && type < int(spells.size()) && !(sorcerer & (1 << type));
}

int Spellbook::PreparedLevel(const ResRef& spell, int& type) const
{
	for (int t : { IE_SPELL_TYPE_PRIEST, IE_SPELL_TYPE_WIZARD }) {
		if (!IsPreparedBook(t)) continue;
		for (const auto& sm : spells[t]) {
			if (!sm) continue;
			for (const auto& ms : sm->memorizedSpells) {
				if (ms && ms->SpellResRef == spell) {
					type = t;
					return int(sm->Level);
				}
			}
		}
	}
	return -1;
}

int Spellbook::ReadySlotsFrom(int type, unsigned int level) const
{
	if (!IsPreparedBook(type)) return 0;
	int ready = 0;
	for (unsigned int l = level; l < spells[type].size(); ++l) {
		ready += ReadyCharges(type, l);
	}
	return ready;
}

bool Spellbook::FreePrepared(int type) const
{
	if (!owner5e || !owner5e->InParty || !IsPreparedBook(type)) return false;
	const FifthEditionRules& rules = FifthEditionRules::Active();
	if (!rules.freePreparation || !rules.upcasting) return false;
	// a caster's book: one with slots (a wizard's priest book only holds what a feat or item gave, cast as memorised)
	return std::any_of(spells[type].begin(), spells[type].end(), [](const auto& sm) { return sm->SlotCountWithBonus > 0 || sm->SlotCount > 0; });
}

ResRef Spellbook::SpentSlotsKey(int type, unsigned int level)
{
	const char book = type == IE_SPELL_TYPE_PRIEST ? 'P' : 'W';
	return ResRef(fmt::format("*SLOT{}{}", book, std::min(level, 8U) + 1));
}

int Spellbook::SpentSlots(int type, unsigned int level) const
{
	if (!owner5e) return 0;
	const auto& used = owner5e->combat5e.poolsUsed;
	const auto it = used.find(SpentSlotsKey(type, level));
	return it == used.end() ? 0 : int(it->second);
}

int Spellbook::SlotTotal(int type, unsigned int level) const
{
	if (type < 0 || type >= NUM_BOOK_TYPES || level >= spells[type].size()) return 0;
	if (FreePrepared(type)) return int(spells[type][level]->SlotCountWithBonus);
	return int(spells[type][level]->memorizedSpells.size());
}

bool Spellbook::CanPrepare(int type, unsigned int level, const ResRef& spell, std::string* why) const
{
	auto refuse = [why](const char* reason) {
		if (why) *why = reason;
		return false;
	};
	if (type < 0 || type >= NUM_BOOK_TYPES || !FreePrepared(type)) return refuse("not a book that prepares freely");
	if (level >= spells[type].size()) return refuse("spell level");
	if (spell.IsEmpty() || !KnowSpell(spell, type, int(level))) return refuse("not a spell the caster may prepare at that level");
	if (FifthEditionRules::Active().SpellRemoved(spell)) return refuse("a spell the 5e lists don't have");
	const CRESpellMemorization* sm = spells[type][level].get();
	for (const auto& ms : sm->memorizedSpells) {
		if (ms->SpellResRef == spell) return refuse("already prepared");
	}
	if (sm->memorizedSpells.size() >= sm->SlotCountWithBonus) return refuse("as many spells prepared as slots");
	return true;
}

bool Spellbook::Prepare(int type, unsigned int level, const ResRef& spell)
{
	if (!CanPrepare(type, level, spell)) return false;
	auto memorized = MakeHolder<CREMemorizedSpell>();
	memorized->SpellResRef = spell;
	memorized->Flags = 1;
	spells[type][level]->memorizedSpells.push_back(std::move(memorized));
	ClearSpellInfo();
	return true;
}

bool Spellbook::CanUnprepare(int type, unsigned int level, const ResRef& spell) const
{
	if (type < 0 || type >= NUM_BOOK_TYPES || !FreePrepared(type) || level >= spells[type].size()) return false;
	const auto& memorized = spells[type][level]->memorizedSpells;
	return std::any_of(memorized.begin(), memorized.end(), [&spell](const auto& ms) { return ms->SpellResRef == spell; });
}

bool Spellbook::Unprepare(int type, unsigned int level, const ResRef& spell)
{
	if (!CanUnprepare(type, level, spell)) return false;
	auto& memorized = spells[type][level]->memorizedSpells;
	for (auto it = memorized.begin(); it != memorized.end(); ++it) {
		if ((*it)->SpellResRef != spell) continue;
		memorized.erase(it);
		break;
	}
	ClearSpellInfo();
	return true;
}

int Spellbook::FillHotlist(int type)
{
	if (type < 0 || type >= NUM_BOOK_TYPES || !FreePrepared(type)) return 0;
	int prepared = 0;
	for (const auto& sm : spells[type]) {
		// a copy: Prepare adds to the page
		const std::vector<Holder<CREKnownSpell>> known = sm->knownSpells;
		for (const auto& ks : known) {
			if (ks && CanPrepare(type, sm->Level, ks->SpellResRef) && Prepare(type, sm->Level, ks->SpellResRef)) ++prepared;
		}
	}
	return prepared;
}

bool Spellbook::NormalizeFreePrepared()
{
	bool changed = false;
	for (int type : { IE_SPELL_TYPE_PRIEST, IE_SPELL_TYPE_WIZARD }) {
		if (type >= NUM_BOOK_TYPES || !FreePrepared(type)) continue;
		for (const auto& sm : spells[type]) {
			int depleted = 0;
			std::vector<std::pair<Holder<CREMemorizedSpell>, int>> kept; // a spell's first memorisation, its depleted ones
			std::vector<size_t> copies;
			for (const auto& ms : sm->memorizedSpells) {
				auto same = std::find_if(kept.begin(), kept.end(), [&ms](const auto& k) { return k.first->SpellResRef == ms->SpellResRef; });
				if (same == kept.end()) {
					kept.emplace_back(ms, 0);
					copies.push_back(0);
					same = kept.end() - 1;
				} else {
					changed = true;
				}
				++copies[size_t(same - kept.begin())];
				if (!ms->Flags) ++same->second;
			}
			// a spontaneous book's page (CreateSorcererMemory): every known spell as many times as the slots, spent alike,
			// so more memorisations than slots
			const size_t slots = std::max(sm->SlotCount, sm->SlotCountWithBonus);
			const bool spontaneousPage = sm->memorizedSpells.size() > slots && kept.size() > 1 && copies[0] > 1 &&
				std::all_of(copies.begin(), copies.end(), [&copies](size_t n) { return n == copies[0]; });
			for (const auto& k : kept) {
				depleted = spontaneousPage ? std::max(depleted, k.second) : depleted + k.second;
			}
			if (spontaneousPage && kept.size() > slots) kept.resize(slots);
			for (const auto& k : kept) {
				if (k.first->Flags) continue;
				k.first->Flags = 1;
				changed = true;
			}
			if (kept.size() != sm->memorizedSpells.size()) {
				std::vector<Holder<CREMemorizedSpell>> hotlist;
				for (const auto& k : kept) {
					hotlist.push_back(k.first);
				}
				sm->memorizedSpells = std::move(hotlist);
			}
			if (depleted) {
				const int spent = std::min<int>(SpentSlots(type, sm->Level) + depleted, std::min<int>(sm->SlotCountWithBonus, 255));
				if (spent > 0) owner5e->combat5e.poolsUsed[SpentSlotsKey(type, sm->Level)] = uint8_t(spent);
			}
		}
	}
	if (changed) ClearSpellInfo();
	return changed;
}

std::string Spellbook::dump(bool print) const
{
	std::string buffer;
	buffer.append("SPELLBOOK:\n");
	for (int i = 0; i < NUM_BOOK_TYPES; i++) {
		for (const auto& spellMemo : spells[i]) {
			if (!spellMemo->knownSpells.empty()) {
				buffer.append(" Known spells:\n");
			}
			int idx = 0;
			for (const auto& knownSpell : spellMemo->knownSpells) {
				if (!knownSpell) continue;
				AppendFormat(buffer, " {:2d}: {} L: {} T: {}\n", idx, knownSpell->SpellResRef, knownSpell->Level, knownSpell->Type);
				idx++;
			}

			if (!spellMemo->memorizedSpells.empty())
				buffer.append(" Memorized spells:\n");
			idx = 0;
			for (const auto& memorizedSpell : spellMemo->memorizedSpells) {
				if (!memorizedSpell) continue;
				AppendFormat(buffer, " {:2d}: {} {:#x}\n", idx, memorizedSpell->SpellResRef, memorizedSpell->Flags);
				idx++;
			}
		}
	}
	if (print) Log(DEBUG, "Spellbook", "{}", buffer);
	return buffer;
}

}
