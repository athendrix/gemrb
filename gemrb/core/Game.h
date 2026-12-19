// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

/**
 * @file Game.h
 * Declares Game class, object representing current game state.
 * @author The GemRB Project
 */


#ifndef GAME_H
#define GAME_H

#include "exports.h"
#include "ie_types.h"
#include "versions.h"

#include "Callback.h"
#include "Combat5e.h"
#include "Command.h"
#include "RNG.h"
#include "Rules5e.h"
#include "TurnBased5e.h"

#include "Scriptable/Scriptable.h"

#include <array>
#include <atomic>
#include <map>
#include <vector>

namespace GemRB {

class Actor;
class CREItem;
class Map;
class Particles;
enum BlitFlags : uint32_t;

//the size of the bestiary register
#define BESTIARY_SIZE 260

//ShareXP flags
#define SX_DIVIDE 1 //divide XP among team members
#define SX_CR     2 //use challenge rating resolution
#define SX_COMBAT 4 //combat xp, adjusted by difficulty

//joinparty flags
#define JP_JOIN     1 //refresh join time
#define JP_INITPOS  2 //init startpos
#define JP_SELECT   4 //select the actor after joining
#define JP_OVERRIDE 8 // replace actor, if any

enum class ProtagonistMode {
	No, // no death checks
	Yes, // if protagonist dies, game over
	Team, // if team dies, game over
};

// Flags bits for SelectActor()
// !!! Keep these synchronized with GUIDefines.py !!!
#define SELECT_NORMAL  0x00
#define SELECT_REPLACE 0x01 // when selecting actor, deselect all others
#define SELECT_QUIET   0x02 // do not run handler when changing selection

// Flags bits for EveryoneNearPoint()
enum ENP {
	CanMove = 1, // also check if the PC can move
	OnlySelect = 2, // check only selected PC
	Familars = 4, // also check familiars
};

// GUI Control Status flags (saved in game)
#define CS_PARTY_AI       1 //enable party AI
#define CS_MEDIUM         2 //medium dialog
#define CS_LARGE          6 //large dialog, both bits set
#define CS_DIALOGSIZEMASK 6
#define CS_DIALOG         8 //dialog is running
#define CS_HIDEGUI        16 //hide all gui
#define CS_ACTION         32 //hide action pane
#define CS_PORTRAIT       64 //hide portrait pane

//Weather bits
#define WB_NORMAL     0
#define WB_RAIN       1
#define WB_SNOW       2
#define WB_FOG        3
#define WB_TYPEMASK   3
#define WB_LIGHTRAIN  4
#define WB_MEDIUMRAIN 8
#define WB_HEAVYRAIN  12
#define WB_RAINMASK   12
#define WB_LIGHTWIND  0x10
#define WB_MEDWIND    0x20
#define WB_STRONGWING 0x30
#define WB_WINDMASK   0x30

#define WB_RARELIGHTNING  0x40
#define WB_MEDLIGHTNING   0x80
#define WB_HEAVYLIGHTNING 0xc0
#define WB_LIGHTNINGMASK  0xc0
#define WB_INCREASESTORM  0x100
#define WB_HASWEATHER     0x200

// Rest flags
enum RestChecks {
	NoCheck = 0,
	Area = 1, // is it allowed at all?
	Scattered = 2, // is the party together?
	InControl = 4, // are pcs controllable?
	Enemies = 8,
	NoRepeats = 16 // disable Rest until healed
};

enum class JournalSection : uint8_t {
	Main,
	Unsolved,
	Solved,
	User,
	UserBit
};

/**
 * @struct GAMJournalEntry
 * Single entry in a journal
 */

struct GAMJournalEntry {
	ieStrRef Text;
	ieDword GameTime; // in game time seconds
	ieByte Chapter;
	ieByte unknown09;
	ieByte Section;
	ieByte Group; // this is a GemRB extension
};

// Saved location of party member.
struct GAMLocationEntry {
	ResRef AreaResRef;
	Point Pos;
};

//pst maze data structures (TODO: create a separate class?)
struct maze_entry {
	ieDword me_override;
	ieDword accessible;
	ieDword valid;
	ieDword trapped;
	ieDword traptype;
	ieWord walls;
	ieDword visited;
};

struct maze_header {
	ieDword maze_sizex, maze_sizey;
	ieDword pos1x, pos1y; //nordom's position
	ieDword pos2x, pos2y; //main hall position
	ieDword pos3x, pos3y; //foyer entrance
	ieDword pos4x, pos4y; //unknown
	ieDword trapcount; //based on map size
	ieDword initialized; //set to 1
	ieDword unknown2c; //unknown
	ieDword unknown30; //unknown
};

#define MAZE_ENTRY_SIZE          sizeof(maze_entry)
#define MAZE_HEADER_SIZE         sizeof(maze_header)
#define MAZE_MAX_DIM             8
#define MAZE_ENTRY_COUNT         (MAZE_MAX_DIM * MAZE_MAX_DIM)
#define MAZE_DATA_SIZE           (MAZE_ENTRY_COUNT * MAZE_ENTRY_SIZE + MAZE_HEADER_SIZE)
#define MAZE_DATA_SIZE_HARDCODED 1720

//maze header indices
#define MH_POS1X     0
#define MH_POS1Y     1
#define MH_POS2X     2
#define MH_POS2Y     3
#define MH_POS3X     4
#define MH_POS3Y     5
#define MH_POS4X     6
#define MH_POS4Y     7
#define MH_TRAPCOUNT 8
#define MH_INITED    9
#define MH_UNKNOWN2C 10
#define MH_UNKNOWN30 11

//maze entry indices
#define ME_OVERRIDE   0
#define ME_VALID      1
#define ME_ACCESSIBLE 2
#define ME_TRAP       3
#define ME_WALLS      4
#define ME_VISITED    5

//ME_WALL bitfields
#define WALL_SOUTH 1
#define WALL_NORTH 2
#define WALL_EAST  4
#define WALL_WEST  8

#define MAX_CRLEVEL 32

// expansion types
constexpr unsigned int GAME_TOB = 5;

using CRRow = int[MAX_CRLEVEL];

/**
 * @class Game
 * Object representing current game state, mostly party.
 */

class GEM_EXPORT Game : public Scriptable {
public:
	using kaputz_t = ieVarsMap;

	/**
	 * The game options the rules read (fork/ARCHITECTURE.md, S2). They are game state, so every
	 * peer of a game plays by the same ones: copied from the config when the game is created and
	 * whenever the options change (UpdateActorConfig(), as GemRB.SetVar calls it).
	 */
	struct RuleOptions {
		ieDword difficultyLevel = 0; // "Difficulty Level": the slider, 0-based
		bool nightmareMode = false; // "Nightmare Mode"
		bool storyMode = false; // "Story Mode"
		ieDword healPartyOnRest = 0; // "Heal Party on Rest": rest until healed
		bool suppressExtraDifficultyDamage = false; // "Suppress Extra Difficulty Damage"
		bool preferSneakAttack = false; // "3E Thief Sneak Attack"
		bool critHitShake = true; // "Critical Hit Screen Shake": a shake holds the scripts
		bool gore = false; // "Gore": chunked deaths
		ieDword detailLevel = 0; // "Detail Level": PST spawn.ini creature detail
		ieDword boredTimeout = 3000; // "Bored Timeout": bored one-liners are triggers
		bool weather = true; // "Weather": rain and snow start (the Weather trigger sees them)

		static RuleOptions FromConfig();
	};

	Game(void);
	~Game(void) override;

private:
	uint32_t textScreenSerial = 0; // text screens started so far (fork/CLIENT.md §8a)
	bool textScreenOpen = false;

	std::vector<Actor*> PCs;
	std::vector<Actor*> NPCs;
	std::vector<Map*> Maps;
	std::vector<std::unique_ptr<GAMJournalEntry>> Journals;
	std::vector<std::unique_ptr<GAMLocationEntry>> savedpositions;
	std::vector<std::unique_ptr<GAMLocationEntry>> planepositions;
	std::vector<ResRef> mastarea;
	std::vector<std::vector<ResRef>> npclevels;
	CRRow* crtable = nullptr;
	ResRef restmovies[8];
	ResRef daymovies[8];
	ResRef nightmovies[8];
	int MapIndex = -1;
	ResRef Familiars[9];
	Actor* timestopper = nullptr;
	ieDword timestopEnd = 0;
	// the simulation RNG (RAND and friends draw from it while this is the newest Game);
	// fixed seed in deterministic mode; its state is saved in the save folder's gemrbsim.dat (core/SimulationSave.h)
	RNG simRNG;
	// simulation-side pause and cutscene state (fork/ARCHITECTURE.md, S2); GameControl
	// forwards its DF_FREEZE_SCRIPTS and ScreenFlags::Cutscene here. A new game starts paused,
	// like a fresh GameControl did.
	bool paused = true;
	bool cutscene = false;
	// resting until healed: AdvanceTime() skips the hourly work
	bool restingUntilHealed = false;
	// player commands waiting for their tick (fork/ARCHITECTURE.md, S3)
	CommandQueue commands;
	// the item each seat holds between picking it up and dropping it (S3): in nobody's
	// inventory, owned here; the GUI's dragged item shows the local seat's
	std::map<uint8_t, CREItem*> heldItems;

public:
	/**
	 * A spell sequencer or contingency an effect offered to a party member (the GUI's
	 * sequencer window, fork/CLIENT.md §10): the spell that created it, the highest spell
	 * level it takes, and the count | target << 16 (target 2: a sequencer). The ApplyEffect
	 * command that stores it consumes the offer; a peer cannot store one without it.
	 */
	struct SequencerOffer {
		ResRef source;
		ieDword level = 0;
		ieDword param2 = 0;
	};
	/** The bag of holding a seat has open as a store (CommandVerb::Bag). */
	struct OpenBag {
		ieDword owner = 0; // the party member carrying it
		ResRef store; // the bag item, whose store holds the contents
		bool inventory = false; // the inventory's bag window (the current store), else beside a store
	};

private:
	std::map<ieDword, SequencerOffer> sequencerOffers; // by actor global ID
	std::map<uint8_t, OpenBag> openBags; // by seat
	// the player's own journal notes (CommandVerb::JournalEntry): strref (PlayerNoteBase + n) -> UTF-8
	std::map<ieDword, std::string> playerNotes;
	// which player seat commands a party member (CommandVerb::AssignSeat): global ID -> seat;
	// party members without an entry are the host's (single player: all of them)
	std::map<ieDword, uint8_t> seatAssignments;
	// what the players' seats may do (CommandVerb::SetPermissions): seat -> SeatPermission bits; only the
	// seats whose permissions differ from SeatPermission::Default (none: every seat has the defaults)
	std::map<uint8_t, uint8_t> seatPermissions;

public:
	std::vector<Actor*> selected;
	GAMVersion version = GAMVersion::GemRB;
	kaputz_t kaputz;
	std::array<ieByte, BESTIARY_SIZE> beasts;
	ieByte* mazedata = nullptr; //only in PST
	ieDword CombatCounter = 0;
	ieDword StateOverrideFlag = 0;
	ieDword StateOverrideTime = 0;
	ieDword BanterBlockFlag = 0;
	ieDword BanterBlockTime = 0;
	int nextBored = 0;

	/** Index of PC selected in non-walking environment (shops, inventory...) */
	int SelectedSingle = 1;
	/** 0 if the protagonist's death doesn't cause game over */
	/** 1 if the protagonist's death causes game over */
	/** 2 if no check is needed (pst) */
	ProtagonistMode protagonist = ProtagonistMode::Yes;
	/** if party size exceeds this amount, a callback will be called */
	size_t partysize = 6;
	std::atomic_uint32_t GameTime { 0 };
	ieDword RealTime = 0;
	ieWord WhichFormation = 0; // 0-4 index into Formations, not an actual formation!
	ieWord Formations[5] {};
	ieDword PartyGold = 0;
	ieWord NPCAreaViewed = 0;
	ieWord WeatherBits = 0;
	ieDword CurrentLink = 0; //named currentLink in original engine (set to -1)
	ieDword Reputation = 0;
	ieDword ControlStatus = 0; // used in bg2, iwd (where you can switch panes off)
	ieDword Expansion = 0; // mostly used by BG2. IWD games set it to 3 on newgame
	ieDword zoomLevel = 100; // ee-style zoom, 0 or 100: default zoom level, >100: zoomed out, <100: zoomed in
	ResRef AnotherArea;
	ResRef CurrentArea;
	ResRef WorldMapArea;
	ResRef LastMasterArea; // last party-visited master area
	ResRef LoadMos;
	ResRef TextScreen;

	// EE-only stuff that we don't really need yet
	ResRef RandomEncounterArea;
	ResRef CurrentWorldMap;
	ResRef CurrentCampaign; // eg. "SOD"
	ieDword FamiliarOwner = 0; // IWDEE: which player has the familiar? InParty - 1
	FixedSizeString<20> RandomEncounterEntry;

	RuleOptions ruleOptions;
	// optional 5e rules, from game data (core/Rules5e.h, fork/5e/README.md)
	FifthEditionRules rules5e;
	// the host's 5e game options (rules-spec 7b): game state, hashed and saved (chunk C5EG); their
	// defaults are 5erules.2da's. Change them with SetHostOptions5e, which applies them to rules5e.
	FifthEditionRules::HostOptions options5e;
	// 5e reactions waiting for their player's answer (core/Combat5e.h), and the next prompt's ID
	std::vector<ReactionPrompt5e> reactionPrompts5e;
	uint32_t nextReactionPrompt5e = 1;
	// the 5e turn-based fight (core/TurnBased5e.h): default outside one; hashed and saved (chunk TBST)
	TurnBasedState5e turnBased5e;
	/** The clock attacks are timed by: GameTime, or in a turn-based fight the turn clock (world time stands still). */
	ieDword ActionTime() const;
	void SetHostOptions5e(const FifthEditionRules::HostOptions& options);

	std::unique_ptr<Particles> weather;
	int eventTimer = 0;
	EventHandler eventHandler = nullptr;
	bool hasInfra = false;
	bool familiarBlock = false;
	bool PartyAttack = false;
	bool HOFMode = false;

public:
	/** Returns the PC's slot count for partyID */
	int FindPlayer(unsigned int partyID) const;
	/** Returns actor by slot */
	Actor* GetPC(size_t slot, bool onlyAlive) const;
	/** Finds an actor in party by party ID, returns Actor, if not there, returns NULL*/
	Actor* FindPC(unsigned int partyID) const;
	Actor* FindNPC(unsigned int partyID) const;
	/** Finds a global actor by global ID */
	Actor* GetGlobalActorByGlobalID(ieDword globalID) const;
	/** Finds an actor in party, returns slot, if not there, returns -1*/
	int InParty(const Actor* pc) const;
	/** Finds an actor in store, returns slot, if not there, returns -1*/
	int InStore(const Actor* pc) const;
	/** Finds an actor in party by scripting name*/
	Actor* FindPC(const ieVariable& deathVar) const;
	/** Finds an actor in store by scripting name*/
	Actor* FindNPC(const ieVariable& deathVar) const;
	/** Sets the area and position of the actor to the starting position */
	void InitActorPos(Actor* actor) const;
	/** Joins party */
	int JoinParty(Actor* pc, int join = JP_JOIN);
	/** Return current party size */
	int GetPartySize(bool onlyAlive) const;
	/** Returns the npcs count */
	int GetNPCCount() const { return (int) NPCs.size(); }
	/** Sends the hotkey trigger to all selected pcs */
	void SendHotKey(unsigned long key) const;
	/** Select PC for non-walking environment (shops, inventory, ...) */
	bool SelectPCSingle(int index);
	/** Get index of selected PC for non-walking env (shops, inventory, ...) */
	int GetSelectedPCSingle() const;
	Actor* GetSelectedPCSingle(bool onlyAlive) const;
	/** (De)selects actor. */
	bool SelectActor(Actor* actor, bool select, unsigned flags);

	/** Return current party level count for xp calculations */
	int GetTotalPartyLevel(bool onlyAlive) const;
	/** Reassigns inparty numbers, call it after party creation */
	void ConsolidateParty() const;
	/** Removes actor from party (if in there) */
	int LeaveParty(Actor* pc, bool returnCriticalItems = true);
	/** Returns slot*/
	int DelPC(unsigned int slot, bool autoFree = false);
	int DelNPC(unsigned int slot, bool autoFree = false);
	/** The client's mirror (fork/CLIENT.md §6): replacement takes pc's party slot and selection; false if pc is not in the party. */
	bool ReplacePC(Actor* pc, Actor* replacement);
	/** The client's mirror: the journal as the server's detail has it. */
	void SetJournal(std::vector<std::unique_ptr<GAMJournalEntry>> entries) { Journals = std::move(entries); }
	/** Returns map in index */
	Map* GetMap(unsigned int index) const;
	/** Returns a map from area name, loads it if needed
	 * use it for the biggest safety, change = true will change the current map */
	Map* GetMap(const ResRef& areaName, bool change);
	/**
	 * Makes pc's area the current map, loading it if needed; without pc, reloads the current
	 * one (keeping LastMasterArea, which only party travel updates). The simulation part of
	 * GameControl::ChangeMap() and Interface::FollowParty().
	 */
	Map* ChangeArea(const Actor* pc);
	/** Returns slot of the map if found */
	int FindMap(const ResRef& resRef) const;
	int AddMap(Map* map);
	/** Determine if area is master area*/
	bool MasterArea(const ResRef& area) const;
	/** Dynamically adding an area to master areas*/
	void SetMasterArea(const ResRef& area);
	/** place persistent actors in the fresly loaded area*/
	void PlacePersistents(Map* map, const ResRef& resRef);
	/** Returns slot of the map, if it was already loaded,
	 * don't load it again, set changepf == true,
	 * if you want to change the pathfinder too. */
	int LoadMap(const ResRef& resRef, bool loadScreen);
	int DelMap(unsigned int index, int forced = 0);
	int AddNPC(Actor* npc);
	Actor* GetNPC(unsigned int Index) const;
	void SwapPCs(unsigned int pc1, unsigned int pc2) const;
	bool IsDay(int hour = -1) const;
	/** checks if the actor should be replaced via npclevel.2da and then does it */
	bool CheckForReplacementActor(size_t i);

	//journal entries
	/** Deletes one or all journal entries if strref is -1 */
	void DeleteJournalEntry(ieStrRef strRef);
	/** Delete entries of the same group */
	void DeleteJournalGroup(ieByte group);
	/** Adds a journal entry from dialog data.
	 * Time and chapter are calculated on the fly
	 * Returns false if the entry already exists */
	bool AddJournalEntry(ieStrRef strRef, JournalSection section, ieByte group, ieStrRef feedback = ieStrRef::INVALID);
	/** Adds a journal entry while loading the .gam structure */
	void AddJournalEntry(std::unique_ptr<GAMJournalEntry> entry);
	unsigned int GetJournalCount() const;
	GAMJournalEntry* FindJournalEntry(ieStrRef strRef) const;
	GAMJournalEntry* GetJournalEntry(unsigned int index) const;

	//saved locations
	unsigned int GetSavedLocationCount() const;
	void ClearSavedLocations();
	GAMLocationEntry* GetSavedLocationEntry(unsigned int index);

	//plane locations
	unsigned int GetPlaneLocationCount() const;
	void ClearPlaneLocations();
	GAMLocationEntry* GetPlaneLocationEntry(unsigned int index);

	const ResRef& GetFamiliar(size_t index) const;
	void SetFamiliar(const ResRef& familiar, size_t index);

	bool IsBeastKnown(unsigned int index) const
	{
		if (index >= BESTIARY_SIZE) {
			return false;
		}
		return beasts[index] != 0;
	}
	void SetBeastKnown(unsigned int index)
	{
		if (index >= BESTIARY_SIZE) {
			return;
		}
		beasts[index] = 1;
	}
	ieWord GetFormation() const
	{
		if (WhichFormation > 4) {
			return 0;
		}
		return Formations[WhichFormation];
	}

	/** converts challenge rating to xp */
	int GetXPFromCR(int cr) const;
	/** shares XP among all party members */
	void ShareXP(int XP, int flags) const;
	/** returns true if we should start the party overflow window */
	bool PartyOverflow() const;
	/** returns true if any pc is attacker or being attacked */
	bool AnyPCInCombat() const;
	/** returns true if the party death condition is true */
	bool EveryoneDead() const;
	/** returns true if no one moves */
	bool EveryoneStopped() const;
	bool EveryoneNearPoint(const Map* map, const Point& p, int flags) const;
	/** a party member just died now */
	void PartyMemberDied(const Actor*) const;
	/** Increments chapter variable and refreshes kill stats */
	void IncrementChapter();
	/**
	 * Asks the GUI for its text screen (TextScreen, the chapter's), which the player closes;
	 * a session server's clients are told with a presentation event (fork/CLIENT.md §8a).
	 * Pauses the game and opens text screen serial TextScreenSerial(): the first
	 * DismissTextScreen naming it (or any unpause) closes it and lifts the pause, once.
	 */
	void StartTextScreen();
	/** The open text screen's serial, 0 when none is open. */
	uint32_t OpenTextScreen() const noexcept { return textScreenOpen ? textScreenSerial : 0; }
	/** The serial of the latest text screen (0: none yet). */
	uint32_t TextScreenSerial() const noexcept { return textScreenSerial; }
	/** Closes text screen serial if it is the open one (and lifts the pause); false otherwise. */
	bool DismissTextScreen(uint32_t serial);
	/** An unpause closes the open text screen (a later dismissal then lifts no other pause). */
	void CloseTextScreen() noexcept { textScreenOpen = false; }
	/** Restores the text screen state (SimulationSave). */
	void SetTextScreenState(uint32_t serial, bool open) noexcept
	{
		textScreenSerial = serial;
		textScreenOpen = open && serial;
	}
	/** Sets party reputation */
	void SetReputation(ieDword r, ieDword min = 10);
	/** Sets the gamescreen control status (pane states, dialog textarea size) */
	bool SetControlStatus(unsigned int value, BitOp operation);
	/** Sets party size (1-32000) */
	void SetPartySize(int value);
	/** Sets a guiscript function to happen after x AI cycles have elapsed */
	void SetTimedEvent(EventHandler func, int count);
	/** Sets protagonist mode to 0-none,1-protagonist,2-team */
	void SetProtagonistMode(ProtagonistMode value);
	void StartRainOrSnow(bool conditional, ieWord weather);
	size_t GetLoadedMapCount() const { return Maps.size(); }
	RNG& GetSimRNG() noexcept { return simRNG; }
	const RNG& GetSimRNG() const noexcept { return simRNG; }
	/** Adds or removes gold */
	void AddGold(int add);
	/** Adds ticks to game time */
	void AdvanceTime(ieDword add, bool fatigue = true);
	/** Converts item expiration delays that were still relative when the party was read */
	void ResolveItemExpiry() const;
	/** Runs the script engine on the global script and the area scripts
	areas run scripts on door, infopoint, container, actors too */
	void UpdateScripts();
	/**
	 * Advances the simulation by exactly one tick (fork/ARCHITECTURE.md, S2): the fade and
	 * shake counters, then, unless paused, the visual effects of every loaded map, and,
	 * unless also held by a fade or shake, fog, effects and projectiles of every loaded map,
	 * game time, banter and comments, and every script and actor. Nothing in it depends on
	 * the wall clock or on drawing. Returns whether the scripts ran.
	 */
	bool SimulationTick();
	/**
	 * Queues a player command for the next tick (plus the queue's input delay); it is applied
	 * at the start of that Game::SimulationTick(). The tick a command applies on is the value
	 * of RealTime when that tick starts.
	 */
	const Command& SubmitCommand(Command cmd) { return commands.Submit(std::move(cmd), RealTime); }
	/**
	 * Runs a GUI-synchronous player command (inventory, spellbook, store, level-up): applied
	 * at once in a local session, queued in a networked one (CommandQueue::AppliesAtOnce());
	 * returns the result value, a prediction (PredictCommand) when queued.
	 */
	int RunCommand(Command cmd);
	/** The item seat holds (picked up, not yet dropped), or nullptr. */
	CREItem* GetHeldItem(uint8_t seat) const;
	/** Seat now holds item (owned by the game; nullptr: holds nothing, the item is not deleted). */
	void SetHeldItem(uint8_t seat, CREItem* item);
	const std::map<uint8_t, CREItem*>& GetHeldItems() const noexcept { return heldItems; }
	void OfferSequencer(ieDword actor, SequencerOffer offer) { sequencerOffers[actor] = std::move(offer); }
	const SequencerOffer* GetSequencerOffer(ieDword actor) const;
	void ClearSequencerOffer(ieDword actor) { sequencerOffers.erase(actor); }
	const std::map<ieDword, SequencerOffer>& GetSequencerOffers() const noexcept { return sequencerOffers; }
	const OpenBag* GetOpenBag(uint8_t seat) const;
	void SetOpenBag(uint8_t seat, const OpenBag* bag);
	const std::map<uint8_t, OpenBag>& GetOpenBags() const noexcept { return openBags; }
	/** Player notes use strrefs from here on, so the TLK and its override never hold them. */
	static constexpr ieDword PlayerNoteBase = 0x00E00000;
	static constexpr ieDword PlayerNoteRange = 0x100000;
	static constexpr size_t MaxPlayerNotes = 1024;
	static constexpr size_t MaxPlayerNoteBytes = 128 * 1024; // all notes together (one detail carries them)
	/** 1 to MaxJournalNote bytes of valid UTF-8 (no overlongs, no surrogates), no controls but tab and newline. */
	static bool ValidPlayerNote(const std::string& text);
	/** Adds a player note (UTF-8) and returns its strref; INVALID when invalid or there are too many. */
	ieStrRef AddPlayerNote(std::string text);
	/** Forgets strref's note (its journal entry was deleted); all of them for ieStrRef(-1). */
	void DeletePlayerNote(ieStrRef strref);
	/** The note of strref, or nullptr. */
	const std::string* GetPlayerNote(ieStrRef strref) const;
	const std::map<ieDword, std::string>& GetPlayerNotes() const noexcept { return playerNotes; }
	void SetPlayerNotes(std::map<ieDword, std::string> notes) { playerNotes = std::move(notes); }
	/** The seat that commands party members nobody else was given: the session's host. */
	static constexpr uint8_t HostSeat = 0;
	/** Player seats a party member can be given to (Valhalla::MaxSeats). */
	static constexpr uint8_t MaxSeats = 16;
	/** The seat commanding party member actor (HostSeat unless assigned); HostSeat for others. */
	uint8_t SeatOf(const Actor* actor) const;
	uint8_t SeatOf(ieDword globalID) const;
	/** Party member globalID is commanded by seat from now on (HostSeat: back to the host). */
	void AssignSeat(ieDword globalID, uint8_t seat);
	/** Every party member of seat goes back to the host; returns how many. */
	size_t ReleaseSeat(uint8_t seat);
	/** The party members given to other seats than the host's, by global ID (only party members). */
	const std::map<ieDword, uint8_t>& GetSeatAssignments() const noexcept { return seatAssignments; }
	void SetSeatAssignments(std::map<ieDword, uint8_t> assignments);
	/** What seat may do (SeatPermission bits): the host's seat everything, the others the default or what the host set. */
	uint8_t SeatPermissions(uint8_t seat) const;
	/** Whether seat may do what permission (one SeatPermission bit) allows. */
	bool SeatMay(uint8_t seat, uint8_t permission) const { return (SeatPermissions(seat) & permission) == permission; }
	/** Seat's permissions become bits (within SeatPermission::All); the host's seat keeps everything. */
	void SetSeatPermissions(uint8_t seat, uint8_t bits);
	/** The seats whose permissions differ from the defaults, by seat. */
	const std::map<uint8_t, uint8_t>& GetSeatPermissions() const noexcept { return seatPermissions; }
	/** Replaces them all (a save's, the client's mirror); entries out of range or equal to the default are dropped. */
	void SetAllSeatPermissions(const std::map<uint8_t, uint8_t>& permissions);
	CommandQueue& GetCommandQueue() noexcept { return commands; }
	const CommandQueue& GetCommandQueue() const noexcept { return commands; }
	bool IsPaused() const noexcept { return paused; }
	void SetPaused(bool pause) noexcept
	{
		if (pause != paused) SimulationWriteGuard::Note("Game::SetPaused");
		paused = pause;
	}
	bool InCutscene() const noexcept { return cutscene; }
	void SetCutscene(bool active) noexcept { cutscene = active; }
	bool IsRestingUntilHealed() const noexcept { return restingUntilHealed; }
	void SetRestingUntilHealed(bool resting) noexcept { restingUntilHealed = resting; }
	/** checks if resting is possible */
	bool CanPartyRest(RestChecks checks, ieStrRef* err = nullptr) const;
	/** runs area functionality, sets partyrested trigger */
	bool RestParty(RestChecks checks, int dream, int hp);
	/** timestop effect initiated by actor */
	void TimeStop(Actor* actor, ieDword end);
	/** check if the passed actor is a victim of timestop */
	bool TimeStoppedFor(const Actor* target = nullptr) const;
	/** updates the infravision info */
	void Infravision();
	/** applies the global tint if it is needed */
	void ApplyGlobalTint(Color& tint, BlitFlags& flags) const;
	/** gets the colour which should be applied over the game area,
	may return NULL */
	const Color* GetGlobalTint() const;
	/** returns true if party has infravision */
	bool PartyHasInfravision() const { return hasInfra; }
	/** draw weather */
	void DrawWeather(const Region&, bool update);
	/** Simulation: chooses new weather for the current area when it has none. */
	void UpdateWeather();
	/** updates current area music */
	void ChangeSong(bool always = true, bool force = true) const;
	/** sets expansion mode */
	void SetExpansion(ieDword value);
	/** Dumps information about the object */
	std::string dump() const override;
	/** Finds an actor by global ID */
	Actor* GetActorByGlobalID(ieDword objectID) const;
	/** Allocates maze data */
	ieByte* AllocateMazeData();
	/** Checks if any timestop effects are active */
	bool IsTimestopActive() const;
	int RemainingTimestop() const;
	Actor* GetTimestopOwner() const { return timestopper; };
	void SetTimestopOwner(Actor* owner) { timestopper = owner; };
	/** Checks the bounty encounters (used in bg1) */
	bool RandomEncounter(ResRef& baseArea) const;
	/** Resets the area and bored comment timers of the whole party */
	void ResetPartyCommentTimes() const;
	void ReversePCs() const;
	bool OnlyNPCsSelected() const;
	void MovePCs(const ResRef& targetArea, const Point& targetPoint, int orientation) const;
	void MoveFamiliars(const ResRef& targetArea, const Point& targetPoint, int orientation) const;
	bool IsTargeted(ieDword gid) const;
	// GLOBAL is just the LOCALS of the Game Scriptable, but we want to avoid any confusion
	ieDword GetGlobal(const ieVariable& key, ieDword fallback) const { return GetLocal(key, fallback); };
	bool CheckPartyBanter() const;
	void CheckBored();
	void CheckAreaComment();

private:
	/** reads the challenge rating table */
	void LoadCRTable();
	ResRef* GetDream(Map* area);
	bool RestPartyInternal(RestChecks checks, int hp, int& hours);
	bool CastOnRest() const;
	void PlayerDream() const;
	void TextDream();
};

}

#endif // ! GAME_H
