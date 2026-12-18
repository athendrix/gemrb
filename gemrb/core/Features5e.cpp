// SPDX-FileCopyrightText: 2026 The GemRB Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Features5e.h"

#include "ie_stats.h"

#include "Combat5e.h"
#include "DisplayMessage.h"
#include "EffectQueue.h"
#include "GameData.h"
#include "Interface.h"
#include "Inventory.h"
#include "Item.h"
#include "Map.h"
#include "Projectile.h"
#include "Spell.h"
#include "Spellbook.h"
#include "TableMgr.h"

#include "Logging/Logging.h"
#include "Scriptable/Actor.h"

#include <algorithm>

namespace GemRB {

namespace Features5e {
	const ResRef DeflectAttacks("*DEFLECT");

	namespace {
		const FifthEditionRules& Rules()
		{
			return FifthEditionRules::Active();
		}

		// the BG2 class IDs (CLASS.IDS) of the ISCLASS indices
		constexpr ieDword ClassIDs[ISCLASSES] = { 2, 1, 4, 0, 5, 3, 11, 20, 6, 12, 19, 21, 0 };

		// the actor's kit's kitlist.2da row name, upper case; "" without a kit
		std::string KitRowName(const Actor& actor)
		{
			const auto index = actor.ClassKitIndex();
			if (index == TableMgr::npos || index == 0) return "";
			AutoTable kitlist = gamedata->LoadTable("kitlist", true);
			if (!kitlist || index >= kitlist->GetRowCount()) return "";
			const auto column = kitlist->GetColumnIndex("ROWNAME");
			if (column == TableMgr::npos) return "";
			std::string name = kitlist->QueryField(index, column);
			std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(toupper(c)); });
			return name;
		}

		const FifthEditionRules::PoolRules* FindPool(const ResRef& pool)
		{
			for (const auto& rules : Rules().pools) {
				if (rules.name == pool) return &rules;
			}
			return nullptr;
		}

		int SpellLevel(const ResRef& spell)
		{
			const Spell* spl = gamedata->GetSpell(spell, true);
			if (!spl) return 0;
			const int level = int(spl->SpellLevel);
			gamedata->FreeSpell(spl, spell, false);
			return level;
		}

		bool SlottedSpell(const ResRef& spell)
		{
			return Combat5e::IsSlotted(spell);
		}

		constexpr int WizardBook = IE_SPELL_TYPE_WIZARD;

		// innate abilities that pay a pool come back when there is enough of it again
		void RechargePoolInnates(Actor& actor)
		{
			const FifthEditionRules& rules = Rules();
			Spellbook& book = actor.spellbook;
			for (unsigned int level = 0; level < book.GetSpellLevelCount(IE_SPELL_TYPE_INNATE); ++level) {
				for (unsigned int i = 0; i < book.GetMemorizedSpellsCount(IE_SPELL_TYPE_INNATE, level, false); ++i) {
					CREMemorizedSpell* ms = book.GetMemorizedSpell(IE_SPELL_TYPE_INNATE, level, i);
					if (!ms || ms->Flags) continue;
					const auto* spellRules = rules.GetSpell(ms->SpellResRef);
					if (!spellRules || (spellRules->costPool.IsEmpty() && !spellRules->costSlot)) continue;
					if (CanPay(actor, ms->SpellResRef)) book.ChargeSpell(ms);
				}
			}
		}

		// a 5e ability modifier of a stat
		int Modifier(const Actor& actor, ieDword stat)
		{
			return FifthEditionRules::AbilityModifier(int(actor.GetStat(stat)));
		}
	}

	const FifthEditionRules::KitRules* Kit(const Actor& actor)
	{
		const FifthEditionRules& rules = Rules();
		if (rules.kits.empty()) return nullptr;
		const auto index = actor.ClassKitIndex();
		if (index == TableMgr::npos) return nullptr;
		return rules.GetKit(ieDword(index));
	}

	int ClassLevel(const Actor& actor, ieDword classID)
	{
		for (ieDword isClass = 0; isClass < ISCLASSES; ++isClass) {
			if (ClassIDs[isClass] == classID && classID) return int(actor.GetClassLevel(isClass));
		}
		return 0;
	}

	// --- pools ---

	static int PoolMax(const Actor& actor, const FifthEditionRules::PoolRules& pool)
	{
		const int level = ClassLevel(actor, pool.classID);
		if (level < pool.fromLevel) return 0;
		if (!pool.kit.empty()) {
			const std::string kit = KitRowName(actor);
			if (pool.kit[0] == '!' ? kit == pool.kit.substr(1) : kit != pool.kit) return 0;
		}
		return pool.perLevel ? level : pool.fixed;
	}

	int PoolMax(const Actor& actor, const ResRef& pool)
	{
		const auto* rules = FindPool(pool);
		return rules ? PoolMax(actor, *rules) : 0;
	}

	int PoolLeft(const Actor& actor, const ResRef& pool)
	{
		const int max = PoolMax(actor, pool);
		const auto it = actor.combat5e.poolsUsed.find(pool);
		const int used = it == actor.combat5e.poolsUsed.end() ? 0 : it->second;
		return std::max(0, max - used);
	}

	void ChangePool(Actor& actor, const ResRef& pool, int amount)
	{
		const int max = PoolMax(actor, pool);
		auto& used = actor.combat5e.poolsUsed;
		const auto it = used.find(pool);
		const int now = it == used.end() ? 0 : it->second;
		const int next = Clamp(now + amount, 0, std::min(max, 255));
		if (next == 0) {
			if (it != used.end()) used.erase(it);
		} else {
			used[pool] = uint8_t(next);
		}
	}

	// --- spell costs ---

	bool CanPay(const Actor& actor, const ResRef& spell)
	{
		const auto* spellRules = Rules().GetSpell(spell);
		if (!spellRules) return true;
		if (!spellRules->costPool.IsEmpty() && PoolLeft(actor, spellRules->costPool) < spellRules->cost) return false;
		if (spellRules->costSlot > 0 && actor.spellbook.ReadyCharges(WizardBook, unsigned(spellRules->costSlot - 1)) <= 0) return false;
		// Font of Magic: a slot is only created where one is spent
		if (spellRules->gainSlot > 0) {
			const Spellbook& book = actor.spellbook;
			const unsigned int level = unsigned(spellRules->gainSlot - 1);
			if (level >= book.GetSpellLevelCount(WizardBook)) return false;
			const unsigned int total = book.GetMemorizedSpellsCount(WizardBook, level, false);
			if (!total || book.ReadyCharges(WizardBook, level) >= book.GetMemorizableSpellsCount(WizardBook, level, true)) return false;
		}
		if (spellRules->metamagic && actor.combat5e.metamagic) return false; // one metamagic per spell
		return true;
	}

	void SpellReleased(Actor& caster, const ResRef& spell)
	{
		const FifthEditionRules& rules = Rules();
		// a pending metamagic option is spent by the next slotted spell
		if (caster.combat5e.metamagic && SlottedSpell(spell)) caster.combat5e.metamagic = 0;
		const auto* spellRules = rules.GetSpell(spell);
		if (!spellRules) return;
		if (!spellRules->costPool.IsEmpty() && spellRules->cost) ChangePool(caster, spellRules->costPool, spellRules->cost);
		if (spellRules->costSlot > 0) {
			// Pact Magic: a cast of every level goes (the shared set)
			const bool pact = IsPact(caster);
			for (unsigned int level = 0; level < caster.spellbook.GetSpellLevelCount(WizardBook); ++level) {
				if (pact || int(level) == spellRules->costSlot - 1) caster.spellbook.DepleteLevelCharge(WizardBook, level);
			}
		}
		if (!spellRules->gainPool.IsEmpty() && spellRules->gain) ChangePool(caster, spellRules->gainPool, -spellRules->gain);
		if (spellRules->gainSlot > 0) caster.spellbook.ChargeLevelOnce(WizardBook, unsigned(spellRules->gainSlot - 1));
		if (spellRules->disengage) Combat5e::Disengage(caster);
		if (spellRules->metamagic) caster.combat5e.metamagic = spellRules->metamagic;
		if (!spellRules->costPool.IsEmpty() || !spellRules->gainPool.IsEmpty() || spellRules->costSlot || spellRules->gainSlot) {
			RechargePoolInnates(caster);
		}
		// at will: ready again
		if (spellRules->atWill) caster.spellbook.ChargeSpell(spell, IE_SPELL_TYPE_INNATE);
	}

	// --- Pact Magic ---

	bool IsPact(const Actor& actor)
	{
		const auto* kit = Kit(actor);
		return kit && kit->pact;
	}

	int HighestSlotLevel(const Actor& actor)
	{
		const Spellbook& book = actor.spellbook;
		for (int level = int(book.GetSpellLevelCount(WizardBook)) - 1; level >= 0; --level) {
			if (book.GetMemorizableSpellsCount(WizardBook, unsigned(level), true) > 0) return level + 1;
		}
		return 0;
	}

	void PactCast(Actor& caster, const ResRef& spell)
	{
		if (!IsPact(caster) || !SlottedSpell(spell)) return;
		const int spellLevel = SpellLevel(spell);
		if (spellLevel < 1) return;
		Spellbook& book = caster.spellbook;
		for (unsigned int level = 0; level < book.GetSpellLevelCount(WizardBook); ++level) {
			if (int(level) + 1 == spellLevel) continue;
			book.DepleteLevelCharge(WizardBook, level);
		}
		const int highest = HighestSlotLevel(caster);
		if (highest > spellLevel && Rules().upcasting) Combat5e::SetUpcast(caster, spell, highest - spellLevel);
	}

	// --- rests ---

	void ShortRest(Actor& actor)
	{
		const FifthEditionRules& rules = Rules();
		for (const auto& pool : rules.pools) {
			if (pool.shortRest) actor.combat5e.poolsUsed.erase(pool.name);
		}
		if (IsPact(actor)) actor.spellbook.ChargeType(WizardBook);
		RechargePoolInnates(actor);
	}

	void LongRest(Actor& actor)
	{
		if (Rules().pools.empty()) return;
		actor.combat5e.poolsUsed.clear();
		actor.combat5e.metamagic = 0;
	}

	void SpellApplied(Actor& actor, const ResRef& spell)
	{
		const auto* spellRules = Rules().GetSpell(spell);
		if (spellRules && spellRules->shortRest) ShortRest(actor);
	}

	// --- metamagic ---

	bool Quickened(const Actor& actor, const ResRef& spell)
	{
		return (actor.combat5e.metamagic & FifthEditionRules::Quickened) && SlottedSpell(spell);
	}

	ieDword TwinTarget(const Actor& caster, const ResRef& spell, ieDword target)
	{
		if (!(caster.combat5e.metamagic & FifthEditionRules::Twinned) || !target || !SlottedSpell(spell)) return 0;
		const Map* area = caster.GetCurrentArea();
		const Actor* first = area ? area->GetActorByGlobalID(target) : nullptr;
		if (!first || first == &caster) return 0;
		// the nearest other creature on the first one's side, within 30 feet of it
		const unsigned int range = 30 * 16 / 5; // feet to map units, as the engine's personal distances
		const Actor* best = nullptr;
		unsigned int bestDistance = range + 1;
		for (const Actor* other : area->GetAllActorsInRadius(first->Pos, GA_NO_DEAD | GA_NO_UNSCHEDULED | GA_NO_HIDDEN, range)) {
			if (other == first || other == &caster || other->GetStat(IE_EA) == EA_INANIMATE) continue;
			const bool sameSide = (other->GetStat(IE_EA) >= EA_EVILCUTOFF) == (first->GetStat(IE_EA) >= EA_EVILCUTOFF);
			if (!sameSide) continue;
			const unsigned int distance = PersonalDistance(first, other);
			if (distance < bestDistance || (distance == bestDistance && best && other->GetGlobalID() < best->GetGlobalID())) {
				best = other;
				bestDistance = distance;
			}
		}
		return best ? best->GetGlobalID() : 0;
	}

	static EffectRef fx_damage_ref = { "Damage", -1 };
	static EffectRef fx_wing_buffet_ref = { "WingBuffet", -1 };

	void ModifySpellEffects(Actor& caster, const ResRef& spell, Projectile& projectile, EffectQueue& effects, ieDword target, bool hit)
	{
		const FifthEditionRules& rules = Rules();
		const auto* spellRules = rules.GetSpell(spell);
		const uint8_t metamagic = SlottedSpell(spell) ? caster.combat5e.metamagic : 0;
		EffectQueue::ResolveEffect(fx_damage_ref);
		const ieDword castingStat = rules.CastingAbility(caster);
		const int castingModifier = castingStat ? Modifier(caster, castingStat) : 0;
		const bool agonizing = spellRules && spellRules->addModState >= 0 && caster.HasSpellState(ieDword(spellRules->addModState));
		Effect* firstDamage = nullptr;
		auto it = effects.GetFirstEffect();
		while (Effect* fx = effects.GetNextEffect(it)) {
			if (fx->Opcode != ieDword(fx_damage_ref.opcode)) continue;
			if (!firstDamage) firstDamage = fx;
			// Agonizing Blast: the casting modifier on each beam's damage
			if (agonizing && castingModifier > 0) fx->Parameter1 += ieDword(castingModifier);
			// Empowered Spell: reroll up to CHA modifier dice, keeping the better; about a quarter die each
			if ((metamagic & FifthEditionRules::Empowered) && fx->DiceThrown && fx->DiceSides >= 4) {
				const int rerolled = std::min<int>(int(fx->DiceThrown), std::max(1, Modifier(caster, IE_CHR)));
				fx->Parameter1 += ieDword(rerolled * int(fx->DiceSides) / 4);
			}
		}
		if (!hit || !target) {
			// Careful Spell: the caster's allies are left out of an area spell
			if ((metamagic & FifthEditionRules::Careful) && projectile.Extension) {
				auto extension = MakeHolder<ProjectileExtension>(*projectile.Extension);
				extension->AFlags = (extension->AFlags & ~PAF_TARGET) | PAF_ENEMY;
				extension->APFlags &= ~APF_INVERT_TARGET;
				projectile.Extension = extension;
			}
			return;
		}
		const Map* area = caster.GetCurrentArea();
		const Actor* victim = area ? area->GetActorByGlobalID(target) : nullptr;
		// Hex: the mark's damage on a hit
		if (victim && firstDamage) {
			const int mark = MarkDamage(caster, *victim);
			if (mark > 0) firstDamage->Parameter1 += ieDword(mark);
		}
		// Repelling Blast: pushed away
		if (spellRules && spellRules->pushState >= 0 && caster.HasSpellState(ieDword(spellRules->pushState))) {
			auto push = EffectQueue::CreateEffect(fx_wing_buffet_ref, 4, 2, FX_DURATION_INSTANT_LIMITED);
			if (push) {
				push->Duration = 1;
				push->Source = caster.Pos;
				push->SourceRef = spell;
				effects.AddEffect(std::move(push));
			}
		}
	}

	int Beams(const Actor& caster, const FifthEditionRules::SpellRules& spellRules)
	{
		if (spellRules.beamLevels.empty()) return 1;
		const int level = int(caster.GetXPLevel(true));
		int beams = 1;
		for (const int from : spellRules.beamLevels) {
			if (level >= from) ++beams;
		}
		return beams;
	}

	// --- Hex, Deflect Attacks ---

	int MarkDamage(const Actor& attacker, const Actor& target)
	{
		const FifthEditionRules& rules = Rules();
		if (rules.spells.empty()) return 0;
		const ieDword id = attacker.GetGlobalID();
		auto it = target.fxqueue.GetFirstEffect();
		while (const Effect* fx = target.fxqueue.GetNextEffect(it)) {
			if (fx->CasterID != id || fx->TimingMode == FX_DURATION_JUST_EXPIRED) continue;
			const auto* spellRules = rules.GetSpell(fx->SourceRef);
			if (spellRules && spellRules->markDice > 0 && spellRules->markSides > 0) {
				return core->Roll(spellRules->markDice, spellRules->markSides, 0);
			}
		}
		return 0;
	}

	int Deflect(Actor& target, const Actor& attacker, int damage)
	{
		if (damage <= 0 || !Combat5e::Enabled() || !Combat5e::HasReaction(target) || Combat5e::Incapacitated(target)) return 0;
		const FifthEditionRules& rules = Rules();
		int level = 0;
		for (const auto& entry : rules.classes) {
			if (entry.second.deflectLevel <= 0) continue;
			const int classLevel = ClassLevel(target, entry.first);
			if (classLevel >= entry.second.deflectLevel) level = std::max(level, classLevel);
		}
		if (!level) return 0;
		if (Combat5e::GetSetting(target, DeflectAttacks) == ActorCombat5e::Setting::Never) return 0;
		(void) attacker;
		Combat5e::UseReaction(target);
		const int reduced = std::min(damage, core->Roll(1, 10, 0) + Modifier(target, IE_DEX) + level);
		if (core->HasFeedback(FT_COMBAT)) {
			displaymsg->DisplayStringName(fmt::format(u"Deflect Attacks: {} damage less", reduced), GUIColors::WHITE, &target);
		}
		return std::max(0, reduced);
	}

	int WeaponHit(Actor& attacker, Actor& target, int damage)
	{
		damage += MarkDamage(attacker, target);
		damage -= Deflect(target, attacker, damage);
		return std::max(0, damage);
	}

	// --- Unarmored Defense, Martial Arts ---

	int UnarmoredBonus(const Actor& actor)
	{
		const FifthEditionRules& rules = Rules();
		if (rules.classes.empty()) return 0;
		ieDword stat = 0;
		const auto* kit = Kit(actor);
		// a subclass's (kit's) Unarmored Defense comes with its features at level 3
		if (kit && kit->unarmoredStat && actor.GetXPLevel(true) >= 3) stat = kit->unarmoredStat;
		if (!stat) {
			for (const auto& entry : rules.classes) {
				if (entry.second.unarmoredStat && ClassLevel(actor, entry.first) > 0) {
					stat = entry.second.unarmoredStat;
					break;
				}
			}
		}
		if (!stat) return 0;
		const Inventory& inventory = actor.inventory;
		// body armour (robes are no armour), and for the monk's (WIS) any shield
		const int armorSlot = Inventory::GetArmorSlot();
		const CREItem* worn = inventory.GetSlotItem(ieDword(armorSlot));
		if (worn) {
			const Item* itm = gamedata->GetItem(worn->ItemResRef, true);
			if (itm) {
				const bool armour = itm->AnimationType.c_str()[1] == 'A';
				gamedata->FreeItem(itm, worn->ItemResRef, false);
				if (armour) return 0;
			}
		}
		if (stat == IE_WIS && inventory.GetShieldItemType() == 12 /* shield */) return 0;
		return std::max(0, Modifier(actor, stat));
	}

	bool BonusUnarmedStrike(const Actor& actor)
	{
		const FifthEditionRules& rules = Rules();
		if (rules.classes.empty() || !Combat5e::Enabled()) return false;
		bool martial = false;
		for (const auto& entry : rules.classes) {
			if (entry.second.martialArtsLevel > 0 && ClassLevel(actor, entry.first) >= entry.second.martialArtsLevel) martial = true;
		}
		if (!martial) return false;
		return actor.inventory.GetEquippedSlot() == Inventory::GetFistSlot();
	}

	// --- Dark One's Blessing ---

	void Killed(Actor& killer, const Actor& victim)
	{
		const auto* kit = Kit(killer);
		std::vector<ResRef> spells;
		if (kit && !kit->onKill.IsEmpty()) spells.push_back(kit->onKill);
		for (const auto& option : Rules().choiceOptions) {
			if (!option.onKill.IsEmpty() && HasFeature(killer, option)) spells.push_back(option.onKill);
		}
		if (spells.empty()) return;
		// only creatures hostile to the killer's side count
		if (killer.InParty && victim.GetStat(IE_EA) < EA_EVILCUTOFF) return;
		if (killer.GetXPLevel(true) < 3) return;
		for (const ResRef& spell : spells) {
			core->ApplySpell(spell, &killer, &killer, int(killer.GetXPLevel(true)));
		}
	}

	// --- class features chosen on the level-up screen ---

	bool HasFeature(const Actor& actor, const FifthEditionRules::ChoiceOption& option)
	{
		if (option.innate) return actor.spellbook.KnowSpell(option.option);
		return actor.fxqueue.HasSource(option.option) != nullptr;
	}

	static int ClassLevelOfGroup(const Actor& actor, const FifthEditionRules::ChoiceGroup& group)
	{
		if (!group.kit.empty()) {
			const std::string kit = KitRowName(actor);
			if (group.kit[0] == '!' ? kit == group.kit.substr(1) : kit != group.kit) return 0;
		}
		return ClassLevel(actor, group.classID);
	}

	int FeaturePicks(const Actor& actor, const FifthEditionRules::ChoiceGroup& group)
	{
		const int level = ClassLevelOfGroup(actor, group);
		if (level <= 0 || group.picks.empty()) return 0;
		return group.picks[size_t(std::min<int>(level, int(group.picks.size())) - 1)];
	}

	// the group's options the actor has, and those it could take at its class level
	static void CountOptions(const Actor& actor, const FifthEditionRules::ChoiceGroup& group, int& known, std::vector<ResRef>* open)
	{
		known = 0;
		const int level = ClassLevelOfGroup(actor, group);
		for (const auto& option : Rules().choiceOptions) {
			if (option.group != group.name) continue;
			if (HasFeature(actor, option)) {
				++known;
			} else if (open && level >= option.level) {
				open->push_back(option.option);
			}
		}
	}

	std::vector<FeatureChoice> FeatureChoices(const Actor& actor)
	{
		std::vector<FeatureChoice> result;
		for (const auto& group : Rules().choiceGroups) {
			const int picks = FeaturePicks(actor, group);
			if (picks <= 0) continue;
			FeatureChoice choice;
			int known = 0;
			CountOptions(actor, group, known, &choice.options);
			choice.group = group.name;
			choice.pending = std::min(picks - known, int(choice.options.size()));
			if (choice.pending > 0) result.push_back(std::move(choice));
		}
		return result;
	}

	bool CanChooseFeature(const Actor& actor, const ResRef& option, std::string* reason)
	{
		auto refuse = [reason](const char* why) {
			if (reason) *reason = why;
			return false;
		};
		const auto* choice = Rules().GetChoice(option);
		if (!choice) return refuse("not a feature option");
		const auto* group = Rules().GetChoiceGroup(choice->group);
		if (!group) return refuse("not a feature option");
		if (HasFeature(actor, *choice)) return refuse("already chosen");
		if (ClassLevelOfGroup(actor, *group) < choice->level) return refuse("class level too low");
		int known = 0;
		CountOptions(actor, *group, known, nullptr);
		if (known >= FeaturePicks(actor, *group)) return refuse("no choice left");
		return true;
	}

	bool ChooseFeature(Actor& actor, const ResRef& option)
	{
		if (!CanChooseFeature(actor, option)) return false;
		const auto* choice = Rules().GetChoice(option);
		if (choice->innate) {
			return actor.LearnSpell(option, LS_MEMO) == LSR_OK;
		}
		core->ApplySpell(option, &actor, &actor, 0);
		return HasFeature(actor, *choice);
	}
}

}
