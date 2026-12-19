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

	// --- S3 completion (branch s3-finish) ----------------------------------------------------
	// The GUI-synchronous verbs below are run with Game::RunCommand(): applied at once in a
	// local session, queued in a networked one (see CommandQueue::AppliesAtOnce()).

	/**
	 * The item in seat's hand (Game::GetHeldItem): actors[0] picks up ints[1] (0 all) of the
	 * item in GUI inventory slot ints[0] (ints[2] = 0), or in slot ints[0] of the pile at its
	 * feet (ints[2] = 1). Gold goes to the party at once. Fails if the hand is full.
	 */
	PickUpItem = 17,
	/**
	 * The item in seat's hand goes to actors[0], GUI slot ints[0] or -1 (any equipping slot),
	 * -2 (the pile at its feet), -3 (any backpack slot); target is the party member handing it
	 * over (distance check), 0 for none. Result: ASI_FAILED, ASI_PARTIAL, ASI_SUCCESS or
	 * ASI_SWAPPED (the displaced item is now in the hand).
	 */
	DropItem = 18,
	/**
	 * actors[0] moves an item between its inventory and a container: ints[0] slot, ints[1] = 0
	 * puts inventory slot ints[0] into the container, 1 takes container slot ints[0]; the
	 * container is target, or with target 0 the pile at the actor's feet.
	 */
	ContainerItem = 19,
	/** Spellbook of actors[0]: type ints[0], level ints[1], index ints[2]; ints[3] enabled. */
	MemorizeSpell = 20,
	/** ints as MemorizeSpell; ints[3] only depleted (1) / non-depleted (2) of the same resref. */
	UnmemorizeSpell = 21,
	/** actors[0] learns resref: ints = LearnSpell flags, book type (-1 any), level (-1 its own). */
	LearnSpell = 22,
	/** actors[0] forgets resref, or with ints[3] = 1 known spell type ints[0], level ints[1], index ints[2]. */
	RemoveSpell = 23,
	/** The party rests: ints = RestChecks, movie, hp (GemRB.RestParty). Result: a cutscene started. */
	Rest = 24,
	/**
	 * Store resref (text: the right-hand store/bag resref, if any): ints[3] = 0 ChangeStoreItem
	 * (actors[0], slot ints[0], StoreActionFlags ints[1]); 1 SetPurchasedAmount (slot ints[0],
	 * amount ints[1], right-hand ints[2]); 2 a failed theft by actors[0] (StealFailed); 3 the
	 * store's cure ints[0] on actors[0], cast by the owner if ints[1], paid (the temple window);
	 * 4 a donation of ints[0] gold, paid, buys reputation (no store needed; result: the
	 * increase); 5 a trade by actors[0], StoreActionFlags ints[1]: the selection bought, sold or
	 * identified, or store item ints[0] stolen (the roll is the applier's), priced and paid here
	 * (CommandDetail::StoreItemPrice; result: ASI_SUCCESS, ASI_PARTIAL for a theft without room,
	 * else ASI_FAILED); 6 drink ints[0] for actors[0], paid; 7 room ints[0] rented, paid.
	 * Peers: see CheckPeerCommand (no unpaid trades, no StealFailed).
	 */
	StoreItem = 25,
	/** Party gold changes by ints[0]; feedback if ints[1]. Host only (peers pay through StoreItem). */
	PartyGold = 26,
	/** World-map travel to area resref, entrance text, direction ints[0] (GemRB.CreateMovement). */
	Travel = 27,
	/** A map note at point in the area of actors[0]: text (UTF-8, empty removes), colour ints[0]. */
	MapNote = 28,
	/**
	 * Sets the script variable text ("CONTEXT:NAME", context GLOBAL or an area; LOCALS of
	 * actors[0] if given) to ints[0]. From a non-host seat only allowlisted names (see
	 * CheckPeerCommand).
	 */
	SetVariable = 29,
	/**
	 * A script-level change from the GUI or console; ints[0] picks it (ScriptOp). Host only,
	 * except RevealArea and ExecuteString of a peer-allowlisted action (see CheckPeerCommand).
	 * The context (and its area) is target, else actors[0], else the game's current area.
	 * ExecuteString: text is the action. CreateCreature: resref at point if ints[1], else by actors[0].
	 * RevealArea: point, radius ints[1], value ints[2]. ExploreArea: ints[1] explored.
	 * SetMapDoor: door text, open ints[1]. SetMapExit: text "exit" or "exit\nentrance", area
	 * resref (empty disables the exit). SetMapRegion: region text,
	 * script resref (empty disables). SetMapAnimation: BAM resref at point, flags ints[1],
	 * cycle ints[2], height ints[3].
	 */
	Script = 30,
	/** Base stat ints[0] of actors[0] becomes ints[1]; PCF run unless ints[2] (GemRB.SetPlayerStat). */
	SetStat = 31,
	/**
	 * A composite: text is a serialised command list (SerializeCommands) applied in order,
	 * all at once, by the seat of the batch (level-up, record-screen changes). Sub-commands
	 * may not be batches or host-only verbs.
	 */
	Batch = 32,

	// --- 5e (branch perclass-5e) ---------------------------------------------------------------

	/**
	 * actors[0] takes a level in class ints[0] (CLASS.IDS; 5erules.2da PER_CLASS_LEVELS,
	 * Actor::TakeClassLevel5e). The rules are checked when applied. Result: the
	 * FifthEditionRules::ClassLevelUp value, 0 (Ok) when the level was taken.
	 */
	TakeClassLevel = 33,

	// --- the client's windows (branch client-ui, fork/CLIENT.md) -------------------------------

	/** The container window closes: the current container is closed (an empty pile is removed). */
	LeaveContainer = 34,
	/** The store window closes: the current store is saved (to the cache) and closed. */
	LeaveStore = 35,
	/**
	 * actors[0]'s inventory slot ints[0] (an inventory index): ints[3] = 0 its flags change by
	 * ints[1] with BitOp ints[2] (GemRB.ChangeItemFlag); 1 ints[1] of it (0 all) are destroyed
	 * (GemRB.RemoveItem: a scribed scroll). Result: 1 when it changed.
	 */
	InventoryItem = 36,
	/**
	 * A party member's settings: ints[0] = 0 its script ints[1] becomes resref
	 * (GemRB.SetPlayerScript), 1 its sound set becomes text (GemRB.SetPlayerSound).
	 */
	PlayerSetting = 37,

	// --- the M4 left-overs (branch client-rest, fork/CLIENT.md §10, §11) ----------------------

	/**
	 * An effect from the GUI on actors[0] (GemRB.ApplyEffect, DispelEffect, RemoveEffects):
	 * ints[0] is the EffectOp. Apply: text is the opcode name, then optionally "\n" and
	 * resource 2, resource 3 and the source resref (one per line); resref is resource 1,
	 * ints[1] parameter 1, ints[2] parameter 2, ints[3] the timing mode. Dispel: text is the
	 * opcode name, ints[2] parameter 2 (RemoveAllEffectsWithParam). RemoveBySource: every
	 * effect whose source is resref. From a non-host seat only the GUI's own uses
	 * (CheckPeerCommand, fork/CLIENT.md §10).
	 */
	ApplyEffect = 38,
	/**
	 * Spontaneous casting (GemRB.PrepareSpontaneousCast): actors[0]'s memorised resref of book
	 * type ints[0] is depleted for the known spell text of the same type and level ints[1].
	 * Result: 1 when it was depleted.
	 */
	PrepareSpontaneousCast = 39,
	/** actors[0] gathers the visible piles at its feet and opens them (GemRB.ConsolidateLoot). */
	ConsolidateLoot = 40,
	/**
	 * A bag of holding as a store for the seat (GemRB.LoadRighthandStore, CloseRighthandStore,
	 * EnterStore): ints[1] = 1 opens the bag resref that actors[0] carries in inventory slot
	 * ints[0], beside the open store (ints[2] = 0, the right-hand store) or as the current
	 * store (ints[2] = 1, the inventory's bag window); ints[1] = 0 closes the seat's
	 * right-hand bag. Without an actor, ints[2] = 1 opens store resref (host only).
	 */
	Bag = 41,
	/**
	 * The journal (GemRB.SetJournalEntry): text (UTF-8, at most MaxJournalNote bytes, see
	 * Game::ValidPlayerNote) becomes a player note in section ints[0], chapter ints[1] (-1
	 * the current one), with feedback strref ints[2] (-1 none). Without text, strref ints[3]
	 * is added to section ints[0], or with ints[0] = -1 deleted (host only).
	 */
	JournalEntry = 42,
	/**
	 * actors[0] leaves the party (GemRB.LeaveParty, the party reform window), first talking
	 * if ints[0] (2: with its leave-party dialogue file). Host only.
	 */
	LeaveParty = 43,
	/** The cutscene mode ends (GemRB.EndCutSceneMode, the death window). Host only. */
	EndCutScene = 44,
	/**
	 * The text screen ints[0] (Game::OpenTextScreen(), a server-side serial) is closed and the
	 * pause it made lifted (TextScreen.py's Done). Only the open one: a late or second Done is a
	 * no-op, so it cannot lift a pause another player set since. Any seat (co-op: the first Done).
	 */
	DismissTextScreen = 45,
	/**
	 * Party members change hands (fork/CLIENT.md §10a): actors (party members, at least one)
	 * are commanded by seat ints[0] from now on (Game::HostSeat: the host's again). Without
	 * actors, every party member of seat ints[1] goes back to the host (ints[0] must be
	 * Game::HostSeat): a seat that left the session, the server's own command. Host only:
	 * refused from every seat but Game::HostSeat and the session's own.
	 */
	AssignSeat = 46,

	// --- session saves (fork/VALHALLA.md, "Saves") -------------------------------------------
	// Not applied by the game: a session's server (Valhalla::Server) takes them out of the
	// queue and runs them between ticks, at the tick they are for, so every replica saves and
	// loads at the same point. A local game saves and loads directly (GUIScript).

	/**
	 * Save the game into the server's save folder: ints[0] = 1 a quick save to savegame.2da's
	 * slot ints[1] (GUISAVE.QuickSavePressed: 1, Throne of Bhaal 4); ints[0] = 0 a named save,
	 * text its name, replacing the save whose SaveID is ints[1] (0: a new one). Any seat.
	 */
	SaveGame = 47,
	/** Load the save folder text (its folder name, e.g. 000000001-Quick-Save) for everyone. Any seat. */
	LoadGame = 48,

	// --- a new game in a session (fork/VALHALLA.md, "A new game") -----------------------------
	// Also the session's, run between ticks like the saves: every replica starts the same game,
	// rolls the same scores and creates the same characters at the same tick.

	/**
	 * Start a new game for everyone (bg2's Start.py and Start2.NewSingle): ints[0] = 0 a
	 * Shadows of Amn game (BALDUR, WORLDMAP, PlayMode 0), 1 a Throne of Bhaal game (BALDUR25,
	 * WORLDM25, PlayMode 2). The seats then create their characters. Host only.
	 */
	NewGame = 49,
	/**
	 * Create a character for the seat (fork/CLIENT.md §11a): text is its description
	 * (SessionCharGen::Encode), checked by the rules of single-player chargen. The host's
	 * first one is the protagonist (Player1). Any seat, at most SessionCharGen::MaxDescription bytes.
	 */
	CreateCharacter = 50,
	/**
	 * Roll ability scores for the seat (GUICG4.RollPress) from the simulation's RNG: text is
	 * "RACE,CLASS" (racetext and classes.2da rows), ints[0] the kit (kitlist row, 0 none). The
	 * server answers with an AbilityRoll event to that seat. Any seat.
	 */
	RollAbilities = 51,
	/** Enter the new game once the protagonist exists (CharGenEnd.RunGame). Host only. */
	StartGame = 52,

	/**
	 * Level up actors[0] (fork/VALHALLA.md, "Level-ups"): text holds the player's choices
	 * (SessionLevelUp::Encode: proficiency stars, thief skill points); the simulation works out the
	 * rest (hit points from its dice, THAC0, saves, lore, levels, spell slots, priest spells) as
	 * LevelUp.py does and refuses choices the character is not entitled to. The spells and HLAs
	 * picked follow in the same batch, which it must open.
	 */
	LevelUp = 53,
	/**
	 * A part of a file of the seat's own, for its next character (fork/VALHALLA.md, "Portraits and
	 * voice sets"): ints[0] the kind (SessionAssets::Kind), ints[1] the offset of text in the file,
	 * ints[2] the file's size, ints[3] for a voice clip its suffix and the set's clip count
	 * (SessionAssets::Chunks; kinds: the large and small portrait, a voice clip, a character
	 * file); text the bytes (at most SessionAssets::ChunkSize). The server checks
	 * the complete file and keeps it by the name of its content. Any seat.
	 */
	CharacterAsset = 54,

	// --- 5e combat (core/Combat5e.h, fork/5e/README.md) ---------------------------------------

	/**
	 * The answer to the 5e reaction prompt ints[0] (Game::reactionPrompts5e) of actors[0]: take the
	 * reaction (ints[1] = 1) or not (0). The seat commanding that actor, or the host.
	 */
	Reaction5e = 55,
	/**
	 * actors[0]'s setting for the reaction text (Combat5e::OpportunityAttack "*OPPORT", or a reaction
	 * spell's resref) becomes ints[0] (ActorCombat5e::Setting: 0 always, 1 never, 2 ask).
	 */
	ReactionSetting5e = 56,
	/** actors[0] takes the Disengage action: no opportunity attacks against it this round; its attacks are spent. */
	Disengage5e = 57,
	/**
	 * Upcasting: actors[0]'s ready memorisation resref of book type ints[0], at level ints[1] (0-based), is
	 * depleted, and the actor's next cast of the known spell text (a lower level ints[2]) is upcast by the
	 * difference. The GUI then casts text without depleting it, as for PrepareSpontaneousCast. Result: 1 when done.
	 */
	Upcast5e = 58,
	/** The host's 5e game option text (a 5erules.2da row, FifthEditionRules::HostOptions) becomes ints[0]. Host only. */
	GameOption5e = 59,
	/**
	 * actors[0] takes the class feature option resref (a 5echoice.2da row: an Eldritch Invocation, a Metamagic
	 * option, a patron) on the level-up screen; refused unless its class level leaves a choice in the option's group.
	 */
	ChooseFeature5e = 60,
	/**
	 * Convert the character file text (an import name: the game's characters folder or the seat's upload) to
	 * this 5e game's rules for the seat (SessionCharGen::ConvertImport: level 1, the host's ability score method,
	 * species, background, starting gear). The server answers with an ImportConversion event to that seat: the
	 * preview, or that the file needs no conversion; a CreateCharacter of it with cnv=1 then takes the
	 * conversion it kept. Any seat; a session command, run between ticks.
	 */
	ConvertImport = 61,

	// --- the host's session management (fork/CLIENT.md §10b) -----------------------------------

	/**
	 * Seat ints[0] (1 to Game::MaxSeats - 1: the host's own seat always has every permission) gets the
	 * permissions ints[1] (SeatPermission bits, at most SeatPermission::All). Host only: refused from every
	 * other seat. Simulation state (Game::SeatPermissions), applied with its tick.
	 */
	SetPermissions = 62,

	// --- 5e turn-based mode (core/TurnBased5e.h) -----------------------------------------------

	/**
	 * actors[0] ends its turn in a turn-based fight; ints[0] is the turn (TurnBasedState5e::turnSerial), so a
	 * late or second press is dropped. Only the seat commanding that party member (the host's for those no
	 * seat has), only on its own turn, only a turn a player plays (TurnBased5e::CheckEndTurn).
	 */
	EndTurn5e = 63,
	/**
	 * Retired, kept so the numbers after it stay (the verbs are append-only): it switched the turn-based mode during
	 * the game. The mode is a whole-run setting now, chosen with the other host options at the new game (user
	 * decision 2026-12-19); this verb is refused from every seat, also the host's (TurnBased5e::CheckSwitch).
	 */
	SwitchTurnBased5e = 64,

	// --- 5e free preparation (FREE_PREPARATION, core/Spellbook.h) ------------------------------

	/**
	 * actors[0] prepares (ints[2] 1) or unprepares (ints[2] 0) the spell resref at level ints[1] (0-based) of its
	 * book type ints[0]; nothing else set. A party member's free-prepared book only: a spell it knows at that
	 * level (wizards their spellbook, priests their class list), not one the 5e lists removed, not prepared yet, at
	 * most as many as its slots of that level (Spellbook::CanPrepare). Costs no slot and needs no rest; any time,
	 * paused or in a turn-based fight. Checked at the intake and again where it applies.
	 */
	Prepare5e = 65,

	Count
};

/** The operations of CommandVerb::Script (serialised in ints[0]; append only). */
enum class ScriptOp : int32_t {
	ExecuteString = 0,
	CreateCreature = 1,
	RevealArea = 2,
	ExploreArea = 3,
	SetMapDoor = 4,
	SetMapExit = 5,
	SetMapRegion = 6,
	SetMapAnimation = 7,
	Count
};

/** The operations of CommandVerb::ApplyEffect (serialised in ints[0]; append only). */
enum class EffectOp : int32_t {
	Apply = 0,
	Dispel = 1,
	RemoveBySource = 2,
	Count
};

/** The longest character description of a CreateCharacter command (Valhalla's command_max is 1024). */
constexpr size_t MaxCharacterDescription = 960;

/** The longest player note of the journal, in UTF-8 bytes. */
constexpr size_t MaxJournalNote = 1024;

/**
 * What a player's seat may do in a session (CommandVerb::SetPermissions, fork/CLIENT.md §10b). The host's seat
 * always has every permission; the others start with Default. Serialised (commands, saves, events); append only.
 */
namespace SeatPermission {
	enum : uint8_t {
		StoreGold = 1u << 0, // spend the party's gold in stores (buy, identify, cures, drinks, rooms, donations)
		Travel = 1u << 1, // move the party to another area (area exits, the world map)
		Dialogue = 1u << 2, // start conversations
		ViewSheets = 1u << 3, // look at other seats' characters' sheets (a filter of the client's windows)
		Pause = 1u << 4, // pause and unpause the game
		LevelUp = 1u << 5, // level up and change its own characters (level-up, class features, record screen)
		OthersInventory = 1u << 6, // move items of party members another seat commands
		All = (1u << 7) - 1,
		Default = All & ~OthersInventory,
		Count = 7
	};
}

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

	// --- appended by s3-finish (the API above is unchanged) ---------------------------------

	/**
	 * The rule for GUI-synchronous verbs (inventory, spellbook, stores, level-up...: the GUI
	 * reads their result at once): in a local session (not networked, no input delay) they
	 * apply at once between ticks; in a networked one they are queued like any command and
	 * the GUI shows a prediction until EF_COMMANDS refreshes it. Applying at once is replay
	 * equivalent: the command is stamped for the coming tick, the commands already due by
	 * then are applied first, and nothing else changes the state before that tick starts.
	 */
	bool AppliesAtOnce() const noexcept { return !networked && inputDelay == 0; }
	/**
	 * Stamps cmd like Submit() and applies it now, after applying the commands due by
	 * currentTick; the recorder sees them all. Returns ApplyCommand()'s result; *value gets
	 * its result value.
	 */
	bool ApplyNow(Game& game, Command cmd, uint32_t currentTick, int* value = nullptr);
	/** Applies (in order) the commands due by currentTick now, without marking the tick as applied. */
	size_t FlushDue(Game& game, uint32_t currentTick);
	/**
	 * Stamps cmd like Submit() and hands it to the recorder as applied, without applying it:
	 * its parts were applied one by one already (a local batch, see CommandVerb::Batch).
	 */
	Command StampApplied(Command cmd, uint32_t currentTick);
	/** The sequence number the next command of seat will get. */
	uint32_t NextSequence(uint8_t seat) const;
	const std::map<uint8_t, uint32_t>& Sequences() const noexcept { return nextSequence; }
	/** Replaces the pending commands and sequence counters (loading a save); drops past ticks. */
	void Restore(std::vector<Command> cmds, const std::map<uint8_t, uint32_t>& sequences, uint32_t currentTick);

	unsigned int inputDelay = 0;
	uint8_t localSeat = 0;
	/** Sees every command as it is applied (record → replay). */
	Recorder recorder;
	/** A lockstep/networked session: GUI-synchronous verbs are queued too (AppliesAtOnce()). */
	bool networked = false;
	/**
	 * The seat with full authority (console, cheats, debug GUI, any script action). Commands
	 * of other seats are checked by CheckPeerCommand() when applied, on every machine alike.
	 */
	uint8_t hostSeat = 0;
	/** The session's own seat (a server's commands: the auto-unpause, a leaving seat's party). */
	static constexpr uint8_t SessionSeat = 255;
	/**
	 * Party members answer only to the seat they are assigned to (Game::SeatOf): peers'
	 * commands naming another seat's are refused (CheckPeerCommand). Set by a session server
	 * (fork/VALHALLA.md); off for lockstep play and single player, where every seat commands
	 * the whole party.
	 */
	bool seatOwnership = false;
	/**
	 * The player seats in the session now, a bit per seat (a client's mirror: from its views,
	 * for the GUI's party control); 0 outside a multi-seat session. Presentation only.
	 */
	uint16_t sessionSeats = 0;
	/** This machine's seat in that session (a client's: its views'). Presentation only. */
	uint8_t sessionSeat = 0;

private:
	std::vector<Command> pending; // sorted by AppliesBefore
	std::map<uint8_t, uint32_t> nextSequence;
	uint32_t appliedUpTo = 0; // ticks below this have been applied
	bool appliedAny = false;
};

/**
 * Applies one command to game now; false if it did nothing (stale actors, bad arguments, or
 * refused by CheckPeerCommand() for a non-host seat). value, if given, gets the verb's result
 * (ASI_* codes for items, LearnSpell's LSR_* code, whether resting started a cutscene...).
 */
GEM_EXPORT bool ApplyCommand(Game& game, const Command& cmd, int* value = nullptr);

/**
 * What a command would return if applied now, without changing anything: the GUI's answer in
 * a networked session, where GUI-synchronous verbs are queued (see CommandQueue::AppliesAtOnce).
 * It runs the same checks as applying where they are cheap (spellbook, hand, slots).
 */
GEM_EXPORT int PredictCommand(const Game& game, const Command& cmd);


/**
 * Peer safety (S3): whether a command of a non-host seat may be applied. Action commands must
 * name an allowlisted script action (the ones the GUI generates) with valid arguments: objects
 * that exist in the actor's area, points inside it, spells the actor has, inventory slots that
 * hold an item; host-only verbs are refused, SetVariable only takes allowlisted names, Batch
 * only allowlisted sub-commands. Deterministic (no local state), so every machine decides
 * alike. reason, if given, says why a command is refused.
 */
GEM_EXPORT bool CheckPeerCommand(const Game& game, const Command& cmd, std::string* reason = nullptr);
/**
 * The checks of the commands a session's server runs between ticks (SaveGame .. StartGame, CharacterAsset) that
 * need no game (a session's start menu has none): their fields and who may send them. True for
 * every other verb. CheckPeerCommand() runs it for these verbs.
 */
GEM_EXPORT bool CheckSessionCommand(const Command& cmd, std::string* reason = nullptr);
/** Whether verb is one of the session's own (SaveGame, LoadGame, NewGame .. StartGame, CharacterAsset). */
GEM_EXPORT bool IsSessionVerb(CommandVerb verb);
/** The script action names a non-host seat may send in an Action command. */
GEM_EXPORT bool IsPeerAllowedAction(const std::string& actionName) noexcept;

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
