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

#include "Chargen5e.h"
#include "Resource.h"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace GemRB {

class Actor;
class Game;

namespace SessionCharGen {

	/**
	 * 2: the imp key (an imported character's file); 3: the bg key (the 5e background and its increases); 4: the cnv
	 * key (an import converted by the server: ConvertImport).
	 */
	constexpr int DescriptionVersion = 4;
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
	/** The longest name of a character file (characters/<name>.chr) a session imports. */
	constexpr size_t MaxImportName = 8;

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
		/**
		 * An imported character: the name of its file in the game's characters folder (the ROM's,
		 * which the server reads too), "" for a new one. Its sex, race, class, kit, alignment and
		 * abilities are the file's (the server reads them from its own copy), instead of a roll.
		 */
		std::string importFrom;
		/**
		 * The 5e background and its ability increases (Chargen5e): "bg=NAME:a,b,c,d,e,f", empty without one. The
		 * abilities above are the final scores, increases included. An import's are those of its file's record.
		 */
		Chargen5e::Choice background;
		/**
		 * An import the server converted to this game's rules (ConvertImport, the ConvertImport command): its race,
		 * kit, abilities and background are the conversion's, which the server kept for the seat.
		 */
		bool converted = false;
		/** ReadCharacterFile: the file's record of a pre-generated character (not encoded; recordFound 0 none, 1 one, -1 malformed). */
		int recordFound = 0;
		Chargen5e::Record record;
		std::string recordError;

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
		bool bg1 = false; // Baldur's Gate or Siege of Dragonspear: EET's BG1/SOD campaign or a BG:EE game (fork/BG1-EET.md)
	};

	/**
	 * Checks a description by the chargen GUI's rules for this campaign: legal race, class, kit and
	 * alignment, ability scores within the limits that add up to one of the seat's rolls, skill,
	 * proficiency and spell picks within the allowances, a portrait and sound set the game has,
	 * a bounded name and biography. An import (imp) of a file the seat sent reads it from `uploads`
	 * (the seat's staged character files, SessionAssets::Staging::characters).
	 */
	struct Conversion;
	GEM_EXPORT bool Validate(const Description& description, const Campaign& campaign, const std::vector<Roll>& rolls, std::string* why,
				 const std::map<std::string, std::vector<uint8_t>>* uploads = nullptr, const Conversion* conversion = nullptr);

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

	/**
	 * bg2's Game.GameExpansion for a running game (the session's server runs no GUI to answer
	 * EF_EXPANSION): Shadows of Amn's upgrade (expansion 4, xnewarea), or Throne of Bhaal's after
	 * MoveToExpansion or EET's MoveToCampaign("ToB"): expansion 5, the world script (and map, unless
	 * a campaign of campaign.2da has set its own), the dream globals, the joinable NPCs' ToB scripts
	 * and dialogues (pdialog.2da; Yoshimo and Imoen leave, Edwin and Anomen are fixed) and each
	 * protagonist's ToB start (Amulet of the Seldarine, STARTXP2 at least with XPGIVEN and the bag
	 * of goodies, the innates). Dual-classed characters get no experience for their old class (the
	 * GUI adds the old class's level). Returns whether the expansion changed.
	 */
	GEM_EXPORT bool GameExpansion(Game& game);

	/** GemRB.AddNewArea: the world map areas and links of a table (bg2's xnewarea.2da). */
	/**
	 * CharGenEnd.RunGame's postSetup for one character of an entered game (EnterNewGame does it
	 * for the party; a character created in a running game gets it at once): its weapon
	 * equipped, a sorcerer's spells charged in Throne of Bhaal.
	 */
	GEM_EXPORT void FinishCharacter(Game& game, Actor& pc, const Campaign& campaign);

	/**
	 * The campaign's starting experience for a character's class (GUICG2.SetClass: clskills.2da
	 * STARTXP, or STARTXP2 for Throne of Bhaal). A session's characters are made at level 1 with
	 * no experience (fork/VALHALLA.md, "A new game") and get it when the game starts, or at once
	 * when made in a running game, then level up in the game (the LevelUp verb, one level at a time).
	 */
	GEM_EXPORT ieDword StartExperience(const Actor& pc, const Campaign& campaign);
	/** Raises the character's experience to StartExperience() (never lowers it). */
	GEM_EXPORT void GrantStartExperience(Game& game, Actor& pc, const Campaign& campaign);

	GEM_EXPORT bool AddNewArea(const ResRef& table, std::string* why);

	/**
	 * The client's side: the description of the character the chargen GUI made on the scratch
	 * game (party slot actor) and the tokens it set (CHARNAME, BIO, LargePortrait, SmallPortrait).
	 * classRow is the classes.2da row the GUI picked.
	 */
	GEM_EXPORT bool Describe(const Actor& actor, const std::string& classRow, Description& out, std::string* why);

	// --- importing a character (fork/VALHALLA.md, "A new game") ---------------------------------

	/** A name ImportFile may offer and the server reads: 1..MaxImportName of [A-Za-z0-9_#-]. */
	GEM_EXPORT bool ValidImportName(const std::string& name);
	/** The importable character files of the game's characters folder (no profile folder): their names, sorted. */
	GEM_EXPORT std::vector<std::string> CharacterFiles();
	/**
	 * Reads characters/<name>.chr of the game folder (never the user's profile, which a
	 * server does not share): the identity a session takes from it, sex, race, class row
	 * (by CLASS.IDS), kit, alignment, abilities and exceptional strength, and the
	 * suggestions the player may keep or change, the colours, sound set, name and portraits
	 * (those that exist in the game). A dual-classed character is refused: a new game starts
	 * at its campaign's experience, where it has not dual-classed. Loading the creature
	 * makes an actor (a global ID, its saving throw rolls: the same on every replica).
	 * A name of an upload (SessionAssets::IsCharacterFileName, a file the player picked) reads
	 * `uploaded`, the bytes the seat sent, instead: checked first, and its name must be theirs.
	 * With `profile` (single player only: a session's peers must agree on the folder) the user
	 * profile's characters folder is read too, where the EEs export.
	 */
	GEM_EXPORT bool ReadCharacterFile(const std::string& name, Description& out, std::string* why, const std::vector<uint8_t>* uploaded = nullptr,
					  bool profile = false);
	/**
	 * The part of Validate() that an import's identity must pass on its own: the race, class,
	 * kit and alignment legal together and every ability within its limits (no roll).
	 */
	GEM_EXPORT bool ValidateIdentity(const Description& description, const Campaign& campaign, std::string* why);
	/**
	 * The 5e ability score rules of a new character (Chargen5e): its background (required when the game has
	 * backgrounds) and increases, and the scores before them by the host's ABILITY_SCORES: one of the seat's rolls
	 * redistributed, a point buy of 27 points, or the standard array.
	 */
	GEM_EXPORT bool ValidateScores5e(const Description& description, const std::vector<Roll>& rolls, std::string* why);
	/** An import in a 5e game: its file's pre-generated record must pass Chargen5e::CheckRecord. */
	GEM_EXPORT bool ValidateImport5e(const Description& file, std::string* why);
	/**
	 * The client's import (ImportFile.py in a session): party slot `slot` of the scratch game
	 * becomes the chargen base creature with the identity of an imported description, as
	 * chargen's first five steps set it (GUICG1..GUICG4: sex, race, class with its starting
	 * experience and levels, kit, alignment, abilities) and the file's colours and sound set;
	 * the player then chooses skills, proficiencies and spells as a new character does.
	 */
	GEM_EXPORT bool PrepareImport(Game& game, const Description& identity, unsigned int slot, const Campaign& campaign, std::string* why);

	// --- converting an import to the game's rules (docs/import-conversion.md in the mod) ----------------------

	/** The rolls a rolled conversion makes, of which it keeps the best match. */
	constexpr int ConversionRolls = 30;
	/** The longest summary of a conversion (it travels in one event). */
	constexpr size_t MaxConversionSummary = 600;

	/** What the server made of a character from elsewhere (a 5e game's import that is not a matching pre-generated one). */
	struct Conversion {
		std::string importFrom; // the file
		std::array<int, 6> original {}; // the file's scores
		std::array<int, 6> stripped {}; // without the 2e racial adjustments (a 5e record's: before its background)
		std::string fromRace;
		int fromKit = 0;
		int method = 0; // Chargen5e::Method
		int rolls = 0; // rolled: the rolls made
		/**
		 * The converted identity: the file's sex, class, alignment and suggestions, the mapped race and kit, the new
		 * scores (with the background's increases), exceptional strength and background, `converted` set.
		 */
		Description identity;
		std::string summary; // what changed, for the preview (at most MaxConversionSummary bytes)
	};
	/**
	 * Whether an import needs converting: a 5e game (the rules loaded) and a file that is not a pre-generated
	 * character of this game's method and rules (ValidateImport5e fails); `why` says why it does not match.
	 */
	GEM_EXPORT bool NeedsConversion(const Description& file, std::string* why = nullptr);
	/**
	 * Converts a character file read by ReadCharacterFile: level 1 (as every import), the 2e racial adjustments
	 * removed, the scores mapped to the host's ABILITY_SCORES (the standard array or a point buy keeping their shape,
	 * or the best of ConversionRolls rolls of the simulation's dice), the race to one chargen offers, a specialist kit
	 * dropped when schools come at level 3, the best-fitting background. Deterministic (rolls from the simulation's
	 * RNG, on every replica alike). False (and why) when the identity cannot be made legal.
	 */
	GEM_EXPORT bool ConvertImport(const Description& file, const Campaign& campaign, Conversion& out, std::string* why);
	/**
	 * What marks a converted character: an effect of this source (a protection from the spell B5CONVRX, which
	 * nothing casts), so it is hashed, saved and in the client's details like any effect; IsConverted() reads it.
	 */
	constexpr const char* ConvertedMarker = "B5CONVRT";
	GEM_EXPORT void MarkConverted(Actor& actor);
	GEM_EXPORT bool IsConverted(const Actor& actor);
}
}

#endif
