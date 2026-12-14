// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// A level-up computed by the simulation (fork/VALHALLA.md, "Level-ups"): the player chooses the
// proficiencies and thief skills (and, in later parts of the same batch, the spells and HLAs); the
// hit points, THAC0, saving throws, lore, levels, spell slots, priest spells and a dual-class's
// return to its old class follow from the character and the rules of bg2's level-up window
// (LevelUp.py, LUCommon.py, LUProfsSelection.py, LUSkillsSelection.py), with the simulation's dice.

#ifndef SESSIONLEVELUP_H
#define SESSIONLEVELUP_H

#include "exports.h"

#include <array>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace GemRB {

class Actor;
class Game;

namespace SessionLevelUp {

	/** The version of the choices' text (Encode writes it first). */
	constexpr int ChoicesVersion = 1;
	/** The longest choices text a LevelUp command may carry. */
	constexpr size_t MaxChoices = 512;

	/** The player's choices of a level-up (untrusted when they come from a seat). */
	struct GEM_EXPORT Choices {
		std::vector<std::pair<int, int>> profs; // weapprof.2da row: its new stars (only the rows that change)
		std::vector<std::pair<std::string, int>> skills; // skills.2da row: the points spent on it

		bool operator==(const Choices& other) const;
	};

	/** "v=1\npf=ROW:STARS,...\nsk=SKILL:POINTS,...\n" */
	GEM_EXPORT std::string Encode(const Choices& choices);
	/** Bounded and strict: unknown or repeated keys, numbers out of range, repeated rows and long lists are refused. */
	GEM_EXPORT bool Decode(const std::string& text, Choices& out, std::string* why);

	/**
	 * Whether this game's level-ups are computed here: bg2-style rules (not iwd2's 3rd edition, not
	 * pst) with the tables the level-up window reads. Elsewhere the peer rules only bound a level-up's stats.
	 */
	GEM_EXPORT bool Supported();

	/** What the level-up window offers a character now (LevelUp.OpenLevelUpWindow). */
	struct GEM_EXPORT Offer {
		std::array<int, 3> levels {}; // LevelUp.py's Level: the levels after it (a dual-class's new class first)
		std::array<int, 3> diffs {}; // LevelDiff
		std::array<unsigned int, 3> levelStats {}; // the level stat of each (IE_LEVEL, ...)
		int hlaCount = 0; // HLAs to pick (lunumab.2da)
		int profPoints = 0; // proficiency points to spend
		std::map<int, int> profBase; // weapprof.2da row: current stars
		std::map<int, int> profMax; // weapprof.2da row: the most stars the window allows
		int skillPoints = 0; // thief skill points to spend
		std::set<std::string> skills; // the skills.2da rows they may go to
	};

	/**
	 * The offer for a character that can level up now: false (and why) when it can't, when the rules
	 * aren't Supported() or when 5erules.2da's PER_CLASS_LEVELS takes the character's levels instead.
	 */
	GEM_EXPORT bool Offered(const Actor& actor, Offer& out, std::string* why);
	/** Whether the character may level up with these choices: every point spent, none where it may not go. */
	GEM_EXPORT bool Check(const Actor& actor, const Choices& choices, std::string* why);
	/**
	 * Checks, then levels the character up as LevelUp.py does (hit points rolled with the
	 * simulation's dice, the changes applied as the host's commands); false and nothing changed if
	 * the check fails.
	 */
	GEM_EXPORT bool Apply(Game& game, Actor& actor, const Choices& choices, std::string* why);

	/** The values the window shows before the hit point roll (the GUI's news in a session). */
	struct GEM_EXPORT Preview {
		std::array<long, 5> saves {};
		long thac0 = 0;
		long lore = 0;
	};
	GEM_EXPORT bool PreviewOf(const Actor& actor, Preview& out, std::string* why);

	/** IE_LEVEL, IE_LEVEL2 and IE_LEVEL3 once the character's level-up applied (its current levels if it can't). */
	GEM_EXPORT std::array<int, 3> LevelStatsAfter(const Actor& actor);
}
}

#endif
