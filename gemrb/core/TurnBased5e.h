// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The 5e turn-based mode (rules-spec 7a.6, fork/5e/README.md "Turn-based mode"): a host option
// (TURN_BASED). When hostile creatures come in sight of the party, every combatant rolls
// initiative (d20 + DEX modifier, the simulation's dice) and they act one at a time: on a
// creature's turn only it acts, everyone else is frozen. Party members' turns are played by the
// seat that commands them and end with the EndTurn5e command (or the host's turn timeout); other
// creatures run their own scripts for one turn. The same tokens as in real time: an action (a
// round of attacks or a spell), the bonus action and reaction (Combat5e), and a movement budget
// (the creature's speed in feet).
//
// World time stands still during the turns: after each turn the world advances by that turn's
// share of a 6-second round (effects, durations, timers), so a round of turns is a round of game
// time and a "1 round" effect lasts until its creature's next turn ends. Cutscenes and dialogue
// suspend the mode (the game runs in real time); it resumes where it was afterwards.
//
// Everything is simulation state (Game::turnBased5e): hashed (core/StateHash.cpp) and saved
// (core/SimulationSave.h, chunk TBST) while a fight is on; without the option nothing here runs.

#ifndef TURNBASED5E_H
#define TURNBASED5E_H

#include "exports.h"
#include "ie_types.h"

#include "Region.h"

#include <cstdint>
#include <string>
#include <vector>

namespace GemRB {

class Actor;
class Game;
struct Command;

/** A creature in the initiative order. */
struct GEM_EXPORT TurnCombatant5e {
	ieDword id = 0; // global ID
	int16_t initiative = 0; // d20 + DEX modifier
	uint8_t dex = 0; // DEX score: the first tie-breaker (then the global ID)

	bool operator==(const TurnCombatant5e& o) const { return id == o.id && initiative == o.initiative && dex == o.dex; }
};

/** The turn-based fight (Game::turnBased5e). Default (inactive) outside a turn-based fight. */
struct GEM_EXPORT TurnBasedState5e {
	// the current turn's flags
	enum Flag : uint8_t {
		ActionUsed = 1, // the action is spent (a round of attacks, a spell, Disengage)
		AttackRound = 2, // the turn's round of attacks has begun
		CastStarted = 4, // a spell (not a bonus action) is being cast
		PlayerTurn = 8, // a seat plays this turn (EndTurn5e ends it); else the creature's script
		MoveSpent = 16, // a step was refused: the movement is used up
	};

	bool active = false; // a turn-based fight is on
	bool suspended = false; // a cutscene or dialogue holds it: the game runs in real time meanwhile
	uint32_t round = 0; // 1 for the first round
	uint32_t roundBase = 0; // Combat5e's real-time round when the fight began (Round() is roundBase + round)
	std::vector<TurnCombatant5e> order; // the initiative order, highest first
	uint32_t current = 0; // index of the creature whose turn it is
	uint32_t turnSerial = 0; // counts the turns of the fight: EndTurn5e names it, late presses are dropped
	uint32_t turnStart = 0; // Game::RealTime when the turn began
	uint32_t turnTicks = 0; // ticks the turn has run (not while paused or suspended)
	uint32_t idleTicks = 0; // ticks a script-driven creature has had nothing to do
	uint32_t moved = 0; // movement used this turn, in MoveUnits per foot
	uint32_t moveBudget = 0; // the creature's speed, in the same units
	uint8_t flags = 0;
	uint32_t worldTicks = 0; // world time advanced so far this round (a round is core->Time.round_size)
	uint32_t actionClock = 0; // the clock the active creature's attacks are timed by (Game::ActionTime)

	/** The global ID of the creature whose turn it is; 0 outside a fight. */
	ieDword Current() const { return active && current < order.size() ? order[current].id : 0; }
	bool operator==(const TurnBasedState5e& o) const;
	bool operator!=(const TurnBasedState5e& o) const { return !(*this == o); }
};

namespace TurnBased5e {
	/** Movement is measured in 1/48 ft: a pixel across is 1/16 ft, one up or down 1/12 ft (Feet2Pixels). */
	constexpr uint32_t MoveUnits = 48;
	/** A creature's speed in feet: 30 at BG's walking rate (movement rate 9), scaled by its own (haste, slow, encumbrance). */
	GEM_EXPORT int SpeedFeet(const Actor& actor);
	/** The length of a step of dx, dy pixels in MoveUnits. */
	GEM_EXPORT uint32_t StepLength(int dx, int dy);

	/** The host's TURN_BASED option is on. */
	GEM_EXPORT bool Enabled(const Game& game);
	/** A turn-based fight is on and not suspended: turns, freezing and the turn clock apply. */
	GEM_EXPORT bool Governs(const Game& game);
	/** Whether actor stands still because it is someone else's turn (alive, not the current creature). */
	GEM_EXPORT bool Frozen(const Game& game, const Actor& actor);
	/** Whether it is actor's turn in a governing fight. */
	GEM_EXPORT bool IsTurnOf(const Game& game, const Actor& actor);

	/** The 5e round (Combat5e::Round) while a fight governs: roundBase + round. */
	GEM_EXPORT uint32_t Round(const Game& game);
	/** The turn timeout in ticks (TURN_TIMEOUT seconds), 0 for none. */
	GEM_EXPORT uint32_t TimeoutTicks(const Game& game);

	/**
	 * Before the tick's world updates (Game::SimulationTick, after the commands): suspends or resumes the
	 * fight for cutscenes and dialogue, starts a fight when hostiles come in sight, adds newcomers to the
	 * order, ends it when no hostile is left. Returns whether the fight governs this tick.
	 */
	GEM_EXPORT bool BeforeTick(Game& game);
	/** After the scripts ran: counts the turn's ticks and ends the turn when it is over. */
	GEM_EXPORT void AfterTick(Game& game);

	/** Starts a fight now with the given creatures (tests; BeforeTick finds them itself). */
	GEM_EXPORT void StartFight(Game& game, const std::vector<Actor*>& combatants);
	/** Ends the fight: real time again. */
	GEM_EXPORT void EndFight(Game& game);
	/** Ends the current turn: the world advances by the turn's share of the round, the next creature begins. */
	GEM_EXPORT void NextTurn(Game& game);

	// the active creature's tokens
	/** PerformAttack: -1 not governed (real-time rules), 0 no new round of attacks this turn, 1 begin one now. */
	GEM_EXPORT int AttackRoundGate(Actor& actor);
	/** Whether actor may start a cast that takes its action (false: it has used it this turn). */
	GEM_EXPORT bool MayCast(const Actor& actor);
	/** actor began a cast (bonus: as its bonus action, which takes nothing more here). */
	GEM_EXPORT void NoteCast(Actor& actor, bool bonus);
	/** actor took an action other than an attack or a spell (Disengage). */
	GEM_EXPORT void UseAction(Actor& actor);
	/** Map::UpdateScripts, before a step: false when actor's movement is used up (its walk is stopped). */
	GEM_EXPORT bool MayStep(Game& game, Actor& actor);
	/** After a step from oldPos: counts the movement. */
	GEM_EXPORT void Stepped(Game& game, const Actor& actor, const Point& oldPos);
	/** The feet of movement the current creature has left. */
	GEM_EXPORT int MovementLeftFeet(const Game& game);

	// EndTurn5e (CommandVerb::EndTurn5e)
	/** Whether cmd may end the turn: actors[0] is the current creature, its turn a player's, ints[0] the turn serial, cmd.seat its seat. */
	GEM_EXPORT bool CheckEndTurn(const Game& game, const Command& cmd, std::string* reason);
	GEM_EXPORT bool ApplyEndTurn(Game& game, const Command& cmd);

	// SwitchTurnBased5e (CommandVerb::SwitchTurnBased5e): retired. The mode is a whole-run setting chosen at the new
	// game; the verb keeps its number and is always refused (reason says why: malformed, not the host, not a 5e game,
	// or the mode is the game's for the whole run).
	GEM_EXPORT bool CheckSwitch(const Game& game, const Command& cmd, std::string* reason);
	GEM_EXPORT bool ApplySwitch(Game& game, const Command& cmd);
}

}

#endif
