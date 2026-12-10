// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef COMMAND_H
#define COMMAND_H

#include "exports.h"
#include "ie_types.h"

#include "Region.h"
#include "Resource.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace GemRB {

class Game;

/**
 * What a player command does (fork/ARCHITECTURE.md, stage S3). The values are part of the
 * serialised form: append new verbs, never renumber.
 */
enum class CommandVerb : uint8_t {
	None = 0,
	/**
	 * Every actor runs a script action: text is the action (GenerateAction syntax); with
	 * CommandFlag::Direct it is aimed at target (GenerateActionDirect). The parameter
	 * overrides and side effects are chosen by flags. Moves, attacks, talking, spellcasting at
	 * a target or point, item use, lock picking, doors and containers are all this verb.
	 */
	Action = 1,
	/** Every actor heads for the travel region target (Actor::UseExit). */
	UseExit = 2,
	/** actors[0] clicked the travel region target: trigger, LastMarked, no go-closer. */
	ClickTravel = 3,
	/** actors[0] clicked the trigger region target: its dialogue or its script, at once. */
	ClickTrigger = 4,
	/** Dialogue choice ints[0] (-1 opens the dialogue) in the dialogue at serial ints[1]. */
	DialogChoose = 5,
	/** Pause (ints[0] = 1) or unpause (0) with the PF_* flags ints[1]. */
	Pause = 6,
	/** Every actor's modal state becomes ints[0] (Modal), spell resref, feedback ints[1]. */
	SetModal = 7,
	/** actors[0] stops (Stop()), clears its modal state if ints[0]; if ints[1] only a breakable action. */
	Stop = 8,
	/**
	 * Quick slots of actors[0] (see the GemRB.* functions of the same names):
	 * SetupQuickSlot ints = qslot, action; SetupQuickSpell ints = slot, which, type;
	 * SetupQuickItemSlot ints = qslot, inventory slot, header; SetEquippedQuickSlot ints =
	 * slot, ability.
	 */
	SetupQuickSlot = 9,
	SetupQuickSpell = 10,
	SetupQuickItemSlot = 11,
	SetEquippedQuickSlot = 12,
	/** Swaps party slots ints[0] and ints[1] (Game::SwapPCs). */
	SwapPCs = 13,
	/** Sets the formation: ints[0] < 0 picks formation ints[1], else slot ints[0] becomes ints[1]. */
	SetFormation = 14,
	/** actors[0] uses the item in inventory slot ints[0], header ints[1], flags ints[2], untargeted. */
	UseItem = 15,
	/** actors[0] applies spell resref to itself at once (untargeted innates, no spell slot spent). */
	ApplySpell = 16,

	Count
};

/** Flags of the Action verb (and of the generic part of others). Serialised; append only. */
namespace CommandFlag {
	enum : uint32_t {
		Append = 1u << 0, // queue the action (AddAction) instead of replacing (CommandActor)
		StopFirst = 1u << 1, // Stop() the actor first
		ClearModal = 1u << 2, // SetModal(None) first
		SetDestination = 1u << 3, // Destination = point (the target reticle while paused)
		Int0 = 1u << 4, // override the generated action's parameters
		Int1 = 1u << 5,
		Int2 = 1u << 6,
		Point = 1u << 7,
		ResRef = 1u << 8,
		ClickTrigger = 1u << 9, // the target gets trigger_clicked from the actor
		MarkTarget = 1u << 10, // actor's LastMarked = target
		OpenContainer = 1u << 11, // Interface::SetCurrentContainer(actor, target)
		PSTWorldMapping = 1u << 12, // IF_PST_WMAPPING on the actor
		Direct = 1u << 13, // aim the action at target (GenerateActionDirect)
		DialogTarget = 1u << 14, // the dialogue handler's target becomes target (talk clicks)
		InFront = 1u << 15, // with Append: AddActionInFront
		ClearPathKeep = 1u << 16 // with replace: CommandActor(action, false), keeps the path
	};
}

/**
 * A player-originated change of the game: who issued it (seat), which actors it commands
 * (global IDs), the verb and its arguments, and the simulation tick it is applied at
 * (Game::RealTime at the start of that tick). Commands are the only way player input reaches
 * the simulation; peers exchange them, and a replicated simulation applies the same commands
 * at the same ticks in the same order (tick, seat, sequence).
 */
struct GEM_EXPORT Command {
	uint32_t tick = 0;
	uint8_t seat = 0;
	uint32_t sequence = 0;
	CommandVerb verb = CommandVerb::None;
	std::vector<ieDword> actors; // global IDs
	ieDword target = 0; // global ID of the target scriptable, 0 for none
	std::string text; // the script action of the Action verb
	Point point;
	std::array<int32_t, 4> ints {};
	ResRef resref;
	uint32_t flags = 0;

	Command() noexcept = default;
	explicit Command(CommandVerb verb) noexcept
		: verb(verb) {}

	/** A script action for one actor. */
	static Command Action(ieDword actor, std::string action, uint32_t flags = 0, ieDword target = 0);

	bool operator==(const Command& other) const noexcept;
	bool operator!=(const Command& other) const noexcept { return !(*this == other); }
	/** Application order: tick, then seat, then sequence. */
	bool AppliesBefore(const Command& other) const noexcept;

	std::string dump() const;
};

/**
 * The binary form: little-endian, variable-length integers (LEB128, signed ones zigzag),
 * strings length-prefixed, optional fields behind a presence mask. Deserialisation checks
 * every length against the input and rejects anything malformed (commands come from peers).
 */
GEM_EXPORT void SerializeCommand(const Command& cmd, std::vector<uint8_t>& out);
/** Reads one command at offset, advancing it; false (and offset unchanged) if malformed. */
GEM_EXPORT bool DeserializeCommand(const std::vector<uint8_t>& in, size_t& offset, Command& cmd);
/** A command list: a count, then the commands. */
GEM_EXPORT std::vector<uint8_t> SerializeCommands(const std::vector<Command>& cmds);
GEM_EXPORT bool DeserializeCommands(const std::vector<uint8_t>& in, std::vector<Command>& cmds);

/**
 * The commands waiting for their tick, per Game. Submit() stamps a local command with the
 * next tick plus the input delay (0 locally; a lockstep session uses a few ticks, so peers
 * receive it before it is due), the local seat and the seat's next sequence number; Insert()
 * takes a command stamped elsewhere (a peer, a replay). Game::SimulationTick() applies the
 * due ones at its start, paused or not.
 */
class GEM_EXPORT CommandQueue {
public:
	using Recorder = std::function<void(const Command&)>;

	/** Stamps cmd for the tick after `currentTick` ticks have run (+ input delay) and queues it. */
	const Command& Submit(Command cmd, uint32_t currentTick);
	/** Queues an already stamped command; false if its tick has already been applied. */
	bool Insert(Command cmd);
	/** Applies (in order) and removes every command due at tick; returns how many. */
	size_t ApplyDue(Game& game, uint32_t tick);

	size_t Pending() const noexcept { return pending.size(); }
	const std::vector<Command>& PendingCommands() const noexcept { return pending; }
	void Clear() noexcept { pending.clear(); }

	unsigned int inputDelay = 0;
	uint8_t localSeat = 0;
	/** Sees every command as it is applied (record → replay). */
	Recorder recorder;

private:
	std::vector<Command> pending; // sorted by AppliesBefore
	std::map<uint8_t, uint32_t> nextSequence;
	uint32_t appliedUpTo = 0; // ticks below this have been applied
	bool appliedAny = false;
};

/** Applies one command to game now; false if it did nothing (stale actors, bad arguments). */
GEM_EXPORT bool ApplyCommand(Game& game, const Command& cmd);

/**
 * The simulation write window (stage S3): open while the simulation runs a tick (and so while
 * commands are applied). In deterministic mode, with the guard armed, key state setters
 * (action queues, modal state, inventory, spellbook) count writes made outside it: a test arms
 * it to prove nothing changes the game state between ticks.
 */
class GEM_EXPORT SimulationWriteGuard {
public:
	class Scope {
	public:
		Scope() noexcept;
		~Scope() noexcept;
		Scope(const Scope&) = delete;
		Scope& operator=(const Scope&) = delete;

	private:
		bool previous;
	};

	static bool InWindow() noexcept;
	static void Arm(bool armed) noexcept;
	static bool IsArmed() noexcept;
	/** Called by setters: counts (and logs) a write if armed, deterministic and outside the window. */
	static void Note(const char* what) noexcept;
	static unsigned int Violations() noexcept;
	static void ResetViolations() noexcept;
};

}

#endif
