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

	// --- feats and weapon mastery ---

	static int ProficiencyOf(const Actor& actor)
	{
		return FifthEditionRules::ProficiencyBonus(Rules().ProficiencyLevel(actor));
	}

	static int CharacterLevel(const Actor& actor);

	int ExtraHitPoints(const Actor& actor)
	{
		if (!Rules().HasNamedState(actor, "TOUGH")) return 0;
		return 2 * std::max(1, CharacterLevel(actor));
	}

	int WeaponDamageDice(const Actor& attacker, const WeaponInfo& wi, int dice, int sides, int bonus, uint8_t context, const std::function<int(int, int, int)>& roll)
	{
		const FifthEditionRules& rules = Rules();
		const bool fist = wi.slot == Inventory::GetFistSlot();
		// Tavern Brawler: unarmed strikes deal 1d4, and a 1 is rolled again
		const bool brawler = fist && rules.HasNamedState(attacker, "TAVERN_BRAWLER");
		if (brawler && dice == 1 && sides < 4) sides = 4;
		auto once = [&]() {
			int damage = roll(dice, sides, bonus);
			if (brawler && damage - bonus == 1) damage = roll(dice, sides, bonus);
			return damage;
		};
		int damage = once();
		// Savage Attacker: once a turn (the round's first attack), the damage dice twice, the better roll kept
		if (context & FirstAttackOfRound && rules.HasNamedState(attacker, "SAVAGE_ATTACKER")) {
			damage = std::max(damage, once());
		}
		return damage;
	}

	std::string MasteryOf(const Actor& actor, int proficiency)
	{
		for (const auto& mastery : Rules().masteries) {
			if (mastery.proficiency != proficiency) continue;
			const auto* choice = Rules().GetChoice(mastery.option);
			if (choice ? HasFeature(actor, *choice) : actor.fxqueue.HasSource(mastery.option) != nullptr) return mastery.property;
		}
		return "";
	}

	// body armour of the heavy kinds (chain, splint, plate: the item's animation 3A or 4A)
	static bool HeavyArmour(const Actor& actor)
	{
		const CREItem* worn = actor.inventory.GetSlotItem(ieDword(Inventory::GetArmorSlot()));
		if (!worn) return false;
		const Item* itm = gamedata->GetItem(worn->ItemResRef, true);
		if (!itm) return false;
		const char* anim = itm->AnimationType.c_str();
		const bool heavy = anim[1] == 'A' && (anim[0] == '3' || anim[0] == '4');
		gamedata->FreeItem(itm, worn->ItemResRef, false);
		return heavy;
	}

	// the ability modifier of a weapon attack: DEX for ranged weapons, else STR (finesse picks the better)
	static int AttackAbilityModifier(const Actor& attacker, const WeaponInfo& wi)
	{
		const int str = FifthEditionRules::AbilityModifier(int(attacker.GetStat(IE_STR)));
		const int dex = FifthEditionRules::AbilityModifier(int(attacker.GetStat(IE_DEX)));
		if (wi.wflags & WEAPON_RANGED) return dex;
		if (wi.wflags & WEAPON_FINESSE) return std::max(str, dex);
		return str;
	}

	static void ApplyPropertySpell(Actor& attacker, Actor& target, const FifthEditionRules::MasteryProperty& prop)
	{
		if (prop.spell.IsEmpty()) return;
		Actor& on = prop.self ? attacker : target;
		core->ApplySpell(prop.spell, &on, &attacker, int(attacker.GetXPLevel(true)));
	}

	static void Mastery(Actor& attacker, Actor& target, const WeaponInfo& wi, int damageType, uint8_t context)
	{
		const std::string property = MasteryOf(attacker, wi.prof);
		if (property.empty()) return;
		const FifthEditionRules& rules = Rules();
		const auto propIt = rules.masteryProperties.find(property);
		if (property == "PUSH") {
			// 10 feet away from the attacker, unless the target is large
			if (target.GetStat(IE_MC_FLAGS) & MC_LARGE_CREATURE) return;
			static EffectRef fx_wing_buffet_ref = { "WingBuffet", -1 };
			auto push = EffectQueue::CreateEffect(fx_wing_buffet_ref, 4, 2, FX_DURATION_INSTANT_LIMITED);
			if (!push) return;
			push->Duration = 1;
			push->Source = attacker.Pos;
			core->ApplyEffect(std::move(push), &target, &attacker);
		} else if (property == "CLEAVE") {
			// once a turn: the weapon's dice (no modifier) to the nearest other enemy within reach
			if (!(context & FirstAttackOfRound) || !(wi.wflags & WEAPON_MELEE) || !wi.extHeader || !attacker.GetCurrentArea()) return;
			const Map* area = attacker.GetCurrentArea();
			std::vector<Actor*> near = area->GetAllActorsInRadius(attacker.Pos, GA_NO_DEAD | GA_NO_NEUTRAL | GA_NO_ALLY | GA_NO_SELF | GA_NO_UNSCHEDULED | GA_NO_HIDDEN,
									      wi.range ? wi.range : 1, &attacker);
			Actor* second = nullptr;
			for (Actor* other : near) {
				if (other == &target || other->GetStat(IE_STATE_ID) & STATE_DEAD) continue;
				if (!second || Distance(attacker.Pos, other->Pos) < Distance(attacker.Pos, second->Pos)) second = other;
			}
			if (!second) return;
			const int damage = core->Roll(wi.extHeader->DiceThrown, wi.extHeader->DiceSides, 0);
			if (damage > 0) second->Damage(damage, damageType, &attacker);
		} else if (propIt != rules.masteryProperties.end()) {
			const FifthEditionRules::MasteryProperty& prop = propIt->second;
			if (prop.save) {
				// a CON save (the engine's death save) against 8 + proficiency + the attack's ability modifier
				constexpr ieDword conSave = 2;
				const int dc = 8 + ProficiencyOf(attacker) + AttackAbilityModifier(attacker, wi);
				int roll = RAND(1, 20);
				const int advantage = rules.SaveAdvantage(target, conSave);
				if (advantage) {
					const int other = RAND(1, 20);
					roll = advantage > 0 ? std::max(roll, other) : std::min(roll, other);
				}
				const int modifier = rules.saves ? rules.SaveModifier(target, conSave) : FifthEditionRules::AbilityModifier(int(target.GetStat(IE_CON)));
				if (roll + modifier >= dc) return;
			}
			ApplyPropertySpell(attacker, target, prop);
		}
	}

	int FeatHit(Actor& attacker, Actor& target, const WeaponInfo& wi, int damage, int damageType, uint8_t context)
	{
		const FifthEditionRules& rules = Rules();
		if (!rules.loaded) return damage;
		// Great Weapon Master: a heavy (two-handed melee) weapon's hit deals the proficiency bonus more
		if (wi.wflags & WEAPON_MELEE && wi.itemflags & IE_INV_ITEM_TWOHANDED && rules.HasNamedState(attacker, "GREAT_WEAPON_MASTER")) {
			damage += ProficiencyOf(attacker);
		}
		// Heavy Armor Master: bludgeoning, piercing and slashing damage less by the proficiency bonus in heavy armour
		if (rules.HasNamedState(target, "HEAVY_ARMOR_MASTER") && HeavyArmour(target)) {
			damage = std::max(0, damage - ProficiencyOf(target));
		}
		Mastery(attacker, target, wi, damageType, context);
		// Sentinel: a creature hit by its opportunity attack stops
		if (context & OpportunityAttack && rules.HasNamedState(attacker, "SENTINEL")) {
			const auto it = rules.masteryProperties.find("SENTINEL");
			if (it != rules.masteryProperties.end()) ApplyPropertySpell(attacker, target, it->second);
		}
		return damage;
	}

	void WeaponMiss(Actor& attacker, Actor& target, const WeaponInfo& wi, int damageType)
	{
		if (!Rules().loaded || MasteryOf(attacker, wi.prof) != "GRAZE") return;
		const int damage = AttackAbilityModifier(attacker, wi);
		if (damage > 0) target.Damage(damage, damageType, &attacker);
	}

	bool NickOffhand(const Actor& actor)
	{
		if (!Rules().loaded) return false;
		const WeaponInfo& offhand = actor.weaponInfo[1];
		return offhand.extHeader && MasteryOf(actor, offhand.prof) == "NICK";
	}

	// --- class features chosen on the level-up screen ---

	static const FifthEditionRules::Feat* FeatOf(const FifthEditionRules::ChoiceOption& option)
	{
		return Rules().GetFeat(option.option);
	}

	// how many times the actor has the option: a repeatable feat (an Ability Score Improvement) once per
	// FEAT_MARKER effect it left, anything else once or not at all
	static int OptionCount(const Actor& actor, const FifthEditionRules::ChoiceOption& option)
	{
		if (option.innate) return actor.spellbook.KnowSpell(option.option) ? 1 : 0;
		const auto* feat = FeatOf(option);
		const int marker = Rules().featMarkerState;
		if (feat && feat->repeatable && marker >= 0) {
			static EffectRef fx_set_state_ref = { "State:Set", -1 };
			return int(actor.fxqueue.CountEffects(fx_set_state_ref, 0xffffffff, ieDword(marker), ResRef(), option.option));
		}
		return actor.fxqueue.HasSource(option.option) != nullptr ? 1 : 0;
	}

	bool HasFeature(const Actor& actor, const FifthEditionRules::ChoiceOption& option)
	{
		return OptionCount(actor, option) > 0;
	}

	static int CharacterLevel(const Actor& actor);

	static int ClassLevelOfGroup(const Actor& actor, const FifthEditionRules::ChoiceGroup& group)
	{
		if (group.raceID) return actor.GetBase(IE_RACE) == group.raceID ? CharacterLevel(actor) : 0;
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

	// a family's picks (the sum of its groups') and its highest class level among them
	static void FamilyPicks(const Actor& actor, const std::string& family, int& picks, int& level)
	{
		picks = 0;
		level = 0;
		for (const auto& group : Rules().choiceGroups) {
			if (group.Family() != family) continue;
			picks += FeaturePicks(actor, group);
			level = std::max(level, ClassLevelOfGroup(actor, group));
		}
	}

	// the character level a feat's LEVEL is compared with
	static int CharacterLevel(const Actor& actor)
	{
		const int level5e = Rules().CharacterLevel(actor);
		if (level5e > 0) return level5e;
		if (!actor.classLevels5e.Empty()) return actor.classLevels5e.Total();
		return int(actor.GetXPLevel(false));
	}

	// whether a feat may be taken now (besides having picks left): its level, prerequisites, repeats and the cap
	static bool FeatAllowed(const Actor& actor, const FifthEditionRules::ChoiceOption& option, std::string* reason)
	{
		auto refuse = [reason](std::string why) {
			if (reason) *reason = std::move(why);
			return false;
		};
		const auto* feat = FeatOf(option);
		if (!feat) return true;
		if (OptionCount(actor, option) > 0 && !feat->repeatable) return refuse("already chosen");
		if (CharacterLevel(actor) < feat->level) return refuse("character level too low");
		static const std::array<unsigned int, 6> stats { IE_STR, IE_DEX, IE_CON, IE_INT, IE_WIS, IE_CHR };
		if (!feat->prerequisites.empty()) {
			bool met = false;
			for (const auto& alternative : feat->prerequisites) {
				met = met || std::all_of(alternative.begin(), alternative.end(), [&actor](const FifthEditionRules::AbilityMinimum& minimum) {
					      return int(actor.GetBase(minimum.stat)) >= minimum.score;
				      });
			}
			if (!met) return refuse("prerequisites not met");
		}
		for (const auto& increase : feat->increases) {
			if (int(actor.GetBase(stats[size_t(increase.first)])) + increase.second > Rules().abilityCap) return refuse("an ability would go above its cap");
		}
		return true;
	}

	// the family's options the actor has (repeats counted), and those it could take at its class level
	static void CountOptions(const Actor& actor, const std::string& family, int level, int& known, std::vector<ResRef>* open)
	{
		known = 0;
		for (const auto& option : Rules().choiceOptions) {
			if (option.group != family) continue;
			const int count = OptionCount(actor, option);
			known += count;
			const auto* feat = FeatOf(option);
			if (count > 0 && !(feat && feat->repeatable)) continue;
			if (open && level >= option.level && FeatAllowed(actor, option, nullptr)) {
				open->push_back(option.option);
			}
		}
		// the origin feat of the character's background was not a pick
		const auto* background = Rules().BackgroundOf(actor);
		if (background && !background->feat.IsEmpty()) {
			const auto* choice = Rules().GetChoice(background->feat);
			if (choice && choice->group == family && OptionCount(actor, *choice) > 0) --known;
		}
	}

	std::vector<FeatureChoice> FeatureChoices(const Actor& actor)
	{
		std::vector<FeatureChoice> result;
		std::vector<std::string> families;
		for (const auto& group : Rules().choiceGroups) {
			if (std::find(families.begin(), families.end(), group.Family()) == families.end()) families.push_back(group.Family());
		}
		for (const std::string& family : families) {
			int picks = 0;
			int level = 0;
			FamilyPicks(actor, family, picks, level);
			if (picks <= 0) continue;
			FeatureChoice choice;
			int known = 0;
			CountOptions(actor, family, level, known, &choice.options);
			choice.group = family;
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
		int picks = 0;
		int level = 0;
		FamilyPicks(actor, choice->group, picks, level);
		const auto* feat = FeatOf(*choice);
		if (HasFeature(actor, *choice) && !(feat && feat->repeatable)) return refuse("already chosen");
		if (level < choice->level) return refuse("class level too low");
		if (!FeatAllowed(actor, *choice, reason)) return false;
		int known = 0;
		CountOptions(actor, choice->group, level, known, nullptr);
		if (known >= picks) return refuse("no choice left");
		return true;
	}

	bool ChooseFeature(Actor& actor, const ResRef& option)
	{
		if (!CanChooseFeature(actor, option)) return false;
		const auto* choice = Rules().GetChoice(option);
		if (choice->innate) {
			return actor.LearnSpell(option, LS_MEMO) == LSR_OK;
		}
		const int before = OptionCount(actor, *choice);
		core->ApplySpell(option, &actor, &actor, 0);
		return OptionCount(actor, *choice) > before;
	}
}

}
