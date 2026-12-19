// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Combat5e.h"

#include "globals.h"
#include "ie_stats.h"

#include "DisplayMessage.h"
#include "Effect.h"
#include "EffectQueue.h"
#include "Features5e.h"
#include "Game.h"
#include "GameData.h"
#include "Interface.h"
#include "Map.h"
#include "Projectile.h"
#include "RNG.h"
#include "Rules5e.h"
#include "Spell.h"

#include "GUI/GameControl.h"
#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Strings/StringConversion.h"

#include <algorithm>
#include <functional>

namespace GemRB {

bool ActorCombat5e::Empty() const
{
	return !bonusRound && !reactionRound && !slottedRound && !disengageRound && !attackRound && concentration.IsEmpty() && upcastSpell.IsEmpty() &&
		!upcastLevels && reactionSettings.empty() && FeaturesEmpty();
}

bool ActorCombat5e::operator==(const ActorCombat5e& o) const
{
	return bonusRound == o.bonusRound && reactionRound == o.reactionRound && slottedRound == o.slottedRound &&
		disengageRound == o.disengageRound && attackRound == o.attackRound && concentration == o.concentration && upcastSpell == o.upcastSpell &&
		upcastLevels == o.upcastLevels && reactionSettings == o.reactionSettings && poolsUsed == o.poolsUsed && metamagic == o.metamagic;
}

namespace Combat5e {

	const ResRef OpportunityAttack = "*OPPORT";

	static const FifthEditionRules& Rules()
	{
		return FifthEditionRules::Active();
	}

	uint32_t Round(const Game& game)
	{
		// a turn-based fight counts its own rounds: one per round of turns (core/TurnBased5e.h)
		if (TurnBased5e::Governs(game)) return TurnBased5e::Round(game);
		const unsigned int size = std::max(1u, core->Time.round_size);
		return game.GameTime / size + 1;
	}

	uint32_t Round()
	{
		const Game* game = core->GetGame();
		return game ? Round(*game) : 1;
	}

	bool Enabled()
	{
		return Rules().actionEconomy;
	}

	bool HasBonusAction(const Actor& actor)
	{
		return actor.combat5e.bonusRound != Round();
	}

	void UseBonusAction(Actor& actor)
	{
		actor.combat5e.bonusRound = Round();
	}

	bool HasReaction(const Actor& actor)
	{
		return actor.combat5e.reactionRound != Round();
	}

	void UseReaction(Actor& actor)
	{
		actor.combat5e.reactionRound = Round();
	}

	bool Incapacitated(const Actor& actor)
	{
		const ieDword state = actor.GetStat(IE_STATE_ID);
		return (state & (STATE_DEAD | STATE_SLEEP | STATE_HELPLESS | STATE_PANIC | STATE_STUNNED)) || actor.Immobile() ||
			actor.GetStat(IE_AVATARREMOVAL) || !actor.ValidTarget(GA_NO_DEAD | GA_NO_UNSCHEDULED);
	}

	bool IsSlotted(const ResRef& spell)
	{
		const Spell* spl = gamedata->GetSpell(spell, true);
		if (!spl) return false;
		bool slotted = (spl->SpellType == IE_SPL_WIZARD || spl->SpellType == IE_SPL_PRIEST) && spl->SpellLevel >= 1;
		gamedata->FreeSpell(spl, spell, false);
		return slotted;
	}

	bool SlottedSpellBlocked(const Actor& actor, const ResRef& spell)
	{
		if (!Rules().oneSlottedSpell || actor.combat5e.slottedRound != Round()) return false;
		return IsSlotted(spell);
	}

	bool IsBonusActionSpell(const ResRef& spell)
	{
		if (!Enabled()) return false;
		const auto* rules = Rules().GetSpell(spell);
		return rules && rules->action == FifthEditionRules::SpellRules::Action::Bonus;
	}

	void NoteSpellCast(Actor& caster, const ResRef& spell)
	{
		const FifthEditionRules& rules = Rules();
		const auto* spellRules = rules.GetSpell(spell);
		const bool reaction = spellRules && spellRules->action == FifthEditionRules::SpellRules::Action::Reaction;
		// the 2024 rule counts the spells of the actor's own turn: reactions are not
		if (rules.oneSlottedSpell && !reaction && IsSlotted(spell)) {
			caster.combat5e.slottedRound = Round();
		}
		if (rules.concentration && spellRules && spellRules->concentration) {
			StartConcentration(caster, spell);
		}
	}

	// the timing modes of effects that are still in force (EffectQueue.cpp's fx_live)
	// an effect in force: applied timed effects are FX_DURATION_ABSOLUTE (EffectQueue turns 0 and 10 into it)
	static bool IsLive(ieWord timing)
	{
		static const bool live[] = { true, true, true, false, false, false, false, false, true, true, true, false };
		return timing == FX_DURATION_ABSOLUTE || (timing < sizeof(live) && live[timing]);
	}

	static EffectRef fx_damage_ref = { "Damage", -1 };
	static EffectRef fx_heal_ref = { "CurrentHPModifier", -1 };

	// damage and healing dice of the effects (crit: double; upcast: more)
	static void AddDice(EffectQueue& effects, int dice, int sides, bool doubleThem)
	{
		EffectQueue::ResolveEffect(fx_damage_ref);
		EffectQueue::ResolveEffect(fx_heal_ref);
		auto it = effects.GetFirstEffect();
		while (Effect* fx = effects.GetNextEffect(it)) {
			if (fx->Opcode != ieDword(fx_damage_ref.opcode) && fx->Opcode != ieDword(fx_heal_ref.opcode)) continue;
			if (dice > 0 && sides > 0) {
				if (!fx->DiceThrown || !fx->DiceSides) {
					fx->DiceSides = ieDword(sides);
				}
				fx->DiceThrown += ieDword(dice);
			}
			if (doubleThem) fx->DiceThrown *= 2;
		}
	}

	bool ModifySpellProjectile(Actor& caster, const ResRef& spell, Projectile& projectile, ieDword target)
	{
		const FifthEditionRules& rules = Rules();
		const auto* spellRules = rules.GetSpell(spell);
		EffectQueue& effects = projectile.GetEffects();
		// upcasting: the levels this cast was raised by (CommandVerb::Upcast5e)
		int levels = 0;
		if (rules.upcasting && caster.combat5e.upcastSpell == spell) {
			levels = caster.combat5e.upcastLevels;
		}
		// a 5e dispel works at its slot level (DISPEL_5E): the spell's 5e level, plus the levels it was raised by
		if (rules.dispel5e) {
			auto it = effects.GetFirstEffect();
			while (Effect* fx = effects.GetNextEffect(it)) {
				if (IsSpellDispel(*fx)) fx->SpellLevel = ieDword(Clamp(EffectSpellLevel(*fx) + levels, 0, 9));
			}
		}
		// subclass features on any slotted spell: Disciple of Life, Empowered Evocation, Sculpt Spells
		Features5e::ModifyAnySpell(caster, spell, projectile, effects);
		if (!spellRules) {
			// metamagic works on any slotted spell
			if (caster.combat5e.metamagic) Features5e::ModifySpellEffects(caster, spell, projectile, effects, target, target != 0);
			return true;
		}

		if (levels > 0) {
			AddDice(effects, spellRules->upcastDice * levels, spellRules->upcastSides, false);
			const int repeats = spellRules->upcastRepeat * levels;
			if (repeats > 0) {
				std::vector<Effect> originals;
				auto it = effects.GetFirstEffect();
				while (const Effect* fx = effects.GetNextEffect(it)) {
					originals.push_back(*fx);
				}
				for (int i = 0; i < repeats; ++i) {
					for (const Effect& fx : originals) {
						effects.AddEffect(std::make_unique<Effect>(fx));
					}
				}
			}
		}

		// a spell attack roll against an actor target
		Map* area = caster.GetCurrentArea();
		Actor* victim = target && area ? area->GetActorByGlobalID(target) : nullptr;
		if (spellRules->attack == FifthEditionRules::SpellRules::Attack::None || !victim || victim == &caster) {
			Features5e::ModifySpellEffects(caster, spell, projectile, effects, target, target != 0);
			return true;
		}

		const Spell* spl = gamedata->GetSpell(spell, true);
		const int spellLevel = spl ? int(spl->SpellLevel) : 0;
		if (spl) gamedata->FreeSpell(spl, spell, false);

		const bool ranged = spellRules->attack == FifthEditionRules::SpellRules::Attack::Ranged;
		int advantage = rules.AttackAdvantage(caster, victim, ranged);
		// Innate Sorcery: advantage on the caster's spell attacks
		if (rules.spellAdvantageState >= 0 && caster.HasSpellState(ieDword(rules.spellAdvantageState))) {
			advantage = advantage < 0 ? 0 : 1;
		}
		const int bonus = rules.SpellAttackBonus(caster, spellLevel + levels);
		// rules-spec 2: AC_5e = 20 - AC_ie
		const int armorClass = 20 - victim->AC.GetTotal();

		// each beam (Eldritch Blast) rolls its own attack and carries its own copy of the effects
		const int beams = Features5e::Beams(caster, *spellRules);
		std::vector<Effect> originals;
		if (beams > 1) {
			auto it = effects.GetFirstEffect();
			while (const Effect* fx = effects.GetNextEffect(it)) {
				originals.push_back(*fx);
			}
		}
		EffectQueue hits;
		bool anyHit = false;
		for (int beam = 0; beam < beams; ++beam) {
			int roll = RAND(1, 20);
			if (advantage) {
				const int second = RAND(1, 20);
				roll = advantage > 0 ? std::max(roll, second) : std::min(roll, second);
			}
			const bool critical = roll == 20;
			const bool hit = critical || (roll != 1 && roll + bonus >= armorClass);

			if (core->HasFeedback(FT_TOHIT)) {
				String msg = fmt::format(u"Spell attack {} (d20 {} + {}) vs. AC {}: {}", roll + bonus, roll, bonus, armorClass,
							 critical ? u"critical hit" : (hit ? u"hit" : u"miss"));
				displaymsg->DisplayStringName(std::move(msg), GUIColors::WHITE, &caster);
			}
			if (!hit) continue;
			anyHit = true;
			if (beams == 1) {
				if (critical) AddDice(effects, 0, 0, true);
				Features5e::ModifySpellEffects(caster, spell, projectile, effects, target, true);
				break;
			}
			EffectQueue copy;
			for (const Effect& fx : originals) {
				copy.AddEffect(std::make_unique<Effect>(fx));
			}
			if (critical) AddDice(copy, 0, 0, true);
			Features5e::ModifySpellEffects(caster, spell, projectile, copy, target, true);
			auto it = copy.GetFirstEffect();
			while (const Effect* fx = copy.GetNextEffect(it)) {
				hits.AddEffect(std::make_unique<Effect>(*fx));
			}
		}
		if (!anyHit) {
			// the projectile still flies, harmlessly
			effects = EffectQueue();
			return false;
		}
		if (beams > 1) effects = std::move(hits);
		victim->AttackedBy(&caster);
		return true;
	}

	void SetUpcast(Actor& actor, const ResRef& spell, int levels)
	{
		actor.combat5e.upcastSpell = levels > 0 ? spell : ResRef();
		actor.combat5e.upcastLevels = uint8_t(Clamp(levels, 0, 9));
	}

	// the lowest prepared-book level with a ready slot for a cast of spell (0-based), its book type; -1 if none
	static int PreparedSlot(const Actor& actor, const ResRef& spell, int& type, int& spellLevel)
	{
		if (!Rules().upcasting || !actor.InParty || spell.IsEmpty()) return -1;
		const Spellbook& book = actor.spellbook;
		spellLevel = book.PreparedLevel(spell, type);
		if (spellLevel < 0) return -1;
		for (unsigned int level = unsigned(spellLevel); level < book.GetSpellLevelCount(type); ++level) {
			if (book.ReadyCharges(type, level) > 0) return int(level);
		}
		return -1;
	}

	bool CanCastPrepared(const Actor& actor, const ResRef& spell)
	{
		int type = 0;
		int spellLevel = 0;
		return PreparedSlot(actor, spell, type, spellLevel) >= 0;
	}

	bool CastPrepared(Actor& actor, const ResRef& spell)
	{
		int type = 0;
		int spellLevel = 0;
		const int level = PreparedSlot(actor, spell, type, spellLevel);
		if (level < 0 || !actor.spellbook.DepleteLevelCharge(type, unsigned(level))) return false;
		if (level > spellLevel) SetUpcast(actor, spell, level - spellLevel);
		return true;
	}

	// --- 5e Dispel Magic (DISPEL_5E) ---

	static EffectRef fx_dispel_ref = { "DispelEffects", -1 };

	bool IsSpellDispel(const Effect& fx)
	{
		EffectQueue::ResolveEffect(fx_dispel_ref);
		if (fx_dispel_ref.opcode < 0 || fx.Opcode != ieDword(fx_dispel_ref.opcode)) return false;
		// by level (caster level or Parameter1); 0 dispels everything, as before
		const ieDword mode = fx.Parameter2 & 3;
		if (mode != 1 && mode != 2) return false;
		// a spell's effects carry the 0xffff slot (Spell::GetEffectBlock); an item's its inventory slot
		return fx.InventorySlot == 0xffff && !fx.SourceRef.IsEmpty();
	}

	bool HasSpellDispel(const EffectQueue& effects)
	{
		if (!Rules().dispel5e) return false;
		auto it = effects.GetFirstEffect();
		while (const Effect* fx = effects.GetNextEffect(it)) {
			if (IsSpellDispel(*fx)) return true;
		}
		return false;
	}

	int EffectSpellLevel(const Effect& fx)
	{
		const auto* spellRules = Rules().GetSpell(fx.SourceRef);
		if (spellRules && spellRules->level > 0) return spellRules->level;
		if (!fx.SourceRef.IsEmpty() && gamedata->Exists(fx.SourceRef, IE_SPL_CLASS_ID, true)) {
			const Spell* spl = gamedata->GetSpell(fx.SourceRef, true);
			if (spl) {
				const int level = int(spl->SpellLevel);
				gamedata->FreeSpell(spl, fx.SourceRef, false);
				return Clamp(level, 0, 9);
			}
		}
		return Clamp(int(fx.Power), 0, 9);
	}

	int DispelCheckModifier(const Actor* caster)
	{
		if (!caster) return 0;
		const ieDword casting = Rules().CastingAbility(*caster);
		if (casting) return FifthEditionRules::AbilityModifier(int(caster->GetStat(casting)));
		// a creature without a casting class: its best mental ability (a 5e monster's spellcasting ability)
		int best = FifthEditionRules::AbilityModifier(int(caster->GetStat(IE_INT)));
		best = std::max(best, FifthEditionRules::AbilityModifier(int(caster->GetStat(IE_WIS))));
		best = std::max(best, FifthEditionRules::AbilityModifier(int(caster->GetStat(IE_CHR))));
		return best;
	}

	int Dispel(Actor& target, const Effect& dispeller)
	{
		const FifthEditionRules& rules = Rules();
		const int slotLevel = Clamp(int(dispeller.SpellLevel), 0, 9);
		const Game* game = core->GetGame();
		const Actor* caster = game ? game->GetActorByGlobalID(dispeller.CasterID) : nullptr;
		if (!caster && target.GetCurrentArea()) caster = target.GetCurrentArea()->GetActorByGlobalID(dispeller.CasterID);
		const int modifier = DispelCheckModifier(caster);
		// one decision per spell: its source and caster, in the queue's order (the same on every machine)
		std::vector<std::pair<std::pair<ResRef, ieDword>, bool>> decided;
		int ended = 0;
		auto it = target.fxqueue.GetFirstEffect();
		while (Effect* fx = target.fxqueue.GetNextEffect(it)) {
			if (fx == &dispeller || !IsLive(fx->TimingMode)) continue;
			const auto* spellRules = rules.GetSpell(fx->SourceRef);
			const bool marked = spellRules && spellRules->dispel && (fx->TimingMode == FX_DURATION_ABSOLUTE || fx->TimingMode == FX_DURATION_INSTANT_LIMITED || fx->TimingMode == FX_DURATION_INSTANT_LIMITED_TICKS);
			if (!(fx->Resistance & FX_CAN_DISPEL) && !marked) continue;
			const auto key = std::make_pair(fx->SourceRef, fx->CasterID);
			auto found = std::find_if(decided.begin(), decided.end(), [&key](const auto& d) { return d.first == key; });
			if (found == decided.end()) {
				const int level = EffectSpellLevel(*fx);
				bool ends = level <= slotLevel;
				if (!ends) {
					const int roll = RAND(1, 20);
					const int dc = 10 + level;
					ends = roll + modifier >= dc;
					if (core->HasFeedback(FT_COMBAT) && caster) {
						const Spell* spl = gamedata->Exists(fx->SourceRef, IE_SPL_CLASS_ID, true) ? gamedata->GetSpell(fx->SourceRef, true) : nullptr;
						String name = spl ? core->GetString(spl->SpellName) : StringFromUtf8(fx->SourceRef.c_str());
						if (spl) gamedata->FreeSpell(spl, fx->SourceRef, false);
						String msg = fmt::format(u"Dispel check {} (d20 {} + {}) vs. DC {}: {} {}", roll + modifier, roll, modifier, dc, name,
									 ends ? u"ends" : u"holds");
						displaymsg->DisplayStringName(std::move(msg), GUIColors::WHITE, caster);
					}
				}
				decided.emplace_back(key, ends);
				if (ends) ++ended;
				found = decided.end() - 1;
			}
			if (found->second) fx->TimingMode = FX_DURATION_JUST_EXPIRED;
		}
		return ended;
	}

	// --- reaction settings ---

	ActorCombat5e::Setting DefaultSetting(const Actor& actor, const ResRef& reaction)
	{
		if (!PlayerControlled(actor)) return ActorCombat5e::Setting::Always;
		if (reaction == OpportunityAttack) return ActorCombat5e::Setting::Always;
		return IsSlotted(reaction) ? ActorCombat5e::Setting::Ask : ActorCombat5e::Setting::Always;
	}

	ActorCombat5e::Setting GetSetting(const Actor& actor, const ResRef& reaction)
	{
		auto it = actor.combat5e.reactionSettings.find(reaction);
		ActorCombat5e::Setting setting = it == actor.combat5e.reactionSettings.end() ? DefaultSetting(actor, reaction) : ActorCombat5e::Setting(it->second);
		// nobody to ask for a creature the players don't control
		if (setting == ActorCombat5e::Setting::Ask && !PlayerControlled(actor)) setting = ActorCombat5e::Setting::Always;
		return setting;
	}

	void SetSetting(Actor& actor, const ResRef& reaction, ActorCombat5e::Setting setting)
	{
		if (setting == DefaultSetting(actor, reaction)) {
			actor.combat5e.reactionSettings.erase(reaction);
		} else {
			actor.combat5e.reactionSettings[reaction] = uint8_t(setting);
		}
	}

	bool PlayerControlled(const Actor& actor)
	{
		return actor.InParty || actor.GetStat(IE_EA) <= EA_CHARMED;
	}

	// --- opportunity attacks ---

	void Disengage(Actor& actor)
	{
		actor.combat5e.disengageRound = Round();
	}

	bool Disengaged(const Actor& actor)
	{
		return actor.combat5e.disengageRound == Round();
	}

	unsigned int MeleeReach(const Actor& actor)
	{
		const WeaponInfo& wi = actor.weaponInfo[0];
		if (!wi.extHeader || !(wi.wflags & WEAPON_MELEE)) return 0;
		return actor.GetWeaponRange(false);
	}

	bool InReach(const Actor& threatener, const Actor& mover, const Point& pos)
	{
		const unsigned int reach = MeleeReach(threatener);
		if (!reach) return false;
		long distance = long(PersonalDistance(pos, &threatener)) - long(mover.CircleSize2Radius()) * 4;
		distance = std::max(0L, distance);
		const float_t angle = AngleFromPoints(threatener.Pos, pos);
		return float_t(distance) <= Feet2Pixels(int(reach), angle);
	}

	// whether threatener may take an opportunity attack against mover at all (not where)
	static bool CanThreaten(const Actor& threatener, const Actor& mover)
	{
		if (&threatener == &mover || threatener.GetCurrentArea() != mover.GetCurrentArea()) return false;
		if (EARelation(&threatener, &mover) != EAR_HOSTILE) return false;
		if (Incapacitated(threatener) || !MeleeReach(threatener)) return false;
		// it must see the one leaving
		if (mover.IsInvisibleTo(&threatener)) return false;
		return true;
	}

	std::vector<Actor*> Threateners(const Actor& mover)
	{
		std::vector<Actor*> found;
		const Map* area = mover.GetCurrentArea();
		if (!area) return found;
		for (Actor* other : area->GetAllActors()) {
			if (CanThreaten(*other, mover) && InReach(*other, mover, mover.Pos)) found.push_back(other);
		}
		return found;
	}

	static void TakeOpportunityAttack(Actor& attacker, Actor& mover)
	{
		UseReaction(attacker);
		if (core->HasFeedback(FT_COMBAT)) {
			displaymsg->DisplayStringName(fmt::format(u"Opportunity attack: {}", mover.GetName()), GUIColors::WHITE, &attacker);
		}
		attacker.OpportunityAttack5e(&mover);
	}

	void AfterStep(Actor& mover, const Point& oldPos)
	{
		if (!Enabled() || !Rules().opportunityAttacks || mover.Pos == oldPos || Disengaged(mover)) return;
		Map* area = mover.GetCurrentArea();
		Game* game = core->GetGame();
		if (!area || !game) return;
		// a copy: an attack can kill and remove actors
		const std::vector<Actor*> others = area->GetAllActors();
		for (Actor* other : others) {
			if (!HasReaction(*other) || !CanThreaten(*other, mover)) continue;
			if (!InReach(*other, mover, oldPos) || InReach(*other, mover, mover.Pos)) continue;
			switch (GetSetting(*other, OpportunityAttack)) {
				case ActorCombat5e::Setting::Never:
					break;
				case ActorCombat5e::Setting::Ask:
					Ask(*game, *other, OpportunityAttack, mover);
					break;
				default:
					TakeOpportunityAttack(*other, mover);
					break;
			}
			if (mover.GetStat(IE_STATE_ID) & STATE_DEAD) break;
		}
	}

	Actor* AvoidProvoking(Actor& attacker, const Scriptable* target)
	{
		if (!Enabled() || !Rules().opportunityAttacks || PlayerControlled(attacker) || Disengaged(attacker)) return nullptr;
		std::vector<Actor*> threats = Threateners(attacker);
		if (threats.empty()) return nullptr;
		// the target itself in reach: no need to move away from anyone
		for (const Actor* threat : threats) {
			if (threat == target) return nullptr;
		}
		// an enemy already in reach to fight instead: the nearest, then the lowest ID (deterministic)
		Actor* best = nullptr;
		for (Actor* threat : threats) {
			if (threat->IsInvisibleTo(&attacker) || !threat->ValidTarget(GA_NO_DEAD | GA_NO_HIDDEN | GA_NO_UNSCHEDULED)) continue;
			if (!best || SquaredDistance(threat, &attacker) < SquaredDistance(best, &attacker) ||
			    (SquaredDistance(threat, &attacker) == SquaredDistance(best, &attacker) && threat->GetGlobalID() < best->GetGlobalID())) {
				best = threat;
			}
		}
		if (best && MeleeReach(attacker) && WithinPersonalRange(&attacker, best, int(attacker.GetWeaponRange(false)))) return best;
		// none to fight: leave carefully, spending the round's attacks on Disengage, while they are unused
		if (attacker.combat5e.attackRound != Round()) {
			Disengage(attacker);
			attacker.attackcount = 0;
			// in a turn-based fight the Disengage action is the turn's action
			TurnBased5e::UseAction(attacker);
			Log(COMBAT, "Combat5e", "{} disengages", fmt::WideToChar { attacker.GetShortName() });
		}
		return nullptr;
	}

	// --- concentration ---

	static void ForEachActor(Game& game, const std::function<void(Actor&)>& visit)
	{
		for (size_t i = 0; i < game.GetLoadedMapCount(); ++i) {
			const Map* map = game.GetMap(unsigned(i));
			if (!map) continue;
			for (Actor* actor : map->GetAllActors()) {
				visit(*actor);
			}
		}
	}

	void StartConcentration(Actor& caster, const ResRef& spell)
	{
		if (!caster.combat5e.concentration.IsEmpty() && caster.combat5e.concentration != spell) {
			EndConcentration(caster);
		}
		caster.combat5e.concentration = spell;
	}

	void EndConcentration(Actor& caster)
	{
		const ResRef spell = caster.combat5e.concentration;
		if (spell.IsEmpty()) return;
		caster.combat5e.concentration.Reset();
		Game* game = core->GetGame();
		if (!game) return;
		const ieDword casterID = caster.GetGlobalID();
		ForEachActor(*game, [&](Actor& actor) {
			auto it = actor.fxqueue.GetFirstEffect();
			bool changed = false;
			while (Effect* fx = actor.fxqueue.GetNextEffect(it)) {
				if (fx->SourceRef != spell || fx->CasterID != casterID || !IsLive(fx->TimingMode)) continue;
				fx->TimingMode = FX_DURATION_JUST_EXPIRED;
				changed = true;
			}
			if (changed) actor.RefreshEffects();
		});
		if (core->HasFeedback(FT_COMBAT)) {
			const Spell* spl = gamedata->GetSpell(spell, true);
			String name = spl ? core->GetString(spl->SpellName) : StringFromUtf8(spell.c_str());
			if (spl) gamedata->FreeSpell(spl, spell, false);
			displaymsg->DisplayStringName(fmt::format(u"Concentration lost: {}", name), GUIColors::LIGHTGREY, &caster);
		}
	}

	int ConcentrationDC(int damage)
	{
		return std::max(10, damage / 2);
	}

	void ConcentrationCheck(Actor& actor, int damage)
	{
		if (actor.combat5e.concentration.IsEmpty() || damage <= 0 || !Rules().concentration) return;
		if (actor.GetStat(IE_STATE_ID) & STATE_DEAD) {
			EndConcentration(actor);
			return;
		}
		// Focused Conjuration: no save needed
		if (Features5e::ConcentrationKept(actor)) return;
		const FifthEditionRules& rules = Rules();
		// a CON save: the engine's death save is the 5e CON save (rules-spec 4)
		constexpr ieDword conSave = 2;
		int roll = RAND(1, 20);
		int advantage = rules.SaveAdvantage(actor, conSave);
		// War Caster: advantage on concentration saves (cancelled by a disadvantage)
		if (rules.HasNamedState(actor, "WAR_CASTER")) advantage = advantage < 0 ? 0 : 1;
		if (advantage) {
			const int second = RAND(1, 20);
			roll = advantage > 0 ? std::max(roll, second) : std::min(roll, second);
		}
		const int modifier = rules.saves ? rules.SaveModifier(actor, conSave) : FifthEditionRules::AbilityModifier(int(actor.GetStat(IE_CON)));
		const int dc = ConcentrationDC(damage);
		const bool kept = roll + modifier >= dc;
		if (core->HasFeedback(FT_COMBAT)) {
			displaymsg->DisplayStringName(fmt::format(u"Concentration: {} (d20 {}) vs. DC {}", roll + modifier, roll, dc),
						      kept ? GUIColors::WHITE : GUIColors::LIGHTGREY, &actor);
		}
		if (!kept) EndConcentration(actor);
	}

	void ExpireConcentration(Actor& actor)
	{
		const ResRef spell = actor.combat5e.concentration;
		if (spell.IsEmpty()) return;
		Game* game = core->GetGame();
		if (!game) return;
		if (Incapacitated(actor)) {
			EndConcentration(actor);
			return;
		}
		const ieDword casterID = actor.GetGlobalID();
		bool live = false;
		ForEachActor(*game, [&](Actor& other) {
			if (live) return;
			auto it = other.fxqueue.GetFirstEffect();
			while (const Effect* fx = other.fxqueue.GetNextEffect(it)) {
				if (fx->SourceRef == spell && fx->CasterID == casterID && IsLive(fx->TimingMode)) {
					live = true;
					return;
				}
			}
		});
		if (!live) actor.combat5e.concentration.Reset();
	}

	// --- reactions ---

	ResRef ReadyReactionSpell(const Actor& actor, int trigger)
	{
		if (!Enabled()) return ResRef();
		// the spells' table order is the resref order: deterministic
		for (const auto& entry : Rules().spells) {
			const auto& spell = entry.second;
			if (spell.action != FifthEditionRules::SpellRules::Action::Reaction || int(spell.trigger) != trigger) continue;
			if (!const_cast<Actor&>(actor).spellbook.HaveSpell(entry.first, 0)) continue;
			if (GetSetting(actor, entry.first) == ActorCombat5e::Setting::Never) continue;
			return entry.first;
		}
		return ResRef();
	}

	static bool CanReact(const Actor& actor)
	{
		return Enabled() && HasReaction(actor) && !Incapacitated(actor);
	}

	// casts a reaction spell at once (no casting time), from its slot
	static void CastReaction(Actor& actor, const ResRef& spell, Scriptable* target)
	{
		UseReaction(actor);
		if (core->HasFeedback(FT_COMBAT)) {
			const Spell* spl = gamedata->GetSpell(spell, true);
			String name = spl ? core->GetString(spl->SpellName) : StringFromUtf8(spell.c_str());
			if (spl) gamedata->FreeSpell(spl, spell, false);
			displaymsg->DisplayStringName(fmt::format(u"Reaction: {}", name), GUIColors::WHITE, &actor);
		}
		actor.DirectlyCastSpell(target ? target : &actor, spell, 0, true, true);
	}

	int ReactToHit(Actor& target, Actor& attacker, int margin)
	{
		if (!CanReact(target) || margin <= 0) return 0;
		const ResRef spell = ReadyReactionSpell(target, int(FifthEditionRules::SpellRules::Trigger::Hit));
		if (spell.IsEmpty()) return 0;
		const auto* rules = Rules().GetSpell(spell);
		const int bonus = rules ? rules->reactionAC : 0;
		if (GetSetting(target, spell) == ActorCombat5e::Setting::Ask) {
			// the player decides: this hit stands, the spell protects from the next ones (fork/5e/README.md)
			Game* game = core->GetGame();
			if (game) Ask(*game, target, spell, attacker);
			return 0;
		}
		// Always: only when it turns this hit into a miss (no slot spent for nothing)
		if (bonus < margin) return 0;
		CastReaction(target, spell, &target);
		return bonus;
	}

	void ReactToDamage(Actor& target, Actor* hitter)
	{
		if (!hitter || hitter == &target || !CanReact(target) || EARelation(&target, hitter) != EAR_HOSTILE) return;
		if (hitter->GetStat(IE_STATE_ID) & STATE_DEAD || hitter->GetCurrentArea() != target.GetCurrentArea()) return;
		const ResRef spell = ReadyReactionSpell(target, int(FifthEditionRules::SpellRules::Trigger::Damaged));
		if (spell.IsEmpty()) return;
		if (GetSetting(target, spell) == ActorCombat5e::Setting::Ask) {
			Game* game = core->GetGame();
			if (game) Ask(*game, target, spell, *hitter);
			return;
		}
		CastReaction(target, spell, hitter);
	}

	static void Counter(Actor& reactor, const ResRef& spell, Actor& caster)
	{
		CastReaction(reactor, spell, &caster);
		// the counterspell: the enemy's spell fails
		caster.InterruptCasting = true;
	}

	void ReactToSpell(Actor& caster)
	{
		if (!Enabled()) return;
		Map* area = caster.GetCurrentArea();
		Game* game = core->GetGame();
		if (!area || !game) return;
		const std::vector<Actor*> others = area->GetAllActors();
		for (Actor* other : others) {
			if (other == &caster || !CanReact(*other) || EARelation(other, &caster) != EAR_HOSTILE) continue;
			if (caster.IsInvisibleTo(other) || !WithinRange(other, caster.Pos, int(other->GetVisualRange()))) continue;
			const ResRef spell = ReadyReactionSpell(*other, int(FifthEditionRules::SpellRules::Trigger::EnemySpell));
			if (spell.IsEmpty()) continue;
			if (GetSetting(*other, spell) == ActorCombat5e::Setting::Ask) {
				Ask(*game, *other, spell, caster);
			} else {
				Counter(*other, spell, caster);
			}
			return; // one counter is enough
		}
	}

	// --- asking ---

	void Ask(Game& game, Actor& actor, const ResRef& reaction, const Actor& source)
	{
		// one question per reactor at a time
		for (const ReactionPrompt5e& prompt : game.reactionPrompts5e) {
			if (prompt.actor == actor.GetGlobalID()) return;
		}
		ReactionPrompt5e prompt;
		prompt.id = game.nextReactionPrompt5e++;
		prompt.actor = actor.GetGlobalID();
		prompt.reaction = reaction;
		prompt.source = source.GetGlobalID();
		prompt.tick = game.RealTime;
		game.reactionPrompts5e.push_back(prompt);
		// like an auto-pause: everyone's game stops (multiplayer too) until it is answered
		core->SetPause(PauseState::On, PF_QUIET);
		if (!core->GetGameControl()) game.SetPaused(true);
		Log(COMBAT, "Combat5e", "{} may react ({}) to {}: asking", fmt::WideToChar { actor.GetShortName() }, reaction, fmt::WideToChar { source.GetShortName() });
	}

	bool Answer(Game& game, uint32_t id, bool take)
	{
		auto& prompts = game.reactionPrompts5e;
		auto it = std::find_if(prompts.begin(), prompts.end(), [id](const ReactionPrompt5e& p) { return p.id == id; });
		if (it == prompts.end()) return false;
		const ReactionPrompt5e prompt = *it;
		prompts.erase(it);
		if (!take) return true;
		Actor* actor = game.GetActorByGlobalID(prompt.actor);
		Actor* source = game.GetActorByGlobalID(prompt.source);
		if (!actor || !source || !CanReact(*actor) || actor->GetCurrentArea() != source->GetCurrentArea()) return true;
		if (prompt.reaction == OpportunityAttack) {
			// it has just left the reach: the attack catches it on the way out
			if (!CanThreaten(*actor, *source)) return true;
			TakeOpportunityAttack(*actor, *source);
			return true;
		}
		if (!actor->spellbook.HaveSpell(prompt.reaction, 0)) return true;
		const auto* rules = Rules().GetSpell(prompt.reaction);
		if (!rules) return true;
		switch (rules->trigger) {
			case FifthEditionRules::SpellRules::Trigger::Hit:
				CastReaction(*actor, prompt.reaction, actor);
				break;
			case FifthEditionRules::SpellRules::Trigger::EnemySpell:
				Counter(*actor, prompt.reaction, *source);
				break;
			default:
				CastReaction(*actor, prompt.reaction, source);
				break;
		}
		return true;
	}

	void DropStalePrompts(Game& game)
	{
		auto& prompts = game.reactionPrompts5e;
		if (prompts.empty()) return;
		prompts.erase(std::remove_if(prompts.begin(), prompts.end(), [&game](const ReactionPrompt5e& p) { return p.tick < game.RealTime; }), prompts.end());
	}

	void ActorTick(Actor& actor)
	{
		const Game* game = core->GetGame();
		if (!game) return;
		// 5e free preparation: depleted memorisations (an old save, a companion joining, an effect) become spent slots
		if (actor.InParty) actor.spellbook.NormalizeFreePrepared();
		// once a round, at its start; in a turn-based fight at the start of the creature's turn (TurnStart)
		if (TurnBased5e::Governs(*game)) return;
		if (game->GameTime % std::max(1u, core->Time.round_size) != 0) return;
		TurnStart(actor);
	}

	void TurnStart(Actor& actor)
	{
		if (!actor.combat5e.concentration.IsEmpty()) ExpireConcentration(actor);
		// class features of the party's levels (5egrant.2da)
		if (actor.InParty) Features5e::GrantFeatures(actor);
	}
}

}
