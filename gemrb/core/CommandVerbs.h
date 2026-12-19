// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Internal to the command code (fork/ARCHITECTURE.md, S3): the appliers of the verbs that live
// outside CommandApply.cpp and the lookups they share.

#ifndef COMMANDVERBS_H
#define COMMANDVERBS_H

#include "Command.h"
#include "Store.h"

#include <array>

namespace GemRB {

class Actor;
class Game;
class Item;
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
	GEM_EXPORT int ApplyDropItem(Game& game, const Command& cmd, bool& applied);
	int ApplyContainerItem(Game& game, const Command& cmd, bool& applied);
	int ApplyStoreItem(Game& game, const Command& cmd, bool& applied);
	int PredictItemCommand(const Game& game, const Command& cmd);
	/** Bag's arguments (a bag of holding the actor carries; host: any store); peers keep other stores open. */
	bool CheckBag(const Game& game, const Command& cmd, bool host, std::string* reason);
	bool ApplyBag(Game& game, const Command& cmd);
	/** The store window closed (LeaveStore): the bag windows and the right-hand bags close too. */
	void CloseBags(Game& game, const ResRef& store);
	/** StoreItem from a peer: the open store and the seat's own right-hand bag only. */
	bool CheckPeerStoreItem(const Game& game, const Command& cmd, std::string* reason);

	// the store rules the server applies (GUISTORE.py's, moved so that peers cannot set the prices)
	constexpr size_t StoreButtonCount = 7;
	using StoreButtonList = std::array<StoreActionType, StoreButtonCount>;
	/** The store window's buttons for a store type, in order (Optional ones depend on the store's flags). */
	GEM_EXPORT const StoreButtonList& StoreButtons(StoreType type);
	/** The store flag that enables an optional button. */
	GEM_EXPORT StoreActionFlags StoreButtonBit(StoreActionType action);
	/** Whether the store's window offers action (a button of its type that its flags allow). */
	GEM_EXPORT bool StoreOffers(const Store& store, StoreActionType action);
	/**
	 * GemRB.IsValidStoreItem: what may be done with an item; type 0 is actor's GUI inventory
	 * slot, 1 the store's item, 2 the right-hand store's (rhstore) item. None if there is no item.
	 */
	GEM_EXPORT StoreActionFlags StoreItemActions(const Store& store, const Store* rhstore, const Actor& actor, int slot, int type);
	/**
	 * GUISTORE.GetRealPrice: what one item (usages: its first charge counter) costs when the
	 * store sells it, or fetches when the store buys it (storeBuys), bartered by the party.
	 */
	GEM_EXPORT int StoreItemPrice(const Game& game, const Store& store, const Actor& actor, const Item& item, ieWord usages, bool storeBuys);
	/** GUISTORE.GetRealCurePrice: the price of the store's cure for patient; -1 if there is no such cure. */
	GEM_EXPORT int StoreCurePrice(const Store& store, size_t cure, const Actor& patient);

	// CommandGame.cpp
	/** JournalEntry from a peer: a valid note, section, chapter and feedback; strrefs are host only. */
	bool CheckPeerJournalEntry(const Game& game, const Command& cmd, std::string* reason);
	bool ApplyJournalEntry(Game& game, const Command& cmd);
	bool ApplyLeaveParty(Game& game, const Command& cmd);
	bool ApplyEndCutScene(const Command& cmd);
	/** AssignSeat's arguments: a seat in range, party members (each once), or a seat to release. */
	GEM_EXPORT bool CheckAssignSeat(const Game& game, const Command& cmd, std::string* reason);
	bool ApplyAssignSeat(Game& game, const Command& cmd, int& changed);
	/**
	 * Whether cmd.seat commands every actor cmd names (CommandQueue::seatOwnership): party members
	 * assigned to it (Game::SeatOf), charmed creatures and summons; a DropItem's giver, both of
	 * SwapPCs' slots, a batch's parts alike. AssignSeat names other seats' party members: exempt; with
	 * SeatPermission::OthersInventory the item verbs (PickUpItem, DropItem, ContainerItem) may name any party member. Without it a DropItem may still name
	 * another seat's member as the receiver (giving), if it displaces nothing there.
	 */
	GEM_EXPORT bool CheckSeatOwnership(const Game& game, const Command& cmd, std::string* reason);
	/**
	 * Whether DropItem cmd would displace an item of another seat's party member id (an occupied explicit slot that
	 * does not stack): a swap pulls the item out of their inventory, which a mere giver may not do.
	 */
	GEM_EXPORT bool DropWouldDisplace(const Game& game, const Command& cmd, ieDword id);
	/** SetPermissions' arguments: a player seat in range (not the host's) and known SeatPermission bits. */
	GEM_EXPORT bool CheckSetPermissions(const Game& game, const Command& cmd, std::string* reason);
	bool ApplySetPermissions(Game& game, const Command& cmd);
	/**
	 * Whether cmd.seat may do what cmd does (Game::SeatPermissions, fork/CLIENT.md §10b): spending the party's gold in
	 * stores, travelling, starting conversations, pausing, levelling up and changing characters, a batch part by part.
	 * The host's seat and the session's own may do everything. The inventory permission is CheckSeatOwnership's.
	 */
	GEM_EXPORT bool CheckSeatPermissions(const Game& game, const Command& cmd, std::string* reason);
	/** The GUI's dragged item shows what the local seat holds. */
	void ShowHeldItem(const Game& game);

	// CommandPeer.cpp
	/** The action name of a script action text ("MoveToPoint([1.2])" → "MoveToPoint"). */
	std::string ActionName(const std::string& text);

	// CommandEffects.cpp (fork/CLIENT.md §10: the GUI's effects, spontaneous casting, loot)
	/** A resource name of 1-8 plain characters (no path, no separators). */
	GEM_EXPORT bool PlainResRef(const std::string& name);
	GEM_EXPORT bool PlainResRef(const ResRef& name);
	/** ApplyEffect's text: the opcode name and up to three more resrefs (resource 2, 3, source). */
	struct EffectText {
		std::string opcode;
		ResRef resource2;
		ResRef resource3;
		ResRef source;
	};
	GEM_EXPORT bool ParseEffectText(const std::string& text, EffectText& out);
	GEM_EXPORT std::string MakeEffectText(const std::string& opcode, const ResRef& resource2, const ResRef& resource3, const ResRef& source);
	int ApplyEffectCommand(Game& game, const Command& cmd, bool& applied);
	/** A class ability of the actor's clab tables at its level: applied ("AP_") or gained ("GA_", SPIN entries). */
	bool ClassAbilityEntitled(const Actor* actor, const ResRef& ref, bool gained);
	/** An HLA the actor may take now (its lu<abbr>.2da tables; earlier: the batch's parts before). */
	bool HLAEntitledNow(const Actor* actor, const ResRef& ref, const std::vector<Command>* earlier, std::string* reason);
	/** The actor's class row (CLASS.IDS name) and, for a multiclass, its parts. */
	std::vector<std::string> ActorClassRows(const Actor* actor);
	/** The CLASS.IDS name of a class ID (clastext.2da or classes.2da). */
	std::string ClassRowName(ieDword classID);
	/**
	 * The highest level xp makes any class of the actor due (xplevel.2da, LUCommon.GetNextLevelFromExp
	 * with all the XP: an upper bound for multi-, dual- and 5e classes), or -1 without the table.
	 */
	int LevelDue(const Actor* actor, ieDword xp);

	// --- level-ups computed by the simulation (SessionLevelUp; fork/VALHALLA.md "Level-ups") ---
	/**
	 * Whether a peer's changes to the actor's levels, hit points, THAC0, saves, lore, thief skills and
	 * proficiencies are only bounded (the old rules): in games whose level-ups the simulation does
	 * not compute, for 5erules.2da's per-class level-ups, and in a dual-class batch (DualClass.py).
	 * Otherwise only a LevelUp command raises them.
	 */
	bool LevelUpStatsBounded(const Actor* actor);
	/** The LevelUp command of the actor among the batch's earlier parts, or nullptr. */
	const Command* EarlierLevelUp(const Actor* actor, const std::vector<Command>* earlier);

	// CommandSpells.cpp (fork/CLIENT.md §10: what a peer may learn)
	/** The spell a scroll in the actor's inventory slot teaches (GemRB.GetItem's "Spell"), or none. */
	GEM_EXPORT ResRef ScrollSpell(const Actor* actor, int slot);
	/**
	 * LearnSpell from a peer: a scroll it scribes (batch: the next part destroys it), a stored
	 * sequencer's innate, a class ability or HLA, or a level-up pick within the known tables.
	 * batch: the batch holding cmd at index, or nullptr for a lone command.
	 */
	bool CheckPeerLearnSpell(const Game& game, const Command& cmd, const std::vector<Command>* batch, size_t index, std::string* reason);
	/**
	 * The peer rules of the GUI's effects (ApplyEffect) and of the spells the GUI applies
	 * (ApplySpell: innates the actor has, HLAs and class abilities it is entitled to).
	 * earlier: the parts of the same batch before this one (a prerequisite HLA picked in the
	 * same level-up), or nullptr.
	 */
	bool CheckPeerEffect(const Game& game, const Command& cmd, const std::vector<Command>* earlier, std::string* reason);
	/** next: the batch's part after cmd; an HLA's spell is followed by its HLA effect (LUHLASelection). */
	bool CheckPeerApplySpell(const Game& game, const Command& cmd, const std::vector<Command>* earlier, std::string* reason, const Command* next = nullptr);
	/** Whether next is the HLA effect (ApplyEffect HLA) of ref on the actor: an HLA pick's count. */
	bool IsHLAPick(const Command* next, const Actor* actor, const ResRef& ref);
	/** PrepareSpontaneousCast's arguments: a ready memorisation of resref, text known at its level. */
	bool CheckSpontaneousCast(const Game& game, const Command& cmd, std::string* reason);
	int ApplyPrepareSpontaneousCast(Game& game, const Command& cmd, bool& applied);
	int PredictPrepareSpontaneousCast(const Game& game, const Command& cmd);
	bool ApplyConsolidateLoot(Game& game, const Command& cmd);

	// CommandCombat5e.cpp (core/Combat5e.h): Reaction5e .. ChooseFeature5e
	bool CheckPeerCombat5e(const Game& game, const Command& cmd, std::string* reason);
	int ApplyCombat5e(Game& game, const Command& cmd, bool& applied);
	int PredictCombat5e(const Game& game, const Command& cmd);
	/**
	 * An Action command casting a 5e bonus-action spell (GameControl::TryToCast) that the actor can cast
	 * where it stands: cast at once, and its current action goes on. False to apply it as usual.
	 */
	bool ApplyBonusActionSpell(const Game& game, const Command& cmd);
}

}

#endif
