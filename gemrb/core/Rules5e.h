// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Optional D&D 5th edition rules, switched on by game data (fork/5e/README.md).
// Without the tables every switch is off and the engine plays by the game's own rules.

#ifndef RULES5E_H
#define RULES5E_H

#include "exports.h"
#include "ie_types.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace GemRB {

class TableMgr;

class Actor;
struct Effect;

/**
 * The 5e rule switches of a game: read once from 5erules.2da (switches), 5eclass.2da (per class
 * data) and 5esavedc.2da (DCs of casters without a casting class) when the game is created, and
 * kept with the game, so every peer of a game plays by the same rules.
 */
/**
 * The class levels of a character with 5e per-class levels (5erules.2da PER_CLASS_LEVELS), by class ID
 * (CLASS.IDS: 1 mage, 2 fighter, ...). Empty for every other character. Game state: hashed with the actor
 * (core/StateHash.cpp) and kept in the save sidecar (core/SimulationSave.h), since no CRE field can hold it.
 */
struct GEM_EXPORT ClassLevels5e {
	static constexpr ieDword MaxClassID = 32;

	std::array<uint8_t, MaxClassID> levels {};

	bool Empty() const;
	int Get(ieDword classID) const;
	void Set(ieDword classID, int level);
	/** The character level: the sum of the class levels. */
	int Total() const;
	/** The classes taken (level > 0) as (class ID, level), by class ID. */
	std::vector<std::pair<ieDword, int>> Taken() const;
	bool operator==(const ClassLevels5e& other) const { return levels == other.levels; }
	bool operator!=(const ClassLevels5e& other) const { return levels != other.levels; }
};

struct GEM_EXPORT FifthEditionRules {
	/** An ability score of at least this much (a PREREQ term of 5eclass.2da, e.g. STR13). */
	struct AbilityMinimum {
		ieDword stat = 0; // IE_STR, ...
		int score = 0;
	};

	struct ClassRules {
		int bookType = -1; // replaces the BOOKTYPE of clskills.2da (with CLASS_BOOKTYPES); -1 keeps it
		ieDword castingStat = 0; // IE_INT, IE_WIS, IE_CHA, ...: the spell save DC ability; 0 for none
		ieDword saveProficiencies = 0; // saving throw types, bits as in the effect's save field (1 spell ... 16 polymorph)
		// PREREQ: the multiclassing prerequisites, alternatives of minimums that must all be met
		// ("STR13|DEX13", "DEX13+WIS13"); empty for none
		std::vector<std::vector<AbilityMinimum>> prerequisites;
		// class features (core/Features5e.h)
		ieDword unarmoredStat = 0; // UNARMORED: unarmoured AC is 10 + DEX + this ability's modifier (IE_WIS, ...); 0 none
		int martialArtsLevel = 0; // MARTIAL: from this class level an unarmed strike as the bonus action; 0 none
		int deflectLevel = 0; // DEFLECT: from this class level the Deflect Attacks reaction; 0 none
		// the 2024 classes (core/Features5e.h): from these class levels; 0 none
		int sneakLevel = 0; // SNEAK: Sneak Attack, ceil(level / 2) d6 once a round
		int uncannyLevel = 0; // UNCANNY: Uncanny Dodge, a reaction that halves a weapon hit
		int evasionLevel = 0; // EVASION: Evasion, DEX (breath) saves for half take none, or half on a failure
		int rageLevel = 0; // RAGE: the class whose level gives Rage's damage (+2, +3 at 9, +4 at 16)
		int inspireLevel = 0; // INSPIRE: the class whose level gives Bardic Inspiration's die (d6, d8 at 5, d10 at 10, d12 at 15)
		ResRef rerollPool; // REROLL: a pool spent to reroll a failed save, + the class level (Indomitable)
	};

	/** A kit's 5e data, from 5ekit.2da (rows: kitlist.2da ROWNAMEs): what it changes of its class's. */
	struct KitRules {
		std::string rowName;
		std::string slotTable; // MAGESPELL: the wizard slot table instead of the class's; "" keeps it
		std::string knownTable; // KNOWN: the known spells table instead of the class's; "" keeps it
		bool pact = false; // CASTER PACT: Pact Magic, the slots come back on a short rest (all at the highest level)
		ieDword unarmoredStat = 0; // UNARMORED, as the class column; 0 keeps the class's
		ResRef onKill; // ONKILL: a spell applied to the character when it kills a hostile creature
		int unarmoredLevel = 3; // UNARMOREDLV: the kit level its UNARMORED starts at (a subclass's: 3)
		int pactLevels = 5; // with CASTER PACT: the slot levels that are Pact Magic (2024: 1-5); above them Mystic Arcanum
	};

	/** A resource pool (5epools.2da: Focus, Sorcery Points): its size by class level, refreshed by a rest. */
	struct PoolRules {
		ResRef name;
		ieDword classID = 0; // CLASS
		std::string kit; // KIT: "" any kit, a kit row name only that kit, "!NAME" any kit but that one
		int fromLevel = 1; // FROM: the class level it starts at
		int fixed = 0; // MAX: a number, or LEVEL (perLevel): the class level
		bool perLevel = true;
		bool shortRest = false; // REST: SHORT (short and long) or LONG
		// the 2024 classes' forms of MAX and REST
		int perLevelTimes = 1; // MAX LEVEL*N: N times the class level (Lay on Hands)
		ieDword abilityStat = 0; // MAX CHA (STR ... CHA): the ability's modifier, at least 1 (Bardic Inspiration)
		std::vector<int> byLevel; // MAX a,b,c,...: by class level (1, 2, ...), the last one goes on (Rage)
		bool shortOne = false; // REST ONE: a short rest gives one back, a long rest all (Second Wind, Channel Divinity)
		int shortFrom = 0; // REST SHORT:N: short rests refill it from class level N, long rests before (Bardic Inspiration)
		ResRef needs; // NEEDS: only with this option (a subclass's spell, 5echoice.2da) on the character
		// RECOVER: WIZARD or PRIEST, a short rest spends a point to bring back spent slots of that book, up to half the
		// class level in slot levels (Arcane Recovery, Natural Recovery); -1 none, 0 priest, 1 wizard
		int recoverBook = -1;
		/** Whether a short rest at this class level refills it. */
		bool ShortRestAt(int level) const { return shortRest && level >= shortFrom; }
	};
	/**
	 * A class feature given at a class level (5egrant.2da, rows: the spell applied to the character): the engine applies
	 * it once when the character reaches the level (and has the NEEDS option), so a party member always has the features
	 * of its levels. The spell leaves an effect on the character (a marker state), by which it counts as given.
	 */
	struct Grant {
		ResRef spell;
		ieDword classID = 0; // CLASS
		std::string kit; // KIT: as PoolRules::kit
		int level = 1; // LEVEL: the class level
		ResRef needs; // NEEDS: an option (5echoice.2da) the character must have; empty for none
	};

	/**
	 * A choice of a class feature (5echoice.2da: rows are the options' resrefs), made on the level-up screen:
	 * Eldritch Invocations, Metamagic options, the Warlock's patron. The group's 5epicks.2da row says how many
	 * the character may have at each class level.
	 */
	struct ChoiceOption {
		ResRef option;
		std::string group; // GROUP: a 5epicks.2da row
		int level = 1; // LEVEL: the class level the option needs
		bool innate = false; // HOW: INNATE learns the innate ability; APPLY applies the spell to the character
		ResRef onKill; // ONKILL: a spell applied to the character when it kills a hostile creature (from level 3)
	};
	/** A group of choices (5epicks.2da: rows are group names): how many by class level. */
	struct ChoiceGroup {
		std::string name;
		ieDword classID = 0; // CLASS
		std::string kit; // KIT: as PoolRules::kit
		std::vector<int> picks; // columns 1..: the number of options at that class level (the last one goes on)
		// FAMILY: groups of one family share their options (5echoice.2da GROUP names the family) and add up their
		// picks: the feats of every class's Ability Score Improvement levels, the weapon masteries of the martial
		// classes. The group's own name when the column is missing or '*'.
		std::string family;
		const std::string& Family() const { return family.empty() ? name : family; }
		// RACE: a species' choice (a Goliath's Giant Ancestry): CLASS is '*' and the counts go by character level
		ieDword raceID = 0;
		// NEEDS: an option (5echoice.2da row) the character must have for the group to count, '*' none: a subclass's
		// own choices (the Transmuter's Stone's form and benefit)
		ResRef needs;
	};
	/**
	 * 5estone.2da (rows: item resrefs; FORM, BENEFIT): the Transmuter's Stone a character with both options carries
	 * (fork/5e/README.md "Transmuter's Stone"). The options are choices of the level-up screen; with both chosen the
	 * engine creates the item, a STONE MAKE spell destroys it and takes the options back, STONE USE destroys it.
	 */
	struct Stone {
		ResRef item;
		ResRef form;
		ResRef benefit;
	};

	/**
	 * 5eunique.2da (rows: item resrefs): an item of which only ever one exists, bound to wielders by name (the
	 * Moonblade, fork/5e/README.md "Unique items"; core/Unique5e.h). The row's item is the one that exists; ALIASES
	 * are other items that stand for it (another mod's copy): creating one creates the row's item instead.
	 */
	struct Unique {
		ResRef item;
		std::vector<ResRef> aliases; // ALIASES: A|B|C, '*' none
		std::vector<std::string> names; // NAMES: name prefixes of its wielders, upper case (a name starting with one, any case)
		std::vector<std::string> scripts; // SCRIPTS: script names of its wielders, upper case
		std::vector<int> tiers; // TIERS: the wielder's levels of +1, +2, ... (to hit, damage and enchantment)
		struct Rune {
			ResRef spell; // an innate ability the wielder has while it carries the item
			int level = 1; // from this level of the wielder
			int uses = 1; // memorised this many times (recovered by resting)
		};
		std::vector<Rune> runes; // RUNES: SPELL:LEVEL or SPELL:LEVEL:USES, '|' separated
		bool proficient = false; // PROFICIENT: its wielders are proficient with it
		bool start = false; // START: a created character who is a wielder begins a new game holding it
		/** Whether resref is the item or one of its aliases. */
		bool Matches(const ResRef& resref) const;
		/** The bonus at a wielder's level: the number of TIERS levels it has reached (0 below the first). */
		int TierAt(int level) const;
	};
	std::vector<Unique> uniques;
	/** The 5eunique.2da row of an item or alias, or nullptr. */
	const Unique* GetUnique(const ResRef& item) const;
	/** Adds the rows of a 5eunique.2da-shaped table (bounded: bad cells are left out, at most 16 rows). */
	void ReadUniques(const TableMgr& table);

	// --- character creation: ability scores, backgrounds, feats (core/Chargen5e.h) ---

	/** A 2024 background (5eback.2da, rows: background names). */
	struct Background {
		std::string name;
		std::array<int, 3> abilities { -1, -1, -1 }; // ABILITIES: STR+DEX+CON, as indices 0 (STR) .. 5 (CHA)
		ResRef feat; // FEAT: the origin feat, a 5efeats.2da row (empty: none)
		ResRef marker; // SPELL: applied to a character made with this background (the background is the one whose marker it has)
		std::vector<std::string> skills; // SKILLS: the 5e skill proficiencies, '+' separated (5eskill.2da rows)
		ieStrRef nameRef = ieStrRef(-1); // NAME
		ieStrRef descRef = ieStrRef(-1); // DESC
	};
	std::vector<Background> backgrounds;
	const Background* GetBackground(const std::string& name) const;
	/** The background of a character: the first whose SPELL is on it; nullptr for none. */
	const Background* BackgroundOf(const Actor& actor) const;

	/** A feat (5efeats.2da, rows: the feat's spell, also a 5echoice.2da option of the FEAT family). */
	struct Feat {
		enum class Type : uint8_t {
			Origin,
			General,
			Increase // the Ability Score Improvement itself: +2 to one ability or +1 to two
		};
		ResRef spell;
		Type type = Type::General;
		std::vector<std::pair<int, int>> increases; // ABILITY: STR2, STR1+DEX1 (index 0..5, amount); '*' none
		bool repeatable = false; // REPEAT: may be taken more than once (each application leaves a FEAT_MARKER effect)
		int level = 1; // LEVEL: the character level it needs (4 for general feats)
		std::vector<std::vector<AbilityMinimum>> prerequisites; // PREREQ, as in 5eclass.2da
		ieDword saves = 0; // SAVES: save proficiencies it gives (Resilient), bits as 5eclass.2da SAVES
	};
	std::vector<Feat> feats;
	const Feat* GetFeat(const ResRef& spell) const;
	// FEAT_MARKER: the spell state (SPLSTATE.IDS) every feat spell sets, once per time it is taken; -1 none
	int featMarkerState = -1;
	// ABILITY_CAP: the highest score an ability increase (background, feat) may give
	int abilityCap = 20;
	// HIT_DICE: the hit point tables hold the class's hit die; a level gives its average (die / 2 + 1) or a roll of it
	// (the host option LEVELUP_HP), the very first character level its maximum
	bool hitDice = false;

	/** A weapon mastery (5emastry.2da, rows: the option spells of the MASTERY choice family). */
	struct Mastery {
		ResRef option;
		int proficiency = 0; // PROF: the weapon proficiency (an item's proficiency byte, WEAPPROF.IDS)
		std::string property; // PROPERTY: CLEAVE, GRAZE, NICK, PUSH, SAP, SLOW, TOPPLE, VEX
	};
	std::vector<Mastery> masteries;
	/** A mastery property's spell (5emprops.2da, rows: properties): applied on a hit, to the target or the attacker. */
	struct MasteryProperty {
		ResRef spell;
		bool self = false; // TARGET: SELF (Vex) or TARGET
		bool save = false; // SAVE: CON (Topple): a CON save against 8 + proficiency + the attack's ability modifier
	};
	std::map<std::string, MasteryProperty> masteryProperties;

	/** A playable species' extras (5erace.2da, rows: RACE.IDS names). */
	struct Species {
		int scale = 100; // SCALE: the drawn size in percent (view only: a Goliath is a tall human)
		int carry = 100; // CARRY: the carrying capacity in percent (the Goliath's Powerful Build: 200)
	};
	std::map<ieDword, Species> species; // by race ID
	/** The drawn size of a race in percent (100 without a row): presentation only, never the simulation. */
	int RaceScale(ieDword race) const;
	/** The carrying capacity of a race in percent of its strength's (100 without a row). */
	int RaceCarry(ieDword race) const;

	/** Why a per-class level-up is (not) possible (CheckClassLevelUp). */
	enum class ClassLevelUp {
		Ok,
		SwitchOff, // no PER_CLASS_LEVELS
		NotAClass, // not a single class that can take levels (or the character has none)
		MultiOrDual, // engine multi- and dual-classes level as before
		Prerequisites, // a new class whose (or a current class's) PREREQ isn't met
		ClassCap, // the class is at MaxClassLevel
		CharacterCap, // CHARACTER_LEVEL_CAP
		NotEnoughXP
	};

	// SAVES: d20 + ability modifier + proficiency against 8 + proficiency + casting modifier
	bool saves = false;
	// CON_BONUS_LEVEL: the last level with a constitution hit point bonus; 0 keeps CONBONLVL of classes.2da
	int conBonusMaxLevel = 0;
	// NO_SPECIALIST_SLOT: specialist wizards get no extra spell slot per level (GUI scripts)
	bool noSpecialistSlot = false;
	// NO_OPPOSITION: specialist wizards can learn every school and learn their own no more easily
	bool noOppositionSchools = false;
	// CLASS_BOOKTYPES: the BOOKTYPE column of 5eclass.2da replaces the one of clskills.2da
	bool classBookTypes = false;
	// PREPARED_PRIESTS: spontaneous priest books choose their spells at level up (GUI scripts)
	bool preparedPriests = false;
	// SPONTANEOUS_SCROLLS: spontaneous arcane casters can learn spells from scrolls (GUI scripts)
	bool spontaneousScrolls = false;
	// PER_CLASS_LEVELS: single-classed characters choose the class of each level-up (5e multiclassing)
	bool perClassLevels = false;
	// MULTICLASS_TOGETHER: engine multiclasses level all their classes together (thresholds in the GUI scripts)
	bool multiclassTogether = false;
	// MULTICLASS_XP_PERCENT: the share of a character level's XP a multiclass level-up costs
	int multiclassXPPercent = 75;
	// DUALCLASS_5E: dual-classing takes levels in a new class; the old class stays active
	bool dualClass5e = false;
	// CHARACTER_LEVEL_CAP: the highest character level of 5e multi-, dual- and per-class characters; 0 uncapped (20 per class)
	int characterLevelCap = 20;
	// MULTICLASS_TRIPLE_CAP: the class level cap of three-class multiclasses (7/7/7); 0 derives it from the character level cap
	int multiclassTripleCap = 7;
	// XP_PER_LEVEL_ABOVE_20: the XP of each character level above 20; 0 for X(20) - X(19)
	int xpPerLevelAbove20 = 0;

	// spell states (SPLSTATE.IDS values) for advantage and disadvantage; -1 for none
	int advantageAttackState = -1; // ADV_ATTACK: the actor's attack rolls
	int disadvantageAttackState = -1; // DISADV_ATTACK
	int advantageAgainstState = -1; // ADV_AGAINST: attack rolls against the actor
	int disadvantageAgainstState = -1; // DISADV_AGAINST
	int advantageSaveState = -1; // ADV_SAVE: the actor's saving throws
	int disadvantageSaveState = -1; // DISADV_SAVE

	// per-save type advantage (ADV_SAVE_SPELL ... DISADV_SAVE_POLY): spell states by engine save type
	// (0 spell, 1 breath, 2 death, 3 wands, 4 polymorph); -1 for none. A dwarf's advantage against poison
	// is the death save's.
	std::array<int, 5> advantageSaveTypeState { -1, -1, -1, -1, -1 };
	std::array<int, 5> disadvantageSaveTypeState { -1, -1, -1, -1, -1 };
	// CONDITION_ADVANTAGE: the engine's own conditions give attack advantage and disadvantage (an unseen
	// attacker, a blinded attacker or target, a helpless target, a ranged attack with an enemy in reach)
	bool conditionAdvantage = false;

	// --- the action economy (rules-spec 7a; core/Combat5e.h) ---
	// ACTION_ECONOMY: a bonus action and a reaction per 6-second round; 5espells.2da marks the spells
	bool actionEconomy = false;
	// OFFHAND_BONUS_ACTION: the off-hand attack leaves the attack count and takes the bonus action
	bool offhandBonusAction = false;
	// CONCENTRATION: one concentration spell at a time, kept by CON saves when damaged
	bool concentration = false;
	// UPCASTING: a spell cast from a higher slot scales by its 5espells.2da UPDICE and UPREPEAT
	bool upcasting = false;
	// FREE_PREPARATION (with UPCASTING): a party member's prepared book (wizard, priest, not spontaneous) is a hotlist of
	// prepared spells, at most its slots per level, changed at any time by a command (Prepare5e); its slots are a pool per
	// level, spent by any cast of that level or higher and refilled by a long rest (core/Spellbook.h, rules-spec 6.4)
	bool freePreparation = false;
	// DISPEL_5E: a spell's dispel (opcode 58, by level) ends every spell of its slot level or lower on the target, and a
	// higher one on the caster's ability check (d20 + casting modifier) against 10 + that spell's level; the spells
	// 5espells.2da marks DISPEL are dispelled so although BG makes them undispellable (rules-spec 6.7)
	bool dispel5e = false;

	/**
	 * The rules the host chooses for a game (rules-spec 7b): the defaults come from 5erules.2da, the
	 * game keeps the chosen ones (Game::options5e: hashed and saved) and copies them here
	 * (ApplyHostOptions), so the rules read them like any switch.
	 */
	struct HostOptions {
		bool oneSlottedSpell = false; // ONE_SLOTTED_SPELL: one slotted spell per round (2024)
		bool opportunityAttacks = false; // OPPORTUNITY_ATTACKS
		bool turnBased = false; // TURN_BASED: the turn-based mode (core/TurnBased5e.h)
		int turnTimeout = 0; // TURN_TIMEOUT: seconds a player's turn may last in turn-based mode, 0 for no limit
		int characterLevelCap = 20; // CHARACTER_LEVEL_CAP
		int xpPerLevelAbove20 = 0; // XP_PER_LEVEL_ABOVE_20
		int multiclassXPPercent = 75; // MULTICLASS_XP_PERCENT
		int abilityScores = 0; // ABILITY_SCORES: 0 rolled, 1 point buy, 2 standard array
		int levelUpHP = 0; // LEVELUP_HP: 0 the fixed average, 1 rolled

		bool operator==(const HostOptions& o) const
		{
			return oneSlottedSpell == o.oneSlottedSpell && opportunityAttacks == o.opportunityAttacks && turnBased == o.turnBased &&
				characterLevelCap == o.characterLevelCap && xpPerLevelAbove20 == o.xpPerLevelAbove20 &&
				multiclassXPPercent == o.multiclassXPPercent && abilityScores == o.abilityScores && levelUpHP == o.levelUpHP &&
				turnTimeout == o.turnTimeout;
		}
		bool operator!=(const HostOptions& o) const { return !(*this == o); }
		/** Sets an option by its 5erules.2da row name; false for an unknown name or a value out of range. */
		bool Set(const std::string& name, int value);
		/** The value of an option by row name; false for an unknown name. */
		bool Get(const std::string& name, int& value) const;
		/** The option row names, in a fixed order. */
		static const std::vector<std::string>& Names();
		/** "NAME=VALUE;..." of every option (a NewGame command's text). */
		std::string Encode() const;
		/** Sets the options of an Encode() text; false (and nothing set) if any is unknown or invalid. */
		bool Decode(const std::string& text);
	};
	bool oneSlottedSpell = false;
	bool opportunityAttacks = false;
	bool turnBased = false;
	int turnTimeout = 0;
	int abilityScoreMethod = 0;
	int levelUpHPRolled = 0;
	/** The host options as the tables (or the last ApplyHostOptions) set them. */
	HostOptions GetHostOptions() const;
	void ApplyHostOptions(const HostOptions& options);

	/** A spell's 5e rules, from 5espells.2da (rows: SPL resrefs). */
	struct SpellRules {
		enum class Action : uint8_t {
			Action,
			Bonus,
			Reaction
		};
		// what fires a reaction spell
		enum class Trigger : uint8_t {
			None,
			Hit,
			Damaged,
			EnemySpell
		};
		enum class Attack : uint8_t {
			None,
			Melee,
			Ranged
		};
		Action action = Action::Action; // ACTION: A, B or R
		Trigger trigger = Trigger::None; // TRIGGER: HIT (hit by an attack), DAMAGED (by a creature), SPELL (an enemy casts in sight)
		int reactionAC = 0; // HITAC: a HIT reaction's AC bonus; the hit is checked again with it
		bool concentration = false; // CONC: 1
		Attack attack = Attack::None; // ATTACK: MELEE or RANGED, a spell attack roll against the target's AC
		int upcastDice = 0; // UPDICE: XdY more damage or healing dice per slot level above the spell's
		int upcastSides = 0;
		int upcastRepeat = 0; // UPREPEAT: more applications of the spell's effects per slot level (darts, rays)
		// class features (core/Features5e.h)
		std::vector<int> beamLevels; // BEAMS: a beam more at each of these caster levels, each with its own attack roll
		int addModState = -1; // ADDMOD: a STATE_ row; with it, the casting modifier is added to each damage effect
		int pushState = -1; // PUSH: a STATE_ row; with it, a creature hit is pushed 10 feet away
		int markDice = 0; // MARK: XdY more damage on the caster's hits against a creature under this spell (Hex)
		int markSides = 0;
		bool disengage = false; // DISENGAGE: 1, the caster takes the Disengage action
		ResRef costPool; // COST: POOL:N spends N of a pool, SLOT:N a ready spell slot of level N
		int cost = 0;
		int costSlot = 0;
		bool costPriestSlot = false; // COST PSLOT:N: the slot is a priest one (a paladin's Divine Smite)
		ResRef gainPool; // GAIN: POOL:N gives N back to a pool, SLOT:N a spent spell slot of level N
		int gain = 0;
		int gainSlot = 0;
		uint8_t metamagic = 0; // METAMAGIC: Q, T, E or C: the caster's next slotted spell (Metamagic bits)
		bool shortRest = false; // REST: SHORT, applying the spell is a short rest for the creature
		bool atWill = false; // REST: WILL, an innate ability that is ready again after each use (Eldritch Blast)
		int nextHitDice = 0; // NEXTHIT: XdY more damage on the caster's next weapon hit while it carries the spell's effects (Divine Smite)
		int nextHitSides = 0;
		bool poolHeal = false; // HEAL: POOL, the spell's healing is what the target is missing, paid from the COST pool (Lay on Hands)
		// STONE: MAKE (the caster's Transmuter's Stone is destroyed and its form and benefit chosen again) or USE
		// (the spell needs the caster's stone, which it uses up); see Stone
		enum class StoneUse : uint8_t {
			None,
			Make,
			Use
		};
		StoneUse stone = StoneUse::None;
		// the class spell lists (rules-spec 6.10)
		int level = 0; // LEVEL: the 5e level the lists offer the spell at, when its name's level is another (wizard Hold Person SPWI306: 2)
		bool removed = false; // REMOVED: 1, the lists don't offer it and party members can't scribe it (rules-spec 6.7)
		bool dispel = false; // DISPEL: 1, a 5e dispel (DISPEL_5E) ends its effects although the file makes them undispellable
		bool upcast = false; // UPCAST: 1, grows with its slot in another way (a dispel's slot level): offered an upcast
		/** Whether casting it from a higher slot does more (UPDICE, UPREPEAT, UPCAST): the upcast window offers it. */
		bool Upcastable() const { return (upcastDice > 0 && upcastSides > 0) || upcastRepeat > 0 || upcast; }
	};
	/**
	 * The class spell lists (Spellbook.GetMageSpells, GetLearnablePriestSpells; the session checks): whether
	 * the wizard or priest spell name (SPWIlnn, SPPRlnn) is listed at its name's level l (not moved by LEVEL
	 * nor REMOVED), and the spells LEVEL moves to level from another.
	 */
	bool ListedAtNameLevel(const ResRef& name) const;
	std::vector<ResRef> MovedTo(bool wizard, int level) const;
	/** A REMOVED spell (rules-spec 6.7). */
	bool SpellRemoved(const ResRef& name) const;
	/** METAMAGIC bits: Quickened (a bonus action), Twinned (a second target), Empowered (better damage dice), Careful (allies save). */
	enum Metamagic : uint8_t {
		Quickened = 1,
		Twinned = 2,
		Empowered = 4,
		Careful = 8
	};
	std::map<ieDword, KitRules> kits; // by kitlist.2da row index
	std::vector<PoolRules> pools;
	std::vector<Grant> grants;
	/** 5ecomp.2da (rows: companions' script names, OPTION): the option a companion takes when it has none of the
	 * option's group (Divine Order, Primal Order); player characters choose on the level-up screen. */
	std::vector<std::pair<ieVariable, ResRef>> companionOptions;
	std::vector<ChoiceGroup> choiceGroups;
	std::vector<ChoiceOption> choiceOptions;
	const ChoiceOption* GetChoice(const ResRef& option) const;
	const ChoiceGroup* GetChoiceGroup(const std::string& group) const;
	std::vector<Stone> stones;
	/** Whether item is the item of a stone row (5estone.2da): its charge counters hold its maker's tag, so they are kept as they are. */
	bool IsStoneItem(const ResRef& item) const;
	/** Whether the charge counters of an item are kept as they are: a stone's maker tag, a unique item's tag. */
	bool KeepsCharges(const ResRef& item) const;
	std::map<std::string, int> namedStates; // the STATE_ rows of 5erules.2da (names without the prefix)
	/** Whether the actor is in the spell state of a STATE_ row (false without the row). */
	bool HasNamedState(const Actor& actor, const std::string& name) const;
	int spellAdvantageState = -1; // SPELL_ADV_ATTACK: the actor's spell attack rolls have advantage
	int spellDCBonusState = -1; // SPELL_DC_BONUS: the actor's spell save DCs are one higher
	const KitRules* GetKit(ieDword kitIndex) const;
	/** A kit's own wizard slot table (5ekit.2da MAGESPELL), "" for none. */
	std::string KitSlotTable(ieDword kitIndex) const;
	/** The known spells table that goes with a kit's slot table (5ekit.2da KNOWN), "" when it is no kit's. */
	std::string KitKnownTable(const std::string& slotTable) const;
	std::map<ResRef, SpellRules> spells;
	const SpellRules* GetSpell(const ResRef& spell) const;

	/** Whether 5erules.2da exists: the game plays by these rules at all (its host options are hashed and saved). */
	bool loaded = false;

	// DC by spell level (0-9) for effects whose caster has no casting class (items, traps, monsters)
	std::array<int, 10> fallbackSaveDC { 12, 13, 14, 15, 16, 17, 18, 18, 19, 19 };

	std::map<ieDword, ClassRules> classes; // by class ID (CLASS.IDS)

	/** Reads the tables; every switch stays off when 5erules.2da is missing. */
	static FifthEditionRules Load();
	/** The rules of the newest game: the one being loaded, or else the current one. All off without a game. */
	static const FifthEditionRules& Active();
	/** Game uses these to make its rules the active ones while it is the newest game. */
	static void SetActive(const FifthEditionRules* rules);
	static const FifthEditionRules* GetRegisteredActive();

	const ClassRules* GetClass(ieDword classID) const;
	/** The book type for this class with CLASS_BOOKTYPES on, else the given one from clskills.2da. */
	int BookType(ieDword classID, int tableBookType) const;
	/** The last level with a constitution hit point bonus, given the one of classes.2da. */
	int ConBonusLevelCap(int tableCap) const;

	/** The highest class level, and the last level of XPLEVEL.2DA (later ones are made unreachable). */
	static constexpr int MaxClassLevel = 20;

	/** A row of a hit point table (HPWAR.2DA, ...): rolls d sides + bonus. */
	struct HitDie {
		int sides = 0;
		int rolls = 0;
		int bonus = 0;
	};
	/** The hit points of a class's levels from one level to another (rows of its hit point table). */
	struct ClassLevelGain {
		const std::vector<HitDie>* table = nullptr; // row 0 is class level 1
		int fromLevel = 0;
		int toLevel = 0;
	};

	/**
	 * The XP for character level n, X(n), from an XPLEVEL.2DA row: xpTable[n - 1] up to level 20; above
	 * it X(20) + XP_PER_LEVEL_ABOVE_20 per level (default X(20) - X(19)), since the table makes those
	 * levels unreachable. 0 for levels up to 1; -1 when the row is too short.
	 */
	int CharacterLevelXP(const std::vector<int>& xpTable, int characterLevel) const;
	/** Whether CHARACTER_LEVEL_CAP allows this character level (the sum of the class levels). */
	bool CharacterLevelAllowed(int characterLevel) const;
	/**
	 * The highest level of each class of a character with classCount classes: CHARACTER_LEVEL_CAP / classCount
	 * (10/10), MULTICLASS_TRIPLE_CAP for three classes (7/7/7), never above MaxClassLevel (all of it when uncapped).
	 */
	int MaxClassLevelOf(int classCount) const;
	/** The total XP for reaching a character level by single level-ups: X(level); -1 above CHARACTER_LEVEL_CAP. */
	int LevelUpXP(const std::vector<int>& xpTable, int characterLevel) const;
	/**
	 * MULTICLASS_TOGETHER: the total XP a multiclass of classCount classes needs to have every class at
	 * classLevel: ceil(MULTICLASS_XP_PERCENT / 100 * X(classCount * classLevel)), and 0 for the first level.
	 * -1 above MaxClassLevelOf(classCount) or the table.
	 */
	int MulticlassXP(const std::vector<int>& xpTable, int classCount, int classLevel) const;
	/** The highest class level all classes reach with this much XP (at least 1). */
	int MulticlassLevelForXP(const std::vector<int>& xpTable, int classCount, int xp) const;
	/**
	 * DUALCLASS_5E: the total XP for level newLevel of the new class after dual-classing at oldLevel:
	 * X(oldLevel + newLevel). -1 above the caps or the table.
	 */
	int DualClassXP(const std::vector<int>& xpTable, int oldLevel, int newLevel) const;
	/** The highest new class level this much XP gives, but never less than currentLevel. */
	int DualClassLevelForXP(const std::vector<int>& xpTable, int oldLevel, int currentLevel, int xp) const;
	/** CHARACTER_LEVEL_CAP 0 (uncapped) also lifts XPCAP.2DA, which would stop such characters early. */
	bool IgnoresXPCap() const;
	/** A wizard's school is a level-up choice (a 5epicks.2da group of the mage class): no specialist kits or
	 * gnome illusionists at character creation. */
	bool WizardSchoolLater() const;

	/** A level's hit points without rolling: the maximum, or the 5e average (die / 2 + 1 per die). */
	static int LevelHitPoints(const HitDie& die, bool maximum);
	/** LEVELUP_HP (rolled): rolls (dice, sides, bonus) with the simulation's dice; empty for the average. */
	using HitDieRoll = std::function<int(int dice, int sides, int bonus)>;
	/**
	 * 5e multiclass hit points gained (without constitution): the average of each class level gained,
	 * except the very first character level (when every class starts at 0), which is the maximum of the
	 * first class; the other classes' first levels use their table's level 2 row (the average).
	 */
	static int MulticlassHitPoints(const std::vector<ClassLevelGain>& classes, const HitDieRoll& roll = HitDieRoll());

	/** The levels of one class with a constitution hit point bonus: every class level up to the cap. */
	static int ConBonusLevels(int classLevel, int cap);
	/**
	 * Whether the old class of a dual-class is locked out: while its level is at least the average of
	 * both levels (Actor::GetXPLevel), i.e. until the new class passes it; never with DUALCLASS_5E.
	 */
	bool DualClassInactive(int oldLevel, int averageLevel) const;

	/** The XPLEVEL.2DA row of a class (CLASS.IDS name) as X(n) values; empty without the table or row. */
	static std::vector<int> LoadXPTable(const std::string& className);

	/**
	 * The 5e character level of a multiclass (MULTICLASS_TOGETHER) or dual-class (DUALCLASS_5E)
	 * character: the sum of its class levels. 0 for everyone else (switches off, single classes).
	 */
	int CharacterLevel(const Actor& actor) const;
	/** The level proficiency follows: the character level of multi- and dual-classes, else the highest class level. */
	int ProficiencyLevel(const Actor& actor) const;
	/** The class whose 5eclass.2da row gives the save proficiencies: the old class of a DUALCLASS_5E character. */
	ieDword SaveClass(const Actor& actor) const;

	/** The hit point table (rows of HPCLASS.2DA's TABLE) of a class or kit row name; empty without one. */
	static std::vector<HitDie> LoadHitDice(const std::string& rowName);

	// 5e per-class levels (PER_CLASS_LEVELS, rules-spec 7.4; fork/5e/README.md). GUIScripts/PerClass5e.py
	// has the same rules for the level-up window; keep them in step.

	/** Whether a class ID (CLASS.IDS) is a single class that can take per-class levels: not a multiclass. */
	static bool IsPerClassClass(ieDword classID);
	/** The PREREQ of a class: met when there is none or any alternative is met (scores by stat). */
	bool MeetsPrerequisites(ieDword classID, const std::function<int(ieDword)>& abilityScore) const;
	/**
	 * Whether a character with these class levels can take a level in classID: a class it has, or a new one
	 * when the PREREQ of every current class and of the new one are met (rules-spec 7.4); within the class
	 * and character level caps; and, when xpTable isn't empty, with xp of at least X(character level + 1).
	 */
	ClassLevelUp CheckClassLevelUp(const ClassLevels5e& levels, ieDword classID, const std::function<int(ieDword)>& abilityScore,
				       int xp, const std::vector<int>& xpTable) const;
	/**
	 * The hit points of reaching classLevel in a class with this hit point table, at a level-up (not the very
	 * first character level): the 5e fixed average; a new class's first level uses the table's level 2 row.
	 */
	static int ClassLevelHitPoints(const std::vector<HitDie>& table, int classLevel);

	/** +2 at levels 1-4, rising by one every 4 levels to +6 at 17 and later. */
	static int ProficiencyBonus(int level);
	/** floor((score - 10) / 2) */
	static int AbilityModifier(int score);
	/** A TURN_TIMEOUT value: 0 (none), 30, 60 or 120 seconds. */
	static bool ValidTurnTimeout(int seconds);
	/** The ability a 5e save of this engine save type (0 spell ... 4 polymorph) uses. */
	static ieDword SaveAbility(ieDword type, const Actor& actor);

	/** d20 + this is the 5e save: ability modifier, proficiency if proficient, effect bonuses on the save stat. */
	int SaveModifier(const Actor& target, ieDword type) const;
	/** 8 + proficiency + casting modifier of the caster, or the fallback for the spell level. */
	int SaveDC(const Actor* caster, const Effect* fx) const;
	/** The caster's spellcasting ability (IE_INT, ...): its class's CASTING, the best of its 5e classes; 0 for none. */
	ieDword CastingAbility(const Actor& caster) const;
	/** A spell attack's bonus: proficiency + casting modifier, or the fallback DC of the spell level - 8. */
	int SpellAttackBonus(const Actor& caster, int spellLevel) const;
	/** Advantage on a save of an engine type (0 spell ... 4 polymorph): ADV_SAVE and the per-type states. */
	int SaveAdvantage(const Actor& actor, ieDword type) const;

	/** 1 for advantage, -1 for disadvantage, 0 for neither or both. */
	static int Combine(bool advantage, bool disadvantage);
	/** Attack advantage: the spell states, and with CONDITION_ADVANTAGE the engine's conditions (ranged: a ranged attack). */
	int AttackAdvantage(const Actor& attacker, const Actor* target, bool ranged = false) const;
	int SaveAdvantage(const Actor& actor) const;
	bool HasSaveAdvantageStates() const;
};

}

#endif
