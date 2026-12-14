// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Character generation in a session (fork/CLIENT.md §11a, fork/VALHALLA.md "A new game"): a
// client runs the game's own chargen GUI on a scratch game of its own and sends what the player
// chose as a description (a CreateCharacter command); the server checks it by the rules the
// chargen GUI enforces (bg2's GUICG*.py and its tables) and makes the character as the GUI's
// last step does (CharGenEnd.py, FillPlayerInfo), deterministically: the dice it rolls (ability
// scores, starting gold, hit points) are the simulation's.
//
// Everything a description holds is untrusted: Decode() bounds every field, Validate() checks it
// against the game's tables. Create() changes the actor the way the GUI's commands do (SetStat,
// LearnSpell, ApplyEffect...), applied at once with the session's trust.

#ifndef SESSIONCHARGEN_H
#define SESSIONCHARGEN_H

#include "exports.h"
#include "ie_types.h"

#include "Resource.h"

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace GemRB {

class Actor;
class Game;

namespace SessionCharGen {

	constexpr int DescriptionVersion = 1;
	/** Bytes of UTF-8. */
	constexpr size_t MaxName = 32;
	constexpr size_t MaxBio = 480;
	constexpr size_t MaxSound = 32;
	constexpr size_t MaxSpellsPerBook = 64;
	constexpr size_t MaxSkills = 16;
	constexpr size_t MaxProfs = 64;
	/** Ability rolls a seat's later description may use (Store/Recall keeps an older one). */
	constexpr size_t MaxRolls = 32;
	/** The chargen base creature (bg2's CharGen.py: CreatePlayer ("charbase", ...)). */
	constexpr const char* BaseCreature = "charbase";

	/** What the player chose in the chargen GUI. */
	struct Description {
		int sex = 0; // IE_SEX
		std::string race; // racetext.2da row
		std::string classRow; // classes.2da row (BARBARIAN included: GUICG2's barbarian hack)
		int kit = 0; // kitlist.2da row; 0 the true class (a mage's school is a kit too)
		int alignment = 0; // IE_ALIGNMENT (aligns.2da VALUE)
		std::array<int, 6> abilities {}; // STR DEX CON INT WIS CHA
		int strExtra = 0;
		int hatedRace = 0;
		std::vector<std::pair<std::string, int>> skills; // skills.2da row: points spent
		std::vector<std::pair<int, int>> profs; // weapprof.2da row: stars
		std::vector<ResRef> wizardSpells; // learnt (SPWI…)
		std::vector<ResRef> priestSpells; // chosen with PREPARED_PRIESTS (SPPR…); else learnt by the rules
		std::array<int, 7> colors {}; // IE_METAL_COLOR .. IE_HAIR_COLOR
		ResRef portraitLarge;
		ResRef portraitSmall;
		std::string sound; // the sound set's folder
		std::string name; // UTF-8
		std::string bio; // UTF-8, empty: the default biography

		GEM_EXPORT bool operator==(const Description& other) const;
	};

	/** Text for a CreateCharacter command (at most MaxCharacterDescription bytes for bounded fields). */
	GEM_EXPORT std::string Encode(const Description& description);
	/** Parses untrusted text; false (and why) for anything malformed or out of bounds. */
	GEM_EXPORT bool Decode(const std::string& text, Description& out, std::string* why);

	/** The ability score limits of GUICG4.CalcLimits for a race, class and kit. */
	struct Limits {
		std::array<int, 6> min {};
		std::array<int, 6> max {};
		std::array<int, 6> add {};
		bool strExtra = false;
	};
	GEM_EXPORT bool AbilityLimits(const std::string& race, const std::string& classRow, int kit, Limits& out, std::string* why);

	struct Roll {
		std::array<int, 6> scores {};
		int strExtra = 0;
		int total = 0;
	};
	/** GUICG4.RollPress with the simulation's dice (core->Roll), never the all-18 cheat. */
	GEM_EXPORT Roll RollAbilities(const Limits& limits);

	/** The campaign a new game is for: Throne of Bhaal (oldgame 0) or Shadows of Amn. */
	struct Campaign {
		bool tob = false;
	};

	/**
	 * Checks a description by the chargen GUI's rules for this campaign: legal race, class, kit and
	 * alignment, ability scores within the limits that add up to one of the seat's rolls, skill,
	 * proficiency and spell picks within the allowances, a portrait and sound set the game has,
	 * a bounded name and biography.
	 */
	GEM_EXPORT bool Validate(const Description& description, const Campaign& campaign, const std::vector<Roll>& rolls, std::string* why);

	/**
	 * Makes the character in party slot `slot` (1 the protagonist) of game, as the chargen GUI and
	 * CharGenEnd do; null (and why) on failure. A Throne of Bhaal game that is already entered
	 * (a character made mid-game) gets the ToB upgrades at once (FixProtagonist).
	 */
	/**
	 * Spends a description's skill and proficiency points and picks its spells, the first ones
	 * the rules offer, and the class's first hated race (tests; a quick character): the race,
	 * class, kit, alignment and abilities must be set.
	 */
	GEM_EXPORT bool Complete(Description& description, const Campaign& campaign, std::string* why);

	GEM_EXPORT Actor* Create(Game& game, const Description& description, unsigned int slot, const Campaign& campaign, std::string* why);

	/** bg2's Game.FixProtagonist for a new Throne of Bhaal character: the 25stweap equipment, innates. */
	GEM_EXPORT void FixToBCharacter(Game& game, Actor& pc);

	/**
	 * What the GUI does as a new game is entered (CharGenEnd.RunGame and bg2's Game.GameExpansion,
	 * run on EF_EXPANSION), for the party made by Create(): the expansion upgrades of the campaign,
	 * then each character's weapon equipped and a sorcerer's spells charged.
	 */
	GEM_EXPORT void EnterNewGame(Game& game, const Campaign& campaign);

	/** GemRB.AddNewArea: the world map areas and links of a table (bg2's xnewarea.2da). */
	/**
	 * CharGenEnd.RunGame's postSetup for one character of an entered game (EnterNewGame does it
	 * for the party; a character created in a running game gets it at once): its weapon
	 * equipped, a sorcerer's spells charged in Throne of Bhaal.
	 */
	GEM_EXPORT void FinishCharacter(Game& game, Actor& pc, const Campaign& campaign);

	GEM_EXPORT bool AddNewArea(const ResRef& table, std::string* why);

	/**
	 * The client's side: the description of the character the chargen GUI made on the scratch
	 * game (party slot actor) and the tokens it set (CHARNAME, BIO, LargePortrait, SmallPortrait).
	 * classRow is the classes.2da row the GUI picked.
	 */
	GEM_EXPORT bool Describe(const Actor& actor, const std::string& classRow, Description& out, std::string* why);

}
}

#endif
