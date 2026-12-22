// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The Valhalla session server around the headless simulation (fork/VALHALLA.md): player
// commands in, per-seat views and events out. This is the native C++ API; the wasm exports
// (ValhallaExports.cpp: valhalla_server_init / valhalla_server_tick) are a thin layer over it,
// and the tests drive it directly.
//
// Every input byte is untrusted: commands are decoded with the bounds-checked
// DeserializeCommands(), stamped with the submitting seat and the coming tick, checked for seat
// ownership of every actor they name and by CheckPeerCommand(), and only then queued. Rejected
// input is reported to the seat as an event, never applied.

#ifndef SIM_VALHALLASERVER_H
#define SIM_VALHALLASERVER_H

#include "ie_types.h"

#include "Command.h"
#include "InterfaceConfig.h"
#include "PresentationEvents.h"
#include "SessionAssets.h"
#include "SessionCharGen.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace GemRB {

class Actor;
class Game;
class Map;

namespace Valhalla {

	// --- wire format constants (fork/VALHALLA.md, "Views" and "Events") ----------------------

	constexpr uint32_t ViewMagic = 0x56425247; // "GRBV" little-endian
	constexpr uint16_t ViewVersion = 1;
	constexpr size_t ViewHeaderSize = 40;
	// version 2 (fork/CLIENT.md §4): quantised, appearance in the actor record, visual effects,
	// area animation states, fog; only what the party sees
	constexpr uint16_t ViewVersion2 = 2;
	constexpr size_t ViewHeaderSize2 = 48;
	constexpr size_t ViewAreaHeaderSize2 = 24;
	constexpr size_t ViewActorSize2 = 48;
	constexpr size_t ViewContainerSize2 = 44;
	constexpr size_t ViewProjectileSize2 = 32;
	constexpr size_t ViewVfxSize2 = 24;
	constexpr size_t ViewAnimationSize2 = 2;
	constexpr uint16_t ViewSectionFog = 1u << 0; // the camera area's fog follows the areas
	constexpr size_t ViewPartySize = 16;
	constexpr size_t ViewAreaHeaderSize = 16;
	constexpr size_t ViewActorSize = 40;
	constexpr size_t ViewDoorSize = 12;
	constexpr size_t ViewContainerSize = 24;
	constexpr size_t ViewProjectileSize = 40;

	constexpr uint8_t EventVersion = 1;
	constexpr size_t EventHeaderSize = 6; // type, version, tick
	constexpr size_t MaxEventSize = 1024; // Valhalla's event_send limit (SPEC §20.1)
	constexpr size_t MaxEventsPerTick = 256; // simulation events per tick; the rest are counted
	constexpr size_t MaxViewSize = 131072; // Valhalla's largest view_max (SPEC §4)
	constexpr size_t MinViewSize = ViewHeaderSize + 255 * ViewPartySize; // the header and a full party always fit

	// the detail channel (fork/CLIENT.md §5): party members' sheets as chunked events
	constexpr size_t DetailHeaderSize = 23; // event header + subject, version, chunk, chunks, total, kind
	constexpr size_t DetailChunkPayload = MaxEventSize - DetailHeaderSize;
	constexpr size_t MaxDetailSize = 256 * 1024;
	constexpr size_t MaxDetailChunks = 256;
	/**
	 * Ticks of a refresh round (20 s at 15 Hz): each round sends every detail again as it was last
	 * sent, a subject a tick, and that no dialogue is open. A client that has it drops it; one whose
	 * own server drifted and took the other device's state (Valhalla SPEC §20.6a: a replicated session
	 * repaired after a desync) was sent things the repaired server does not know of.
	 */
	constexpr uint32_t DetailRefreshTicks = 300;
	/** Set in a refresh's kind (DetailKind): the client drops it when it holds the same bytes. */
	constexpr uint8_t DetailRefresh = 0x80;
	constexpr size_t ModifiedStatCount = 256;

	// the save channel (fork/VALHALLA.md, "Saves"): a session client cannot read its server's
	// save layer, so the savegame folders the server writes or loads go to the seats as
	// SaveFile chunks, then a SaveReady naming the folder
	constexpr size_t SaveFileHeaderSize = EventHeaderSize + 17; // transfer, index, count, size, offset, name length
	constexpr size_t MaxSaveNameSize = 64; // a file name in a savegame folder
	constexpr size_t SaveChunkPayload = MaxEventSize - SaveFileHeaderSize - MaxSaveNameSize;
	constexpr size_t MaxSaveTransfer = 64u << 20; // bytes of one savegame folder
	constexpr size_t MaxSaveFiles = 512;
	constexpr size_t MaxSaveFolderName = 80;
	/** Save channel events per simulation tick (the rest wait for the next ticks). */
	constexpr size_t MaxSaveEventsPerTick = 256;
	/** Session saves and loads waiting for the end of one tick (the rest are refused). */
	constexpr size_t MaxSessionRequestsPerTick = 4;

	enum class SaveAction : uint8_t {
		Join = 1, // the session's game is this save now: load it and play on (the start, a load)
		Saved = 2, // a save the server wrote: list it with the others
		Assets = 3 // the players' portraits and voice sets (SessionAssets): into the cache, nothing loaded
	};

	constexpr uint8_t MaxSeats = 16;
	/** The server's own seat (the auto-unpause of a demo run); never a player's. */
	constexpr uint8_t ServerSeat = 255;
	/** CommandQueue::hostSeat when no player seat is trusted (the default). */
	constexpr uint8_t NoHostSeat = 255;
	/** Commands one seat may send in one host tick. */
	constexpr size_t MaxCommandsPerSubmit = 64;
	/**
	 * CommandRejected events per seat and simulation tick; further rejections in that tick are
	 * not reported (Submit() still counts them). With MaxEventsPerTick this keeps a tick's events below Valhalla's
	 * 1024 per call however much garbage the seats send.
	 */
	constexpr size_t MaxRejectEventsPerSeat = 16;

	enum class ViewFlag : uint8_t {
		Paused = 1u << 0,
		Cutscene = 1u << 1,
		Dialogue = 1u << 2,
		Truncated = 1u << 3 // view_max reached: records were left out
	};

	enum class ActorFlag : uint8_t {
		InParty = 1u << 0,
		Selected = 1u << 1,
		Owned = 1u << 2, // the viewing seat controls it
		Dead = 1u << 3,
		Moving = 1u << 4
	};

	enum class EventType : uint8_t {
		// from the simulation (PresentationEventType values)
		Sound = 1,
		Speech = 2,
		Text = 3,
		OverheadText = 4,
		DialogOpen = 5,
		DialogState = 6,
		DialogClose = 7,
		TextScreen = 8,
		AttackRoll = 9, // as Text, shown if the player's options say so ("Effect Text Level")
		// from the server
		AreaChange = 16, // this seat's camera area changed
		CommandRejected = 17, // input of this seat was refused
		EventsDropped = 18, // more than MaxEventsPerTick simulation events in a tick
		SequencerOffer = 19, // an effect offers a seat's party member a sequencer or contingency (EF_SEQUENCER)
		Detail = 32, // a chunk of a detail (fork/CLIENT.md §5)
		SaveFile = 33, // a chunk of a file of a savegame folder (the save channel)
		SaveReady = 34, // the savegame folder is complete: its name, the master script, what to do
		Session = 35, // the session's state: its phase, the party's seats, the saves to continue from (fork/VALHALLA.md, "A new game")
		AbilityRoll = 36, // the seat's ability roll (CommandVerb::RollAbilities), to that seat
		ImportConversion = 37, // the server's conversion of a seat's import (CommandVerb::ConvertImport), to that seat
		Permissions = 38 // what each seat may do (CommandVerb::SetPermissions), to every seat once it differs from the defaults
	};

	/** What a session does (fork/VALHALLA.md, "A new game"). */
	enum class SessionPhase : uint8_t {
		Playing = 0, // a game runs: the ticks simulate it
		Lobby = 1, // no game yet: the host picks a save to continue or a new game
		CharGen = 2 // a new game is set up, not entered: the seats create their characters
	};
	enum class SessionCampaign : uint8_t {
		None = 0, // a save's game (or none yet)
		ShadowsOfAmn = 1,
		ThroneOfBhaal = 2,
		BaldursGate = 3, // BG1: EET's BG1 campaign (campaign.2da), or a BG:EE game's own
		SiegeOfDragonspear = 4 // SoD: the campaign SOD of campaign.2da (EET, or BG:EE with the DLC merged)
	};
	/** Newest saves the Session event lists (its names fit an event). */
	constexpr size_t MaxSessionSaves = 8;
	/** Character creation requests (rolls, characters) one simulation tick runs per seat (the rest are
	 * refused), so that no seat can crowd out the others. */
	constexpr size_t MaxCharGenRequestsPerSeat = 2;
	/** Parts of a seat's portrait or voice set upload (CharacterAsset) one simulation tick takes. */
	constexpr size_t MaxUploadChunksPerSeat = 4;

	enum class DetailKind : uint8_t {
		PartyMember = 1, // CHR export, modified stats
		Game = 2, // reputation, formation, journal
		Container = 3, // the container a seat's party member opened, to that seat
		Store = 4 // the store a seat's party member is trading with, to that seat
	};

	/** Detail subjects that are not actors (server global IDs stay below these). */
	constexpr uint32_t ContainerSubjectBase = 0xFFFF0000; // + seat
	constexpr uint32_t StoreSubjectBase = 0xFFFE0000; // + seat
	constexpr uint32_t ContainerSubject(uint8_t seat) noexcept
	{
		return ContainerSubjectBase | seat;
	}
	constexpr uint32_t StoreSubject(uint8_t seat) noexcept
	{
		return StoreSubjectBase | seat;
	}
	/** A seat's bag of holding beside a store (CommandVerb::Bag): a Store detail, to that seat. */
	constexpr uint32_t BagSubjectBase = 0xFFFD0000; // + seat
	constexpr uint32_t BagSubject(uint8_t seat) noexcept
	{
		return BagSubjectBase | seat;
	}
	constexpr size_t ContainerItemSize = 20; // char[8] resref, u16 expired, u16 usages[3], u32 flags

	enum class VisualFlag : uint8_t {
		AvatarRemoved = 1u << 0,
		Hidden = 1u << 1, // invisible or otherwise not drawn
		Overhead = 1u << 2 // has overhead text showing
	};

	enum class VfxFlag : uint8_t {
		Composite = 1u << 0, // a VEF object (several cells); its own resource is the name
		Static = 1u << 1 // does not follow its owner
	};

	enum class RejectReason : uint8_t {
		Malformed = 1, // the bytes are not a command list
		TooLong = 2, // over the server's command size limit
		TooMany = 3, // more than MaxCommandsPerSubmit commands
		NotOwner = 4, // an actor is another seat's or nobody's to command
		Refused = 5, // CheckPeerCommand() refused it
		NoSeat = 6, // the seat is not in the session
		NotPermitted = 7 // the host has not allowed the seat to do it (Game::SeatPermissions)
	};

	struct ServerConfig {
		/** Engine settings (GamePath, GemRBPath, CachePath...); the headless ones are forced. */
		InterfaceConfig settings;
		uint64_t seed = 0;
		/** Player seats (Valhalla's player_count), 1..MaxSeats. */
		uint8_t seats = 2;
		/** Valhalla host ticks per simulation tick: 4 for a 60 Hz session (GemRB runs at 15 Hz). */
		unsigned int hostTicksPerSimTick = 4;
		/** Largest view (Valhalla's session.view_max). */
		size_t viewMax = 65536;
		/** Largest command list a seat may send per host tick (Valhalla's session.command_max). */
		size_t commandMax = 1024;
		/** A trusted seat that skips CheckPeerCommand() (debugging, a scripted host); none by default. */
		uint8_t hostSeat = NoHostSeat;
		/** Recruit the demo's two protagonists (the demo game starts without a party). */
		bool demoParty = true;
		/** Dismiss every pause at once, as the determinism harness does (golden hash runs). */
		bool autoUnpause = false;
		/** View format: 1 or 2 (fork/CLIENT.md §4). */
		uint8_t viewVersion = 2;
		/** Send party members' details as Detail events (fork/CLIENT.md §5). */
		bool details = true;
		/** Log what was read from the game's archives (files, reads, 64 KiB chunks) now and then. */
		bool ioStats = false;
		/**
		 * Tests (ValhallaTestSave, ValhallaTestLoad, ValhallaLogHashEvery): a named save
		 * "valhalla-test" after simulation tick testSaveAt, a load of the newest save after
		 * tick testLoadAt (0: none), the state hash logged every logHashEvery ticks (0: never).
		 */
		/**
		 * ValhallaSeats: at most this many player seats (0: Valhalla's player_count), so a game
		 * whose manifest allows 6 players deals the party out to the 2 who play. A layer sets
		 * it in server/game/valhalla.cfg (make-save-layer.sh PLAYERS=2).
		 */
		uint8_t seatLimit = 0;
		/** ValhallaLogLevel: engine messages up to this level reach the host's log (1 errors .. 5 debug). */
		uint8_t logLevel = 1;
		uint32_t testSaveAt = 0;
		uint32_t testLoadAt = 0;
		uint32_t logHashEvery = 0;
	};

	/** What Submit() did with one seat's input. */
	struct SubmitResult {
		size_t accepted = 0;
		size_t rejected = 0;
	};

	/** One outgoing event: seat -1 is every seat. */
	struct OutEvent {
		int seat = -1;
		std::vector<uint8_t> bytes;
	};

	/** A command as applied, for tests and logs. */
	struct AppliedCommand {
		uint32_t tick;
		uint8_t seat;
		uint32_t sequence;
		CommandVerb verb;
	};

	class Server final : private PresentationSink {
	public:
		Server() = default;
		~Server() override;
		Server(const Server&) = delete;
		Server& operator=(const Server&) = delete;

		/**
		 * Starts the engine headless and deterministic (what gemrb-sim's main() does): once per
		 * process. False, with error set, if the engine cannot start.
		 */
		static bool StartEngine(InterfaceConfig settings, uint64_t seed, std::string* error, bool* loadedSave = nullptr);
		/** The savegame folder and master script the last StartEngine() loaded (empty: none). */
		static const std::string& StartedSave();
		static const std::string& StartedMaster();
		/** The last StartEngine() loaded no game: the session starts in its lobby (ValhallaLoadSave menu, or auto without a save). */
		static bool StartedLobby();
		/** core->GlobalScript and the world maps from "SCRIPT,WORLDMAP[,WORLDMAP2]". */
		static bool ApplyMasterScript(const std::string& list, std::string* error);
		static void StopEngine();

		/** Loads the game (a fresh demo game) on the running engine; resets this server. */
		bool Start(const ServerConfig& config, std::string* error);
		bool Started() const noexcept { return started; }
		/** Lobby and CharGen: no game is simulated; only the session's commands are taken. */
		SessionPhase Phase() const noexcept { return phase; }
		SessionCampaign Campaign() const noexcept { return campaign; }
		/** The Session event as a seat gets it (also sent when the session's state changes). */
		std::vector<uint8_t> SessionEvent() const;
		/** Characters waiting for the protagonist (non-host seats created theirs first). */
		size_t PendingCharacters() const noexcept { return pendingCharacters.size(); }
		/** A seat's recorded ability rolls (CommandVerb::RollAbilities), oldest first. */
		const std::vector<SessionCharGen::Roll>& Rolls(uint8_t seat) const;

		/**
		 * One seat's input for this host tick: a SerializeCommands() list. Every command is
		 * stamped for the coming simulation tick and checked; refused ones are reported to the
		 * seat as CommandRejected events after the next simulation tick.
		 */
		SubmitResult Submit(uint8_t seat, const uint8_t* data, size_t length);
		/**
		 * One seat's upload message (DecodeUploadMessage), which arrived whole at this host tick
		 * (Valhalla's inbox): its parts are checked as commands and taken at the next simulation
		 * tick, in order, before that tick's commands, without the per tick limit on parts. A
		 * message that does not decode, or a part that is refused, refuses all of it.
		 */
		SubmitResult SubmitUpload(uint8_t seat, const uint8_t* data, size_t length);
		/** Reports input refused before decoding (e.g. longer than the host's buffer). */
		void Reject(uint8_t seat, size_t index, RejectReason reason, const std::string& why);

		/** One Valhalla host tick: runs a simulation tick every hostTicksPerSimTick calls (the first one included). */
		bool HostTick();
		/** One simulation tick now: queues the accepted commands, runs it, builds the outputs. */
		void SimTick();

		/** Seat's view after the last simulation tick (or after Start()). */
		const std::vector<uint8_t>& View(uint8_t seat) const;
		/** The events of the last simulation tick, in order. */
		const std::vector<OutEvent>& Events() const noexcept { return events; }
		/**
		 * The current details a seat that connects now needs (the game's, the party's, its own
		 * container, store and bag), as Detail events: details go out only when they change, so
		 * a late client would otherwise miss them (the open text screen, fork/CLIENT.md §8a).
		 */
		std::vector<std::vector<uint8_t>> DetailsForJoin(uint8_t seat) const;
		uint64_t StateHash() const noexcept { return hash; }
		uint32_t SimTicks() const noexcept { return simTicks; }
		uint64_t HostTicks() const noexcept { return hostTicks; }
		const std::vector<AppliedCommand>& LastApplied() const noexcept { return applied; }
		const ServerConfig& Config() const noexcept { return config; }
		Game* GetGame() const noexcept { return game; }

		/**
		 * The savegame folder the session's game came from (the start or the last load) and its
		 * master script; empty for a new game (the demo's).
		 */
		void SetSessionSave(const std::string& folder, const std::string& master);
		const std::string& SessionSave() const noexcept { return sessionSave; }
		/**
		 * Sends the session's savegame folder to a seat that joined (seat -1: every seat) on the
		 * save channel, so its client loads the same game. False if there is none or it cannot
		 * be read.
		 */
		bool SendSessionSave(int seat);
		/** Save channel events waiting to go out (tests). */
		size_t SaveEventsWaiting() const noexcept { return saveStream.size() - saveStreamAt; }
		/** What the saves and loads did, for the host's log (taken: cleared). */
		std::vector<std::string> TakeNotes();
		/** Saves and loads done so far (tests). */
		size_t SavesDone() const noexcept { return savesDone; }
		size_t LoadsDone() const noexcept { return loadsDone; }

		/**
		 * Party member actor is commanded by seat from now on, at once (what the host's
		 * AssignSeat command does; for tests and scripted hosts setting a session up).
		 */
		void SetOwner(const Actor* actor, uint8_t seat);
		/** The seat commanding actor: a party member's (Game::SeatOf, the host's unless assigned), -1 for others. */
		int OwnerOf(const Actor* actor) const;
		/**
		 * Seat joined or left the session (Valhalla's player_active, a link client's
		 * connection). Every seat is in it after Start(). A seat that leaves gives its party
		 * members back to the host (an AssignSeat command of the session for the coming tick);
		 * one that joins needs DetailsForJoin(), queued with the next tick's events for it
		 * (sendDetails; a transport that sends them itself passes false), and a key view,
		 * which its transport sends. Input of a seat that is not in the session is refused.
		 */
		void SetSeatActive(uint8_t seat, bool active, bool sendDetails = true);
		bool SeatActive(uint8_t seat) const;
		/** The seats in the session, a bit per seat below 16 (the views' header carries it). */
		uint16_t ActiveSeats() const;

	private:
		void Emit(const PresentationEvent& event) override;
		void OpenDialogue();
		void AnnounceSequencerOffers();
		/** The seats' permissions changed (or a load brought others): a Permissions event to every seat. */
		void AnnouncePermissions();
		/** The Permissions event: every seat's SeatPermission bits. */
		std::vector<uint8_t> PermissionsEvent() const;
		std::map<ieDword, std::tuple<ResRef, ieDword, ieDword>> announcedOffers; // the offers seats were told of
		bool CheckOwnership(const Command& cmd, uint8_t seat, std::string* why) const;
		std::vector<Map*> SeatAreas(uint8_t seat) const;
		void BuildViews();
		void BuildView(uint8_t seat, std::vector<uint8_t>& out) const;
		void BuildViewV2(uint8_t seat, std::vector<uint8_t>& out) const;
		void AddEvent(int seat, std::vector<uint8_t> bytes);
		void BuildDetails(bool all);
		void BuildSeatDetails();
		void RefreshDetails();
		void SendDetail(uint32_t subject, DetailKind kind, std::vector<uint8_t> bytes, int seat = -1);
		void RunSessionRequests(std::vector<Command>& requests);
		/** Takes a session verb into this tick's requests, or refuses it over the per tick limits. */
		struct RequestCounts {
			size_t saves = 0;
			std::array<size_t, MaxSeats + 1> chargen {}; // per seat; the last for the server's own
			std::array<size_t, MaxSeats + 1> uploads {};
		};
		void TakeSessionRequest(Command& cmd, std::vector<Command>& requests, RequestCounts& counts);
		void SessionTick();
		void StartLobby();
		void ResetSession();
		bool NewGameNow(const Command& cmd, std::string* why);
		bool StartGameNow(std::string* why);
		bool RollNow(const Command& cmd, std::string* why);
		bool ConvertNow(const Command& cmd, std::string* why);
		void SetupQueue();
		void FlushSession();
		bool CreateNow(uint8_t seat, const SessionCharGen::Description& description, std::string* why);
		bool CharacterNow(const Command& cmd, std::string* why);
		void UploadNow(const Command& cmd);
		bool InstallAssets(uint8_t seat, const SessionCharGen::Description& description, std::vector<std::string>& installed, std::string* why);
		std::vector<std::string> AssetFiles() const;
		bool StreamAssets(int seat, const std::vector<std::string>& files);
		bool StreamFiles(int seat, const std::string& name, const std::string& master, SaveAction action, const std::vector<std::string>& files,
				 std::vector<std::vector<uint8_t>>& contents, size_t total, std::string* why);
		void CreatePending();
		void SessionChanged();
		uint64_t SessionHash() const;
		void BuildLobbyView(uint8_t seat, std::vector<uint8_t>& out) const;
		bool SaveNow(const Command& cmd, std::string* folder, std::string* why);
		bool LoadNow(const std::string& folder, std::string* why);
		bool StreamFolder(int seat, const std::string& folder, const std::string& master, SaveAction action, std::string* why);
		void WriteLatestMarker(const std::string& folder) const;
		void DrainSaveStream();

		ServerConfig config;
		Game* game = nullptr;
		bool started = false;
		SessionPhase phase = SessionPhase::Playing;
		SessionCampaign campaign = SessionCampaign::None;
		bool sessionEvents = false; // a lobby or character creation happened: Session events go out
		bool sessionDirty = false;
		uint32_t sessionSerial = 0; // Session states sent so far
		std::vector<std::vector<SessionCharGen::Roll>> rolls; // per seat
		std::vector<uint32_t> rollSerial; // per seat: rolls made so far
		// per seat: the newest conversion of an import (ConvertImport), which its CreateCharacter of cnv=1 must match
		std::vector<std::unique_ptr<SessionCharGen::Conversion>> conversions;
		std::vector<uint32_t> conversionSerial; // per seat: conversions answered so far
		struct PendingCharacter {
			uint8_t seat = 0;
			SessionCharGen::Description description;
		};
		std::vector<PendingCharacter> pendingCharacters; // in the order they came
		std::vector<SessionAssets::Staging> uploads; // per seat: portraits and voice sets arriving
		uint64_t hash = 0;
		uint32_t simTicks = 0;
		uint64_t hostTicks = 0;
		std::vector<bool> active; // per seat: in the session (SetSeatActive)
		std::map<uint8_t, uint8_t> sentPermissions; // the seats' permissions the last Permissions event had (none: the defaults)
		std::vector<Command> accepted; // waiting for the next simulation tick
		std::vector<Command> uploadParts; // upload messages' parts, for the next simulation tick
		std::vector<OutEvent> pendingEvents; // rejections reported before the next tick
		std::vector<OutEvent> events; // the last tick's
		size_t simEvents = 0; // simulation events this tick
		size_t droppedEvents = 0;
		std::vector<std::vector<uint8_t>> views;
		std::vector<ResRef> cameraAreas; // per seat, for AreaChange
		std::vector<AppliedCommand> applied;
		std::vector<size_t> rejections; // per seat, this tick
		std::vector<uint32_t> lastSequence; // per seat: newest applied command's sequence + 1
		struct SentDetail {
			uint32_t version = 0;
			std::vector<uint8_t> bytes;
		};
		std::map<uint32_t, SentDetail> sentDetails; // per subject (actor ID, 0 the game)
		std::vector<ieDword> detailDirty; // actors named by commands this tick
		// who opened the current container (the last OpenContainer command) and who started
		// the current dialogue (its stores open for that seat): the container and store details
		struct Opener {
			int seat = -1;
			ieDword actor = 0;
			ieDword target = 0;
			bool pile = false; // ConsolidateLoot: the pile it makes at the actor's feet
		};
		Opener containerOpener;
		ieDword dialogueInitiator = 0;
		uint32_t detailTurn = 0; // round robin over the party
		std::string sessionSave; // the savegame folder the game came from
		std::string sessionMaster;
		std::vector<OutEvent> saveStream; // the save channel's events, oldest first
		size_t saveStreamAt = 0; // the next one to send
		uint32_t saveTransfer = 0; // numbers transfers
		size_t savesDone = 0;
		size_t loadsDone = 0;
		std::vector<std::string> notes;

	public:
		/** Detail events sent so far, and the bytes of their payloads (tests, measurements). */
		size_t DetailsSent() const noexcept { return detailsSent; }
		size_t DetailBytesSent() const noexcept { return detailBytesSent; }

	private:
		size_t detailsSent = 0;
		size_t detailBytesSent = 0;
	};

	// --- reference decoders (ValhallaDecode.cpp): bounds-checked, for clients and tests -------

	struct ViewPartyMember {
		uint32_t id = 0;
		uint8_t slot = 0;
		uint8_t owner = 255; // seat, 255 for none
		uint8_t flags = 0; // ActorFlag::Owned, Selected
		uint8_t area = 255; // index into ViewData::areas, 255 if not listed
		std::string areaName;
	};

	struct ViewActor {
		uint32_t id = 0;
		int32_t x = 0;
		int32_t y = 0;
		uint8_t orientation = 0;
		uint8_t stance = 0;
		uint16_t animation = 0;
		int32_t hp = 0;
		int32_t maxHp = 0;
		uint32_t state = 0;
		uint32_t name = 0; // short name strref
		uint8_t ea = 0;
		uint8_t partySlot = 255;
		uint8_t flags = 0; // ActorFlag
		uint32_t stanceTicks = 0;
		// version 2: appearance
		uint8_t armourLevel = 0;
		uint8_t colors[7] = {};
		uint8_t translucency = 0;
		char weaponRef[2] = {};
		char offhandRef[2] = {};
		char helmetRef[2] = {};
		uint8_t weaponType = 0;
		uint8_t visual = 0; // VisualFlag
	};

	struct ViewDoor {
		uint32_t id = 0;
		uint16_t index = 0;
		bool open = false;
		uint32_t flags = 0;
	};

	struct ViewContainer {
		uint32_t id = 0;
		uint16_t index = 0;
		uint16_t type = 0;
		int32_t x = 0;
		int32_t y = 0;
		uint32_t flags = 0;
		uint16_t items = 0;
		std::string groundItems[3]; // version 2: the first three items (a pile's ground icons)
	};

	struct ViewProjectile {
		std::string name;
		uint16_t type = 0;
		uint8_t orientation = 0;
		uint32_t caster = 0;
		uint32_t target = 0;
		int32_t x = 0;
		int32_t y = 0;
		int32_t z = 0;
		int32_t destX = 0;
		int32_t destY = 0;
		uint16_t travelTicks = 0; // version 2
		uint8_t phase = 0; // version 2: ProjectileState
	};

	struct ViewVfx {
		uint32_t owner = 0; // actor ID, 0 for the area
		std::string resource;
		int32_t x = 0;
		int32_t y = 0;
		int32_t z = 0;
		uint8_t phase = 0;
		uint8_t flags = 0; // VfxFlag
		uint16_t phaseTicks = 0;
		uint16_t delayTicks = 0;
	};

	struct ViewFog {
		uint16_t width = 0;
		uint16_t height = 0;
		std::vector<uint8_t> explored;
		std::vector<uint8_t> visible;
	};

	struct ViewArea {
		std::string name;
		std::vector<ViewActor> actors;
		std::vector<ViewDoor> doors;
		std::vector<ViewContainer> containers;
		std::vector<ViewProjectile> projectiles;
		std::vector<ViewVfx> vfx; // version 2
		std::vector<uint16_t> animations; // version 2: flags of the area's animations, in order
	};

	struct ViewData {
		uint16_t version = 0;
		uint32_t tick = 0;
		uint32_t gameTime = 0;
		uint64_t hash = 0;
		uint8_t seat = 0;
		uint8_t flags = 0; // ViewFlag
		uint32_t partyGold = 0;
		uint8_t hostTicksPerSimTick = 0;
		uint8_t seats = 0;
		uint16_t activeSeats = 0; // the seats in the session, a bit per seat (0 from older servers)
		std::vector<ViewPartyMember> party;
		std::vector<ViewArea> areas;
		// version 2
		uint16_t sections = 0;
		uint32_t lastSequence = 0; // newest applied command of this seat + 1, 0 none
		int16_t reputation = 0;
		ViewFog fog; // of areas[0], with ViewSectionFog
	};

	/** Decodes a view; false if it is malformed (any length or count out of bounds). */
	bool DecodeView(const uint8_t* data, size_t size, ViewData& view);

	struct EventData {
		EventType type = EventType::Sound;
		uint32_t tick = 0;
		// Sound, Speech, DialogOpen: resource; Text, OverheadText, DialogState: text (UTF-8)
		std::string resource;
		std::string text;
		uint32_t color = 0;
		uint32_t speaker = 0;
		uint32_t target = 0;
		int32_t x = 0;
		int32_t y = 0;
		bool spatial = false;
		uint32_t serial = 0;
		uint32_t strref = 0;
		std::vector<std::pair<int32_t, std::string>> choices;
		std::vector<uint32_t> choiceRefs; // DialogState: the choices' strrefs
		uint8_t button = 0; // DialogState: 0 none, 1 continue, 2 end
		int32_t buttonChoice = -1; // the transition the button picks
		uint32_t chapter = 0; // TextScreen: the CHAPTER global (resource: the text screen's table; serial: its serial)
		// AreaChange
		std::string fromArea;
		std::string toArea;
		// CommandRejected
		uint16_t index = 0;
		RejectReason reason = RejectReason::Malformed;
		// EventsDropped
		uint32_t dropped = 0;
		// SequencerOffer: the actor offered, the highest spell level, count | target << 16 (resource: the source spell)
		uint32_t actor = 0;
		uint32_t level = 0;
		uint32_t param2 = 0;
		// SaveFile: transfer (subject), file index (chunk) of count (chunks), file size (total),
		// offset (serial), file name (resource), the bytes (payload); SaveReady: transfer
		// (subject), action (kind), the folder (text), the master script (resource), the
		// folder's file count (chunks) and bytes (total)
		// Detail
		uint32_t subject = 0;
		uint32_t version = 0;
		uint16_t chunk = 0;
		uint16_t chunks = 0;
		uint32_t total = 0;
		uint8_t kind = 0;
		std::vector<uint8_t> payload;
		// Session: phase, campaign, host seat, party size and its largest, the seats owning party
		// members, the seats whose characters wait for the protagonist, the newest saves (serial: the state's serial)
		SessionPhase phase = SessionPhase::Playing;
		SessionCampaign campaign = SessionCampaign::None;
		uint8_t hostSeat = 0;
		uint8_t partySize = 0;
		uint8_t partyMax = 0;
		uint16_t owners = 0;
		uint16_t pendingSeats = 0;
		uint16_t convertedSeats = 0; // Session: the seats whose characters were converted (ConvertImport)
		std::vector<std::string> saves;
		// AbilityRoll: the roll's serial (serial), the scores, the exceptional strength and the total
		std::array<uint8_t, 6> scores {};
		uint8_t strExtra = 0;
		uint16_t rollTotal = 0;
		// ImportConversion: the serial (serial), 0 converted / 1 needs none / 2 refused (kind), the file's name, then
		// for a conversion its race (racetext row), kit, final scores (scores), exceptional strength (strExtra), the
		// background choice and the preview's text (text; a refusal's reason)
		std::string importName;
		std::string race;
		uint16_t kit = 0;
		std::string background;
		// Permissions: per seat (0 .. count - 1) its SeatPermission bits
		std::vector<uint8_t> permissions;
	};

	/** Decodes one event; false if it is malformed or of an unknown type. */
	bool DecodeEvent(const uint8_t* data, size_t size, EventData& event);

	/** A complete detail (all its chunks). */
	struct DetailBlob {
		uint32_t subject = 0;
		uint32_t version = 0;
		uint8_t kind = 0;
		std::vector<uint8_t> bytes;
	};

	/**
	 * Reassembles Detail events (reliable and ordered: chunks of one version arrive in order).
	 * Untrusted input: totals, chunk counts and indexes are checked, at most MaxPartials
	 * subjects are in progress, and an out-of-order chunk drops that subject's partial detail.
	 */
	class DetailAssembler {
	public:
		static constexpr size_t MaxPartials = 64;
		/** Takes one Detail event; true when it completed a detail, which is moved to done. */
		bool Add(const EventData& event, DetailBlob& done);
		size_t Partials() const noexcept { return partials.size(); }

	private:
		struct Partial {
			uint32_t version = 0;
			uint16_t next = 0;
			uint16_t chunks = 0;
			uint32_t total = 0;
			uint8_t kind = 0;
			std::vector<uint8_t> bytes;
		};
		std::map<uint32_t, Partial> partials;
	};

	/** A party member's detail (DetailKind::PartyMember). */
	// the most 5e reaction settings an actor detail carries, and reaction prompts the game detail carries
	constexpr size_t MaxReactionSettings = 64;
	constexpr size_t MaxReactionPrompts = 64;
	// the most combatants of a turn-based fight a game detail carries
	constexpr size_t MaxTurnCombatants = 256;
	// the most 5e pools (class features, and a free-prepared book's spent slots: *SLOTW1..9, *SLOTP1..7) an actor detail carries
	constexpr size_t MaxPools5e = 48;

	struct ActorDetail {
		std::vector<uint8_t> chr; // a CHR file (CHR header + CRE)
		std::vector<uint32_t> modified; // ModifiedStatCount stats
		// the 5e reaction settings that differ from the defaults (ActorCombat5e::reactionSettings):
		// reaction key → setting; an optional trailing section
		std::map<std::string, uint8_t> reactionSettings;
		// the 5e class feature state (ActorCombat5e::metamagic, poolsUsed): an optional section after the
		// settings (whose count is then 0 when there are none)
		uint8_t metamagic = 0;
		std::map<std::string, uint8_t> poolsUsed;
	};
	bool DecodeActorDetail(const std::vector<uint8_t>& bytes, ActorDetail& out);

	struct JournalDetail {
		uint32_t strref = 0;
		uint32_t gameTime = 0;
		uint8_t chapter = 0;
		uint8_t section = 0;
		uint8_t group = 0;
	};
	/** The game's detail (DetailKind::Game). */
	struct GameDetail {
		int32_t reputation = 0;
		uint8_t formation = 0;
		std::vector<JournalDetail> journal;
		// the player's journal notes (CommandVerb::JournalEntry): strref → UTF-8 text; an
		// optional trailing section, sent only when there are notes
		std::map<uint32_t, std::string> notes;
		// the open text screen (an optional trailing section, only while one is open): its
		// serial (0: none), the CHAPTER global, the table resource (empty: the chapter's)
		uint32_t textScreen = 0;
		uint32_t textScreenChapter = 0;
		std::string textScreenResource;
		// the 5e reaction questions waiting for an answer (Game::reactionPrompts5e), an optional
		// trailing section after the text screen (whose serial is then 0 when none is open)
		struct ReactionPrompt {
			uint32_t id = 0;
			uint32_t actor = 0;
			uint32_t source = 0;
			uint32_t tick = 0;
			std::string reaction;
		};
		std::vector<ReactionPrompt> reactionPrompts;
		// the 5e turn-based fight (Game::turnBased5e), an optional trailing section after the prompts
		// (whose count is then 0 when none are open); active false without it
		struct TurnBased {
			bool active = false;
			bool suspended = false;
			uint32_t round = 0;
			uint32_t roundBase = 0;
			uint32_t turnSerial = 0;
			uint32_t turnStart = 0;
			uint8_t flags = 0;
			uint32_t moved = 0;
			uint32_t moveBudget = 0;
			uint16_t current = 0;
			struct Combatant {
				uint32_t id = 0;
				int32_t initiative = 0;
				uint8_t dex = 0;
			};
			std::vector<Combatant> order;
		};
		TurnBased turnBased;
	};
	bool DecodeGameDetail(const std::vector<uint8_t>& bytes, GameDetail& out);

	struct ContainerItemDetail {
		std::string resref;
		uint16_t expired = 0;
		uint16_t usages[3] = {};
		uint32_t flags = 0;
	};
	/** The container a seat has open (DetailKind::Container); container 0: none. */
	struct ContainerDetail {
		uint32_t opener = 0;
		uint32_t container = 0;
		uint16_t index = 0xFFFF; // in its area's container list
		std::string area;
		uint16_t type = 0;
		uint32_t flags = 0;
		std::vector<ContainerItemDetail> items;
	};
	bool DecodeContainerDetail(const std::vector<uint8_t>& bytes, ContainerDetail& out);

	/** The store a seat trades with (DetailKind::Store); an empty name: none. */
	struct StoreDetail {
		uint32_t owner = 0; // the store owner's global ID
		std::string name;
		std::vector<uint8_t> sto; // the STO file as the server holds it (stock, prices)
		std::vector<bool> available; // per item of the STO: its availability trigger holds
		// per item: the trade being prepared (an STO import forgets it)
		std::vector<uint16_t> purchased; // PurchasedAmount
		std::vector<bool> selected; // IE_INV_ITEM_SELECTED
	};
	bool DecodeStoreDetail(const std::vector<uint8_t>& bytes, StoreDetail& out);

	/**
	 * View deltas for links without their own (fork/CLIENT.md §4.4): the view XOR the base view
	 * (zero padded), as runs of zeros and literal bytes. EncodeViewDelta() writes into out
	 * (reused); ApplyViewDelta() rebuilds the view, refusing anything malformed or longer than
	 * maxSize.
	 */
	void EncodeViewDelta(const uint8_t* base, size_t baseSize, const uint8_t* view, size_t size, std::vector<uint8_t>& out);
	bool ApplyViewDelta(const uint8_t* base, size_t baseSize, const uint8_t* delta, size_t deltaSize, std::vector<uint8_t>& out, size_t maxSize = MaxViewSize);

	/** UTF-16 (GemRB's String) to UTF-8; invalid surrogates become U+FFFD. */
	std::string ToUTF8(const String& text);

	/** The largest upload message (the manifest's [[session.player_files]] upload, max_kb 3072): two
	 * portraits, a voice set and a .chr at their largest with the parts' headers fit. */
	constexpr size_t MaxUploadMessage = 3 * 1024 * 1024;
	/** Parts of one upload message: a voice set at its largest (2 MiB) with two portraits and a .chr, in ChunkSize parts. */
	constexpr size_t MaxUploadMessageParts = 4096;
	/**
	 * A client's upload as one large message (Valhalla SPEC §20.11a; fork/VALHALLA.md, "Portraits
	 * and voice sets"): "GRBU", version 1, then parts, each a u16 length (1..commandMax) and a
	 * SerializeCommands() list of exactly one CharacterAsset command, nothing left over. Untrusted:
	 * false (why set) for anything else; the parts' bytes are then checked as the commands always
	 * are (CheckSessionCommand, SessionAssets::TakeChunk).
	 */
	bool DecodeUploadMessage(const uint8_t* data, size_t length, size_t commandMax, std::vector<Command>& parts, std::string* why);
}
}

#endif
