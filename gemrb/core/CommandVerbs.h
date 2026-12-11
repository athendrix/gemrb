// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Internal to the command code (fork/ARCHITECTURE.md, S3): the appliers of the verbs that live
// outside CommandApply.cpp and the lookups they share.

#ifndef COMMANDVERBS_H
#define COMMANDVERBS_H

#include "Command.h"

namespace GemRB {

class Actor;
class Game;
class Scriptable;

namespace CommandDetail {
	/** The scriptable with globalID in any loaded map, or the game's actor of that ID. */
	Scriptable* FindScriptable(const Game& game, ieDword globalID);
	/** A creature the players may give orders to (party member or EA ≤ EA_CHARMED). */
	Actor* FindCommandable(const Game& game, ieDword globalID);
	/** Whether cmd was issued by this machine's seat (its feedback, sounds and cursor are shown). */
	bool IsLocal(const Game& game, const Command& cmd);

	/** SetCreatureStat's flag for the PCStats extra settings (GemRB.SetPlayerStat). */
	constexpr unsigned int ExtraSettingsStat = 0x1000;
	/**
	 * SetCreatureStat's flag for a spellbook's memorizable slot count (GemRB.SetMemorizableSpellsCount):
	 * MemorizableSlotsStat | book type << 4 | spell level, the value is the count.
	 */
	constexpr unsigned int MemorizableSlotsStat = 0x2000;
	constexpr ieDword MaxMemorizableSlots = 255;
	/** A base stat as GemRB.SetPlayerStat sets it (AC, THAC0 and PCStats extras included). */
	int SetCreatureStat(Actor* actor, unsigned int statID, ieDword value, bool pcf);

	// CommandItems.cpp; each returns the verb's result value, applied is set when it did something
	int ApplyPickUpItem(Game& game, const Command& cmd, bool& applied);
	int ApplyDropItem(Game& game, const Command& cmd, bool& applied);
	int ApplyContainerItem(Game& game, const Command& cmd, bool& applied);
	int ApplyStoreItem(Game& game, const Command& cmd, bool& applied);
	int PredictItemCommand(const Game& game, const Command& cmd);
	/** The GUI's dragged item shows what the local seat holds. */
	void ShowHeldItem(const Game& game);

	// CommandPeer.cpp
	/** The action name of a script action text ("MoveToPoint([1.2])" → "MoveToPoint"). */
	std::string ActionName(const std::string& text);
}

}

#endif
