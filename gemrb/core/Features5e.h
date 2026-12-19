// SPDX-FileCopyrightText: 2026 The GemRB Team
// SPDX-License-Identifier: GPL-2.0-or-later

// 5e class features (fork/5e/README.md "Class features"): resource pools (Focus, Sorcery Points), Pact Magic,
// spell costs and gains (Font of Magic), Metamagic, Eldritch Blast's beams and invocations, Hex's extra damage,
// Unarmored Defense, the monk's bonus unarmed strike and Deflect Attacks, short rests. Everything is switched on by
// tables (5ekit.2da, 5epools.2da, the class columns of 5eclass.2da and the feature columns of 5espells.2da): without
// them, nothing here changes a game.

#ifndef FEATURES5E_H
#define FEATURES5E_H

#include "exports.h"
#include "ie_types.h"

#include "Rules5e.h"

#include <functional>
#include <string>
#include <vector>

namespace GemRB {

class Actor;
class CREItem;
class EffectQueue;
class Game;
class Projectile;
struct WeaponInfo;

namespace Features5e {
	/** The reaction key of Deflect Attacks (reaction settings, prompts). */
	GEM_EXPORT extern const ResRef DeflectAttacks;
	/** The reaction key of Uncanny Dodge. */
	GEM_EXPORT extern const ResRef UncannyDodgeKey;

	/** The actor's kit rules (5ekit.2da), or nullptr. */
	GEM_EXPORT const FifthEditionRules::KitRules* Kit(const Actor& actor);
	/** The actor's level in a class (class ID, as 5eclass.2da), 0 without it. */
	GEM_EXPORT int ClassLevel(const Actor& actor, ieDword classID);

	/** The size of a pool for the actor (0: it has none). */
	GEM_EXPORT int PoolMax(const Actor& actor, const ResRef& pool);
	/** What is left of it. */
	GEM_EXPORT int PoolLeft(const Actor& actor, const ResRef& pool);
	/** Spends (amount > 0) or gives back (amount < 0) pool points, within 0 and the maximum. */
	GEM_EXPORT void ChangePool(Actor& actor, const ResRef& pool, int amount);

	/** Whether the actor can pay the spell's COST now (a pool's points, a ready slot); true for spells without one. */
	GEM_EXPORT bool CanPay(const Actor& actor, const ResRef& spell);
	/** The actor released the spell: its COST and GAIN, DISENGAGE, METAMAGIC; a pending metamagic is spent by a slotted spell. */
	GEM_EXPORT void SpellReleased(Actor& caster, const ResRef& spell);

	/** Pact Magic (5ekit.2da CASTER PACT): the casts of every slot level are one shared set, at the highest level. */
	GEM_EXPORT bool IsPact(const Actor& actor);
	/** The slot levels that are Pact Magic (1-5; above them Mystic Arcanum, one cast each per long rest); 0 without it. */
	GEM_EXPORT int PactLevels(const Actor& actor);
	/** The highest wizard slot level (1-9) the actor has; 0 none. */
	GEM_EXPORT int HighestSlotLevel(const Actor& actor);
	/** A Pact Magic caster spent a cast of spell (Actor::HandleCastingStance): the other levels' casts go too, it is upcast. */
	GEM_EXPORT void PactCast(Actor& caster, const ResRef& spell);

	/** A short rest (a REST SHORT spell applied to the actor): short-rest pools and Pact Magic slots come back. */
	GEM_EXPORT void ShortRest(Actor& actor);
	/** A long rest (Actor::Rest of 8 hours): every pool comes back. */
	GEM_EXPORT void LongRest(Actor& actor);
	/** A spell was applied to the actor (Interface::ApplySpell): a REST SHORT spell is a short rest. */
	GEM_EXPORT void SpellApplied(Actor& actor, const ResRef& spell);

	/** Quickened Spell: the actor's next slotted spell is cast as a bonus action. */
	GEM_EXPORT bool Quickened(const Actor& actor, const ResRef& spell);
	/** Twinned Spell: the second creature the actor's spell at target also hits (the nearest other enemy in reach); 0 none. */
	GEM_EXPORT ieDword TwinTarget(const Actor& caster, const ResRef& spell, ieDword target);
	/**
	 * Before the spell attack rolls (Combat5e::ModifySpellProjectile): Empowered and Careful metamagic, Agonizing
	 * Blast's modifier (ADDMOD), Repelling Blast's push (PUSH). Called once for each beam's effects.
	 */
	GEM_EXPORT void ModifySpellEffects(Actor& caster, const ResRef& spell, Projectile& projectile, EffectQueue& effects, ieDword target, bool hit);
	/** Eldritch Blast's beams (BEAMS): 1 + one per caster level reached. */
	GEM_EXPORT int Beams(const Actor& caster, const FifthEditionRules::SpellRules& spellRules);

	/** Hex (MARK): the extra damage of the attacker's hit on target, rolled; 0 when target bears no mark of the attacker. */
	GEM_EXPORT int MarkDamage(const Actor& attacker, const Actor& target);
	/** A weapon hit's damage after the class features: Hex, and the target's Deflect Attacks reaction. */
	GEM_EXPORT int WeaponHit(Actor& attacker, Actor& target, int damage);
	/** Deflect Attacks: the damage the target's reaction takes off (1d10 + DEX + monk level); 0 when it can't. */
	GEM_EXPORT int Deflect(Actor& target, const Actor& attacker, int damage);

	/** Unarmored Defense (5eclass.2da / 5ekit.2da UNARMORED): the ability's 5e modifier, while no armour (or shield for WIS) is worn. */
	GEM_EXPORT int UnarmoredBonus(const Actor& actor);
	/** Martial Arts (5eclass.2da MARTIAL): an unarmed monk's bonus-action strike this round. */
	GEM_EXPORT bool BonusUnarmedStrike(const Actor& actor);

	/** The actor killed a creature (Actor::Die): its kit's and its chosen options' ONKILL spells (Dark One's Blessing). */
	GEM_EXPORT void Killed(Actor& killer, const Actor& victim);

	// --- the 2014 wizard schools (rules-spec 7e; STATE_ rows of 5erules.2da) ---

	/**
	 * The caster's slotted spell killed victim (fx_damage): Grim Harvest (STATE_GRIM_HARVEST) heals the caster twice the
	 * spell's level, three times for a necromancy spell, once a round (STATE_GRIM_USED); not for undead or constructs.
	 */
	GEM_EXPORT void SpellKill(Actor& caster, const Actor& victim, const ResRef& spell);
	/** A creature the summoner summoned (Interface::SummonCreature): Durable Summons, Undead Thralls. */
	GEM_EXPORT void Summoned(const Actor& summoner, Actor& creature);
	/** Focused Conjuration: damage does not break the actor's concentration on its conjuration spell. */
	GEM_EXPORT bool ConcentrationKept(const Actor& actor);

	// --- the Transmuter's Stone (5estone.2da; 5espells.2da STONE) ---

	/** The tag a stone carries for its maker: a hash of the actor's scripting name (short name without one), never 0. */
	GEM_EXPORT uint32_t StoneMaker(const Actor& actor);
	/** The maker tag in a stone item's charge counters (Usages[1], Usages[2]); 0 for a stone made before the tags. */
	GEM_EXPORT uint32_t StoneTag(const CREItem& item);
	/** Whether the stone is the maker's current one: its tag is the maker's of the current generation, or it has none. */
	GEM_EXPORT bool StoneIsMakers(const CREItem& item, uint32_t maker);
	/** Whether the stone is the maker's, current or out of date (a stone made before it was made anew). */
	GEM_EXPORT bool StoneIsMakersAny(const CREItem& item, uint32_t maker);
	/** The maker's stone generation (the global B5ST<maker hash>, 0 before generations): each stone made is a new one. */
	GEM_EXPORT ieDword StoneGeneration(uint32_t maker);
	GEM_EXPORT ieVariable StoneGenerationVariable(uint32_t maker);
	/** The tag of the maker's stone of a generation (the first: the maker's hash itself). */
	GEM_EXPORT uint32_t StoneTagFor(uint32_t maker, ieDword generation);
	/** The tag of the maker's current stone. */
	GEM_EXPORT uint32_t StoneTagNow(uint32_t maker);
	/** Destroys the out-of-date stones wherever the loaded game keeps items (Unique5e::Tick, each tick): an area or
	 * store loaded again shows no stone that was made anew meanwhile; once a round unless now. Returns how many went. */
	GEM_EXPORT int SettleStones(Game& game, bool now = false);
	/** The stone the actor's chosen form and benefit make, or nullptr. */
	GEM_EXPORT const FifthEditionRules::Stone* StoneOf(const Actor& actor);
	/** Whether the actor's stone exists in the party (an inventory, a seat's hand). */
	GEM_EXPORT bool StoneCarried(const Actor& actor);
	/** Creates the actor's stone (tagged for a new generation, StoneTagNow) in its inventory (or at its feet) unless the party has the actor's already; whether it did. */
	GEM_EXPORT bool MakeStone(Actor& actor);
	/** Destroys the actor's own stone wherever it is (another wizard's of the same form and benefit stays) and takes its form and benefit back, to be chosen again. */
	GEM_EXPORT void ForgetStone(Actor& actor);
	/** Destroys every copy of item made by owner (StoneIsMakers): party inventories, the seats' hands, the loaded areas' creatures and containers. */
	GEM_EXPORT int DestroyItems(const Actor& owner, const ResRef& item);

	// --- feats and weapon mastery (5efeats.2da, 5emastry.2da, 5emprops.2da; STATE_ rows of 5erules.2da) ---

	/** What a weapon attack is (Actor::attackContext5e): the first of the actor's round, an opportunity attack. */
	enum AttackContext : uint8_t {
		FirstAttackOfRound = 1,
		OpportunityAttack = 2
	};
	/** Tough: 2 hit points per character level (STATE_TOUGH). */
	GEM_EXPORT int ExtraHitPoints(const Actor& actor);
	/**
	 * The weapon damage dice of a hit (Actor::ResolveAttack): Tavern Brawler's unarmed d4 with ones rolled again
	 * (STATE_TAVERN_BRAWLER), Savage Attacker's second roll on the first attack of a round, the better one kept
	 * (STATE_SAVAGE_ATTACKER). `roll` rolls the dice once (the attacker's luck included).
	 */
	GEM_EXPORT int WeaponDamageDice(const Actor& attacker, const WeaponInfo& wi, int dice, int sides, int bonus, uint8_t context,
					const std::function<int(int, int, int)>& roll);
	/**
	 * A weapon hit's damage after the feats and masteries: Great Weapon Master (+proficiency with a two-handed melee
	 * weapon), the target's Heavy Armor Master (-proficiency in heavy armour); the weapon's mastery property
	 * (Push, Sap, Slow, Topple, Vex, Cleave) when the attacker has mastered it; Sentinel's hold on an opportunity hit.
	 */
	GEM_EXPORT int FeatHit(Actor& attacker, Actor& target, const WeaponInfo& wi, int damage, int damageType, uint8_t context);
	/** A weapon miss: the Graze mastery deals the attack's ability modifier. */
	GEM_EXPORT void WeaponMiss(Actor& attacker, Actor& target, const WeaponInfo& wi, int damageType);
	/** Nick: the off-hand weapon's attack is part of the Attack action, not the bonus action. */
	GEM_EXPORT bool NickOffhand(const Actor& actor);
	/** The mastery property the actor has of a weapon proficiency (WEAPPROF.IDS), "" for none. */
	GEM_EXPORT std::string MasteryOf(const Actor& actor, int proficiency);

	// --- the 2024 classes (5eclass.2da SNEAK, UNCANNY, EVASION, RAGE, INSPIRE, REROLL; STATE_ rows of 5erules.2da) ---

	/** Rage's melee damage (+2, +3 at 9, +4 at 16 of the RAGE class) while in the RAGE state; 0 otherwise. */
	GEM_EXPORT int RageDamage(const Actor& actor);
	/** Sneak Attack's d6 (half the SNEAK class's level, rounded up); 0 without it. */
	GEM_EXPORT int SneakAttackDice(const Actor& actor);
	/**
	 * A weapon hit's damage after the 2024 class features (Actor::ResolveAttack, after WeaponHit): Rage, Frenzy,
	 * Brutal Strike, Sneak Attack (advantage is the attack roll's: 1, 0 or -1), Divine Strike, Radiant Strikes,
	 * Colossus Slayer, a NEXTHIT spell (Divine Smite), Fancy Footwork. Dice double on a critical hit.
	 */
	GEM_EXPORT int ClassHit(Actor& attacker, Actor& target, const WeaponInfo& wi, int damage, uint8_t context, int advantage, bool critical);
	/** Uncanny Dodge: the damage the target's reaction takes off a weapon hit (half); 0 when it can't. */
	GEM_EXPORT int UncannyDodge(Actor& target, int damage);
	/** Evasion: a DEX (breath) save-for-half's damage, 0 or half; -1 when the actor has no Evasion or it is not such a save. */
	GEM_EXPORT int EvasionDamage(const Actor& actor, ieDword saveTypes, bool saved, int damage);
	/** Indomitable (REROLL): a failed save may be rolled again; spends the pool and gives the class level as a bonus. */
	GEM_EXPORT bool RerollSave(Actor& actor, int& bonus);
	/** Bardic Inspiration (STATE_INSPIRED): the die's sides (use false) or a roll of it, spending the inspiration; 0 none. */
	GEM_EXPORT int InspirationDie(Actor& actor, bool use);
	/** Aura of Protection: the saving throw bonus of an ally paladin within 10 feet (or the actor's own). */
	GEM_EXPORT int SaveBonus(const Actor& actor);
	/** Attack advantage of the class features (Assassinate): 1 or 0. */
	GEM_EXPORT int AttackAdvantage(const Actor& attacker, const Actor& target);
	/** Any slotted spell the caster releases: Disciple of Life, Empowered Evocation, Sculpt Spells. */
	GEM_EXPORT void ModifyAnySpell(Actor& caster, const ResRef& spell, Projectile& projectile, EffectQueue& effects);

	// --- features given at a class level (5egrant.2da) ---

	/** Whether a 5egrant.2da row gives the actor this spell at its levels (its kit, its NEEDS option). */
	GEM_EXPORT bool GrantDue(const Actor& actor, const ResRef& spell);
	/** Applies the features the actor's class levels give and it lacks (Combat5e::ActorTick, a choice); how many. */
	GEM_EXPORT int GrantFeatures(Actor& actor);
	/**
	 * 5e free preparation (rules-spec 6.3): a party member's free-prepared priest book prepares from its class's whole
	 * list, so it learns the list's spells it lacks, up to the highest spell level it has slots of, as the engine's
	 * memorising priests learn it at a level-up (Spellbook.LearnPriestSpells): a companion joining, an old save's
	 * priest that chose its spells when priests cast spontaneously. Called when a character joins the party (also on
	 * load); how many it learnt.
	 */
	GEM_EXPORT int LearnPriestList(Actor& actor);

	// --- class features chosen on the level-up screen (5epicks.2da, 5echoice.2da) ---

	/** A group the actor has choices to make in: how many, and the options it may take now. */
	struct FeatureChoice {
		std::string group;
		int pending = 0;
		std::vector<ResRef> options;
	};
	/** Whether the actor has the option: its spell's effects (APPLY) or its innate ability (INNATE). */
	GEM_EXPORT bool HasFeature(const Actor& actor, const FifthEditionRules::ChoiceOption& option);
	/** How many options of the group the actor may have now (its class level's count; 0 for others). */
	GEM_EXPORT int FeaturePicks(const Actor& actor, const FifthEditionRules::ChoiceGroup& group);
	/** The groups with choices left to make (at least one option to take in each). */
	GEM_EXPORT std::vector<FeatureChoice> FeatureChoices(const Actor& actor);
	/** Whether the actor may take the option now; why not in reason. */
	GEM_EXPORT bool CanChooseFeature(const Actor& actor, const ResRef& option, std::string* reason = nullptr);
	/** Takes the option (CanChooseFeature first): applies its spell or learns its innate ability. */
	GEM_EXPORT bool ChooseFeature(Actor& actor, const ResRef& option);
}

}

#endif
