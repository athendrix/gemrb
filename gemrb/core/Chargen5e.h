// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// 5e (2024) character creation rules (fork/5e/README.md "Character creation"): the host's ability score method
// (rolled, point buy, standard array), the background's ability increases and origin feat, and the record a
// pre-generated character keeps of how it was made, so that a game can check it before taking it in.
//
// Everything here is switched on by the mod's tables (5eback.2da, 5efeats.2da) and the ABILITY_SCORES host option;
// without them a game makes characters as before.

#ifndef CHARGEN5E_H
#define CHARGEN5E_H

#include "exports.h"
#include "ie_types.h"

#include "RNG.h"
#include "Rules5e.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace GemRB {

class Actor;

namespace Chargen5e {
	/** ABILITY_SCORES */
	enum class Method : uint8_t {
		Rolled = 0,
		PointBuy = 1,
		StandardArray = 2
	};
	constexpr int PointBuyPoints = 27;
	constexpr int PointBuyMin = 8;
	constexpr int PointBuyMax = 15;
	constexpr std::array<int, 6> StandardArray { 15, 14, 13, 12, 10, 8 };

	/** The 2024 point cost of a score (8: 0 ... 13: 5, 14: 7, 15: 9); -1 outside 8-15. */
	GEM_EXPORT int PointBuyCost(int score);
	/** Scores 8-15 whose costs add up to at most 27 points. */
	GEM_EXPORT bool CheckPointBuy(const std::array<int, 6>& scores, std::string* why);
	/** The six scores are 15, 14, 13, 12, 10 and 8 in some order. */
	GEM_EXPORT bool CheckStandardArray(const std::array<int, 6>& scores, std::string* why);

	/**
	 * A background's increases (2024): +2 and +1, or +1 to each of the three, only on its three abilities, and no
	 * final score above ABILITY_CAP. `base` are the scores before them.
	 */
	GEM_EXPORT bool CheckBackgroundIncreases(const FifthEditionRules::Background& background, const std::array<int, 6>& base,
						 const std::array<int, 6>& increases, int cap, std::string* why);
	/** Whether the game makes characters with backgrounds (5eback.2da has rows). */
	GEM_EXPORT bool HasBackgrounds();

	/**
	 * The background choice as the chargen GUI keeps it (the Background5e token, a description's bg/bgab):
	 * "NAME:a,b,c,d,e,f" (the six increases); "" for none. Parse() is strict and bounded.
	 */
	struct Choice {
		std::string background;
		std::array<int, 6> increases {};
		bool operator==(const Choice& other) const { return background == other.background && increases == other.increases; }
	};
	GEM_EXPORT std::string EncodeChoice(const Choice& choice);
	GEM_EXPORT bool ParseChoice(const std::string& text, Choice& out, std::string* why);

	/** Applies a background to a new character: its marker spell and its origin feat (not the increases, which are in the scores). */
	GEM_EXPORT void ApplyBackground(Actor& actor, const FifthEditionRules::Background& background);

	// --- ability rolls made by the game -------------------------------------------------------------

	/** One roll the game made (RollAbilities): the simulation RNG's state before it, for the record. */
	struct LoggedRoll {
		RNG::State state {};
		std::array<int, 6> scores {};
		int strExtra = 0;
		int total = 0;
		std::string race;
		std::string classRow;
		int kit = 0;
	};
	constexpr size_t MaxLoggedRolls = 32;
	/**
	 * GUICG4's roll by the game for single player chargen and pre-generated characters: SessionCharGen::RollAbilities
	 * with the simulation's RNG, logged (the last MaxLoggedRolls) so that a pre-generated character can record it.
	 */
	GEM_EXPORT bool RollAbilities(const std::string& race, const std::string& classRow, int kit, LoggedRoll& out, std::string* why);
	GEM_EXPORT const std::vector<LoggedRoll>& RollLog();
	GEM_EXPORT void ClearRollLog();
	/**
	 * Rolls again from a recorded state with a private RNG (the simulation's is untouched), for the race, class and
	 * kit's limits: what RollAbilities gave from it.
	 */
	GEM_EXPORT bool ReplayRoll(const RNG::State& state, const std::string& race, const std::string& classRow, int kit, LoggedRoll& out, std::string* why);

	// --- the record of a pre-generated character --------------------------------------------------

	/**
	 * How a pre-generated character was made (rules-spec 7b, fork/5e/README.md "Pre-generated characters"): kept in
	 * its .chr after the creature (a trailer GemRB and the original games ignore), so a game can check it.
	 * It is a record, not a proof: whoever edits the file can write a matching record. It makes a game-rolled
	 * character tell itself apart from a hand-edited one, which is enough for family play.
	 */
	struct Record {
		static constexpr int Version = 1;
		Method method = Method::Rolled;
		std::array<int, 6> scores {}; // the final scores (with the background's increases), as in the creature
		int strExtra = 0;
		Choice background;
		// Rolled: the roll the base scores are a redistribution of: the RNG state before it, for this identity
		RNG::State rollState {};
		std::string race;
		std::string classRow;
		int kit = 0;
		std::string rules; // RulesKey() of the game it was made in
		uint32_t seal = 0; // Seal(): over all of the above
	};
	constexpr const char* TrailerMagic = "BG5EPREG";
	constexpr size_t MaxRecordText = 1024;

	/** The rules that make a level-1 character differ between games, as a short text ("bg=1;pcl=1;..."). */
	GEM_EXPORT std::string RulesKey(const FifthEditionRules& rules);
	/** What would change a level-1 character between the record's rules and these, in words; "" when nothing. */
	GEM_EXPORT std::string RulesDifference(const std::string& recorded, const std::string& current);

	GEM_EXPORT uint32_t Seal(const Record& record);
	GEM_EXPORT std::string EncodeRecord(const Record& record);
	/** Strict and bounded: false (and why) for anything malformed. The seal is not checked here. */
	GEM_EXPORT bool DecodeRecord(const std::string& text, Record& out, std::string* why);

	/** The bytes of the trailer for a record (appended after a .chr's creature). */
	GEM_EXPORT std::vector<uint8_t> Trailer(const Record& record);
	/**
	 * Finds and decodes the record of a .chr's bytes: the trailer right after the creature the CHR header names.
	 * 0 when the file has none, 1 when it has a well-formed one, -1 (and why) for a malformed one.
	 */
	GEM_EXPORT int ReadRecord(const uint8_t* data, size_t size, Record& out, std::string* why);

	/**
	 * Whether a game with these rules takes a pre-generated character with this record: the same ability score
	 * method as the host's option, scores the method allows (point buy and the array exactly, a roll by its replay),
	 * a background and increases the rules allow, the same rules key, an intact seal; and the creature's identity
	 * and scores the record's. False with the reason to show the player.
	 */
	GEM_EXPORT bool CheckRecord(const Record& record, const FifthEditionRules& rules, const std::string& race, const std::string& classRow, int kit,
				    const std::array<int, 6>& scores, int strExtra, std::string* why);

	/**
	 * Makes the record of a character the chargen GUI made (party slot actor): the method and the game's roll whose
	 * total its base scores share (from RollLog), its background choice. False (and why) when a rolled character's
	 * scores are no logged roll's or the scores break the method.
	 */
	GEM_EXPORT bool MakeRecord(const Actor& actor, const std::string& classRow, const Choice& background, Record& out, std::string* why);
	/**
	 * Writes characters/<name>.chr (Interface::WriteCharacter) and appends the record; `written` (if given) gets the
	 * file's bytes (at most SessionAssets::MaxCharacterFile; empty for a bigger file).
	 */
	GEM_EXPORT bool SavePregenerated(const Actor& actor, const std::string& name, const Record& record, std::string* why,
					 std::vector<uint8_t>* written = nullptr);

	// --- converting a character made elsewhere (docs/import-conversion.md in the mod) -----------------------------
	// Pure functions of the scores; SessionCharGen::ConvertImport puts them together on the server.

	/** BG2's 2e racial ability adjustments (vanilla abracead.2da) of a racetext row; the 5e mod zeroes the table. */
	GEM_EXPORT std::array<int, 6> RacialAdjustments2e(const std::string& race);
	/**
	 * The order abilities are preferred in when scores tie: the class's primary abilities (a multiclass row's classes
	 * in order), then the race's (its 2e bonuses), then STR..CHA. ranks[ability] = 0 for the most preferred.
	 */
	GEM_EXPORT std::array<int, 6> PreferenceRanks(const std::string& classRow, const std::string& race);
	/** The abilities from the highest original score to the lowest, ties by the ranks. */
	GEM_EXPORT std::array<int, 6> OrderByScore(const std::array<int, 6>& original, const std::array<int, 6>& ranks);
	/** Bounds the base scores (before a background) must keep: the chargen limits of the race, class and kit. */
	struct ScoreBounds {
		std::array<int, 6> min { 3, 3, 3, 3, 3, 3 };
		std::array<int, 6> max { 25, 25, 25, 25, 25, 25 };
		bool Inside(const std::array<int, 6>& scores) const;
	};
	/**
	 * The standard array or a 27-point buy that keeps the original's shape: no pair of abilities in the opposite order
	 * (as few as can be within the bounds), then the least squared distance to the original scaled onto 8-15, then
	 * the higher score in the preferred ability. False when no build fits the bounds.
	 */
	GEM_EXPORT bool MapToMethod(Method method, const std::array<int, 6>& original, const std::array<int, 6>& ranks, const ScoreBounds& bounds,
				    std::array<int, 6>& out);
	/** A roll's six values assigned largest to the largest original score (ties by the ranks). */
	GEM_EXPORT std::array<int, 6> AssignRoll(const std::array<int, 6>& roll, const std::array<int, 6>& original, const std::array<int, 6>& ranks);
	/** The squared distance between two sets of scores. */
	GEM_EXPORT int Distance(const std::array<int, 6>& a, const std::array<int, 6>& b);
	/**
	 * The background whose three abilities best match the original's strongest (the sum of their places, 6 for the
	 * highest score ... 1 for the lowest), ties by the class's primary abilities (the ranks), then the table's order;
	 * with its increases: +2 to its ability with the highest new base score, +1 to the next, or +1 to each when the
	 * cap allows no +2. False when the game has no backgrounds.
	 */
	GEM_EXPORT bool BestBackground(const FifthEditionRules& rules, const std::array<int, 6>& original, const std::array<int, 6>& base,
				       const std::array<int, 6>& ranks, Choice& out);
}

}

#endif
