// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The 5e action economy and the combat rules built on it (rules-spec 7a, 6; fork/5e/README.md):
// bonus actions and reactions per 6-second round, opportunity attacks and Disengage, the one
// slotted spell per round, concentration, spell attack rolls and upcasting. Everything is off
// unless 5erules.2da and 5espells.2da switch it on (core/Rules5e.h).
//
// All of it is simulation state: the tokens, concentration and reaction settings live on the
// actor (ActorCombat5e), the open reaction questions on the game; both are hashed
// (core/StateHash.cpp) and saved (core/SimulationSave.h, chunks C5EA and C5EG), and players
// change them only through commands (CommandVerb::Reaction5e, ...).

#ifndef COMBAT5E_H
#define COMBAT5E_H

#include "exports.h"
#include "ie_types.h"

#include "Region.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace GemRB {

class Actor;
class EffectQueue;
class Game;
struct Effect;
class Projectile;
class Scriptable;
class Map;

/** One actor's 5e combat state (rules-spec 7a). Empty() for everyone in a game without the rules. */
struct GEM_EXPORT ActorCombat5e {
	/** What an actor does when a reaction can fire: Always, Never, or pause and Ask its player. */
	enum class Setting : uint8_t {
		Always = 0,
		Never = 1,
		Ask = 2
	};

	// the rounds (Combat5e::Round: 1 + game time / round size) in which each was last used; 0 never
	uint32_t bonusRound = 0; // the bonus action
	uint32_t reactionRound = 0; // the reaction
	uint32_t slottedRound = 0; // a spell from a spell slot (ONE_SLOTTED_SPELL)
	uint32_t disengageRound = 0; // Disengage: moving provokes no opportunity attacks this round
	uint32_t attackRound = 0; // the actor made a weapon attack (its action)
	ResRef concentration; // the concentration spell the actor keeps up
	ResRef upcastSpell; // the next cast of this spell is upcast
	uint8_t upcastLevels = 0; // by this many slot levels
	std::map<ResRef, uint8_t> reactionSettings; // Setting by reaction (Combat5e::OpportunityAttack or a spell), non-default ones
	// class features (core/Features5e.h)
	std::map<ResRef, uint8_t> poolsUsed; // spent Focus, Sorcery Points ... by 5epools.2da row, until a rest
	uint8_t metamagic = 0; // FifthEditionRules::Metamagic bits for the actor's next slotted spell
	/** No class feature state (saved and hashed apart, so actors without any stay as before). */
	bool FeaturesEmpty() const { return poolsUsed.empty() && !metamagic; }

	bool Empty() const;
	bool operator==(const ActorCombat5e& other) const;
	bool operator!=(const ActorCombat5e& other) const { return !(*this == other); }
};

/** A reaction waiting for its player's answer (Setting::Ask): the game is paused until then. */
struct GEM_EXPORT ReactionPrompt5e {
	uint32_t id = 0;
	ieDword actor = 0; // who may react (global ID)
	ResRef reaction; // Combat5e::OpportunityAttack or the reaction spell
	ieDword source = 0; // the creature that triggered it (the one leaving reach, hitting, casting)
	uint32_t tick = 0; // Game::RealTime when asked

	bool operator==(const ReactionPrompt5e& o) const
	{
		return id == o.id && actor == o.actor && reaction == o.reaction && source == o.source && tick == o.tick;
	}
};

namespace Combat5e {
	/** The reaction key of opportunity attacks (reaction settings, prompts). */
	GEM_EXPORT extern const ResRef OpportunityAttack;

	/** The game's current round: 1 + game time / round size (6 seconds). */
	GEM_EXPORT uint32_t Round(const Game& game);
	GEM_EXPORT uint32_t Round();

	/** ACTION_ECONOMY is on. */
	GEM_EXPORT bool Enabled();

	GEM_EXPORT bool HasBonusAction(const Actor& actor);
	GEM_EXPORT void UseBonusAction(Actor& actor);
	GEM_EXPORT bool HasReaction(const Actor& actor);
	GEM_EXPORT void UseReaction(Actor& actor);
	/** Whether the actor is in no state to react (helpless, asleep, dead, panicking). */
	GEM_EXPORT bool Incapacitated(const Actor& actor);

	/** A spell cast from a spell slot: a wizard or priest spell of level 1 or more. */
	GEM_EXPORT bool IsSlotted(const ResRef& spell);
	/** ONE_SLOTTED_SPELL: whether the actor may not cast this spell now (it cast a slotted one this round). */
	GEM_EXPORT bool SlottedSpellBlocked(const Actor& actor, const ResRef& spell);
	/** A bonus-action spell (5espells.2da ACTION B) with the switch on. */
	GEM_EXPORT bool IsBonusActionSpell(const ResRef& spell);

	/**
	 * The actor released a spell (Scriptable::CreateProjectile): remembers a slotted spell's round,
	 * starts concentration on a concentration spell (ending the one before).
	 */
	GEM_EXPORT void NoteSpellCast(Actor& caster, const ResRef& spell);
	/**
	 * Spell attack rolls and upcasting (5espells.2da ATTACK, UPDICE, UPREPEAT) for a projectile the actor
	 * launches at target (0 for a point): a miss empties the projectile, a critical hit doubles its damage
	 * dice, upcasting adds dice and repeats. Returns false when the attack missed.
	 */
	GEM_EXPORT bool ModifySpellProjectile(Actor& caster, const ResRef& spell, Projectile& projectile, ieDword target);

	/**
	 * Upcasting (CommandVerb::Upcast5e): the actor's next cast of spell is upcast by levels slot levels.
	 */
	GEM_EXPORT void SetUpcast(Actor& actor, const ResRef& spell, int levels);
	/**
	 * 2024 prepared casting (UPCASTING, rules-spec 6.4): a party member casts a prepared spell (memorised in a
	 * wizard or priest book that isn't spontaneous) whose own memorisations are spent from another ready slot:
	 * of its level, else the lowest higher level, which upcasts it. Whether there is such a slot.
	 */
	GEM_EXPORT bool CanCastPrepared(const Actor& actor, const ResRef& spell);
	/** Spends that slot for a cast of spell (Actor::HandleCastingStance); false if there is none. */
	GEM_EXPORT bool CastPrepared(Actor& actor, const ResRef& spell);

	// 5e Dispel Magic (DISPEL_5E, rules-spec 6.7)
	/** A dispel by level (opcode 58, Parameter2 1 or 2) that a spell carries (DISPEL_5E rules it); not an item's. */
	GEM_EXPORT bool IsSpellDispel(const Effect& fx);
	/** The block of effects holds such a dispel: it reaches the target through its spell protections (it targets them). */
	GEM_EXPORT bool HasSpellDispel(const EffectQueue& effects);
	/** The 5e level of the spell an effect comes from: 5espells.2da LEVEL, else the spell file's, else the effect's power. */
	GEM_EXPORT int EffectSpellLevel(const Effect& fx);
	/** The dispeller's ability check modifier: its spellcasting ability's, else the best of INT, WIS and CHA; 0 without a caster. */
	GEM_EXPORT int DispelCheckModifier(const Actor* caster);
	/**
	 * dispeller (of slot level dispeller.SpellLevel) ends the spells on target: each spell (the effects of one source and
	 * caster) of that level or lower, a higher one on d20 + DispelCheckModifier >= 10 + its level, one roll per spell.
	 * Candidates are the dispellable effects and those of 5espells.2da DISPEL spells; nothing equipped or permanent of the
	 * latter. Returns how many spells ended.
	 */
	GEM_EXPORT int Dispel(Actor& target, const Effect& dispeller);

	// reaction settings
	GEM_EXPORT ActorCombat5e::Setting GetSetting(const Actor& actor, const ResRef& reaction);
	/** Default: opportunity attacks and spells without a slot Always, slotted reaction spells Ask; non-party actors never Ask. */
	GEM_EXPORT ActorCombat5e::Setting DefaultSetting(const Actor& actor, const ResRef& reaction);
	GEM_EXPORT void SetSetting(Actor& actor, const ResRef& reaction, ActorCombat5e::Setting setting);

	// opportunity attacks (OPPORTUNITY_ATTACKS) and Disengage
	/** The actor takes the Disengage action: its movement provokes no opportunity attacks this round. */
	GEM_EXPORT void Disengage(Actor& actor);
	GEM_EXPORT bool Disengaged(const Actor& actor);
	/** The reach (feet) of the actor's melee attacks; 0 without a melee weapon. */
	GEM_EXPORT unsigned int MeleeReach(const Actor& actor);
	/** Whether threatener's melee reach holds a creature at pos. */
	GEM_EXPORT bool InReach(const Actor& threatener, const Actor& mover, const Point& pos);
	/** The creatures that threaten mover (hostile, able to react, with mover in reach) at its position. */
	GEM_EXPORT std::vector<Actor*> Threateners(const Actor& mover);
	/** mover stepped from oldPos: everyone whose reach it left may take an opportunity attack. */
	GEM_EXPORT void AfterStep(Actor& mover, const Point& oldPos);
	/**
	 * AI (OPPORTUNITY_ATTACKS): an attacker about to walk to target while an enemy threatens it. Returns an enemy in
	 * reach to fight instead, or nullptr; with none, it Disengages if its round's attacks are unused.
	 */
	GEM_EXPORT Actor* AvoidProvoking(Actor& attacker, const Scriptable* target);
	/** Whether the actor's commands come from a player (party members and creatures charmed by the party). */
	GEM_EXPORT bool PlayerControlled(const Actor& actor);

	// concentration (CONCENTRATION)
	GEM_EXPORT void StartConcentration(Actor& caster, const ResRef& spell);
	/** Ends the actor's concentration: the effects of its concentration spell end on everyone. */
	GEM_EXPORT void EndConcentration(Actor& caster);
	/** The actor took damage: a CON save, DC max(10, damage / 2), or concentration ends. */
	GEM_EXPORT void ConcentrationCheck(Actor& actor, int damage);
	/** The CON save's DC for this much damage. */
	GEM_EXPORT int ConcentrationDC(int damage);
	/** Concentration on an expired spell (no effect of it is left) ends; called once a round. */
	GEM_EXPORT void ExpireConcentration(Actor& actor);

	// reactions
	/**
	 * target was hit by attacker, by margin (1 = hit exactly): a HIT reaction (Shield) may turn it into a miss.
	 * Returns the AC bonus to count against this attack (0 none); the attack misses when it is >= margin.
	 */
	GEM_EXPORT int ReactToHit(Actor& target, Actor& attacker, int margin);
	/** target took damage from hitter: DAMAGED reactions (Hellish Rebuke). */
	GEM_EXPORT void ReactToDamage(Actor& target, Actor* hitter);
	/** caster began casting: enemies with SPELL reactions (Counterspell) in sight may interrupt it. */
	GEM_EXPORT void ReactToSpell(Actor& caster);
	/** The reaction spell (5espells.2da ACTION R) of a trigger that the actor can cast now; empty for none. */
	GEM_EXPORT ResRef ReadyReactionSpell(const Actor& actor, int trigger);

	// asking (Setting::Ask)
	/** Pauses the game and asks the actor's player whether to take the reaction against source. */
	GEM_EXPORT void Ask(Game& game, Actor& actor, const ResRef& reaction, const Actor& source);
	/** The player's answer to prompt id (CommandVerb::Reaction5e): the reaction now, or not. False for no such prompt. */
	GEM_EXPORT bool Answer(Game& game, uint32_t id, bool take);
	/** Prompts nobody answered before the game went on are dropped (declined). */
	GEM_EXPORT void DropStalePrompts(Game& game);

	/** Once per tick for each actor in a running area (Map::UpdateScripts): concentration and expired upcasts. */
	GEM_EXPORT void ActorTick(Actor& actor);
	/** What happens once a round at its start (concentration ending, class features); a turn-based fight's turn start. */
	GEM_EXPORT void TurnStart(Actor& actor);
}

}

#endif
