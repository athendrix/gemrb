// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The Valhalla session server (fork/VALHALLA.md): see ValhallaServer.h.

#include "ValhallaServer.h"

#include "ie_stats.h"

#include "CacheDir.h"
#include "Campaign.h"
#include "CommandVerbs.h"
#include "Determinism.h"
#include "DialogHandler.h"
#include "Game.h"
#include "GameData.h"
#include "Interface.h"
#include "Map.h"
#include "PluginMgr.h"
#include "Projectile.h"
#include "RNG.h"
#include "SaveGameIterator.h"
#include "SaveGameMgr.h"
#include "SimHarness.h"
#include "StateHash.h"
#include "TileMap.h"
#include "ValhallaWire.h"

#include "GUI/GameControl.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"
#include "Scriptable/Door.h"
#include "Streams/FileStream.h"
#include "System/VFS.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fmt/format.h>
#include <memory>
#include <set>
#include <utility>

namespace GemRB {
namespace Valhalla {

	namespace {

		/** A game that is Baldur's Gate itself (BG:EE, BG1): its new game is the BG1 campaign. */
		bool IsBaldursGateGame()
		{
			return core->config.GameType == "bgee" || core->config.GameType == "bg1";
		}

		/** What character creation needs of the session's campaign: SoD starts as BG1 does, from its
		 * STARTARE table's START_XP (SODSTRTA: 64000), without the SoA expansion step. */
		SessionCharGen::Campaign CharGenCampaign(SessionCampaign campaign)
		{
			return { campaign == SessionCampaign::ThroneOfBhaal,
				 campaign == SessionCampaign::BaldursGate || campaign == SessionCampaign::SiegeOfDragonspear };
		}

		std::unique_ptr<Interface>& Engine()
		{
			static std::unique_ptr<Interface> engine;
			return engine;
		}

		std::string& StartSaveName()
		{
			static std::string folder;
			return folder;
		}
		std::string& StartMasterName()
		{
			static std::string master;
			return master;
		}
		bool& StartLobbyFlag()
		{
			static bool lobby = false;
			return lobby;
		}

		uint32_t PackColor(const Color& c)
		{
			return uint32_t(c.r) | uint32_t(c.g) << 8 | uint32_t(c.b) << 16 | uint32_t(c.a) << 24;
		}

		std::vector<uint8_t> EventStart(EventType type, uint32_t tick)
		{
			std::vector<uint8_t> bytes;
			bytes.reserve(64);
			Writer w(bytes);
			w.U8(uint8_t(type));
			w.U8(EventVersion);
			w.U32(tick);
			return bytes;
		}

		// what is left of an event's budget once `used` bytes are written and `reserve` more must fit
		size_t Budget(size_t used, size_t reserve)
		{
			return used + reserve >= MaxEventSize ? 0 : MaxEventSize - used - reserve;
		}

		std::vector<uint8_t> EncodeEvent(const PresentationEvent& event, uint32_t tick)
		{
			std::vector<uint8_t> bytes = EventStart(EventType(event.type), tick);
			Writer w(bytes);
			switch (event.type) {
				case PresentationEventType::Sound:
				case PresentationEventType::Speech:
					w.U8(event.spatial ? 1 : 0);
					w.I32(event.point.x);
					w.I32(event.point.y);
					w.Text(event.resource, 32, true);
					break;
				case PresentationEventType::Text:
				case PresentationEventType::AttackRoll:
					w.U32(PackColor(event.color));
					w.U32(event.speaker);
					w.Text(ToUTF8(event.text), Budget(w.Size(), 2));
					break;
				case PresentationEventType::OverheadText:
					w.U32(PackColor(event.color));
					w.U32(event.speaker);
					w.I32(event.point.x);
					w.I32(event.point.y);
					w.Text(ToUTF8(event.text), Budget(w.Size(), 2));
					break;
				case PresentationEventType::DialogOpen:
					w.U32(event.speaker);
					w.U32(event.target);
					w.Text(event.resource, 32, true);
					break;
				case PresentationEventType::DialogState:
					{
						w.U32(event.serial);
						w.U32(event.speaker);
						w.U32(event.target);
						w.U32(uint32_t(event.strref));
						// the state's text gets up to half the event, the choices share the rest
						// but the button (u8 kind, i32 transition) at the end
						constexpr size_t buttonBytes = 5;
						w.Text(ToUTF8(event.text), Budget(w.Size(), 2 + buttonBytes) / 2);
						const size_t countAt = w.Size();
						w.U16(0);
						uint16_t written = 0;
						for (size_t i = 0; i < event.choices.size() && i < 0xFFFF; ++i) {
							const size_t left = event.choices.size() - i;
							const size_t room = Budget(w.Size(), buttonBytes) / left;
							if (room < 10) break; // index, strref and length
							w.I32(event.choices[i].first);
							w.U32(i < event.choiceRefs.size() ? uint32_t(event.choiceRefs[i]) : uint32_t(ieStrRef::INVALID));
							w.Text(ToUTF8(event.choices[i].second), room - 10);
							++written;
						}
						w.PatchU16(countAt, written);
						w.U8(event.button);
						w.I32(event.buttonChoice);
						break;
					}
				case PresentationEventType::DialogClose:
					break;
				case PresentationEventType::TextScreen:
					w.U32(event.chapter);
					w.Text(event.resource, 32, true);
					w.U32(event.serial); // DismissTextScreen names it
					break;
			}
			return bytes;
		}

		const Actor* FirstOwnedOrFirst(const Game& game, uint8_t seat)
		{
			const Actor* first = nullptr;
			for (int i = 0; i < game.GetPartySize(false); ++i) {
				const Actor* pc = game.GetPC(size_t(i), false);
				if (!pc) continue;
				if (!first) first = pc;
				if (game.SeatOf(pc) == seat) return pc;
			}
			return first;
		}

	}

	std::string ToUTF8(const String& text)
	{
		std::string out;
		out.reserve(text.size());
		for (size_t i = 0; i < text.size(); ++i) {
			uint32_t cp = text[i];
			if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
				cp = 0x10000 + ((cp - 0xD800) << 10) + (uint32_t(text[i + 1]) - 0xDC00);
				++i;
			} else if (cp >= 0xD800 && cp <= 0xDFFF) {
				cp = 0xFFFD;
			}
			if (cp == 0) break; // GemRB strings may carry a terminator
			if (cp < 0x80) {
				out.push_back(char(cp));
			} else if (cp < 0x800) {
				out.push_back(char(0xC0 | (cp >> 6)));
				out.push_back(char(0x80 | (cp & 0x3F)));
			} else if (cp < 0x10000) {
				out.push_back(char(0xE0 | (cp >> 12)));
				out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
				out.push_back(char(0x80 | (cp & 0x3F)));
			} else {
				out.push_back(char(0xF0 | (cp >> 18)));
				out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
				out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
				out.push_back(char(0x80 | (cp & 0x3F)));
			}
		}
		return out;
	}

	// --- engine ------------------------------------------------------------------------------

	bool Server::StartEngine(InterfaceConfig settings, uint64_t seed, std::string* error, bool* loadedSave)
	{
		if (loadedSave) *loadedSave = false;
		StartSaveName().clear();
		StartMasterName().clear();
		StartLobbyFlag() = false;
		if (core) {
			if (error) *error = "the engine is already running";
			return false;
		}
		// what makes a run headless and deterministic (as gemrb-sim's main())
		settings.Set("UseAsLibrary", "1");
		settings.Set("AudioDriver", "none");
		settings.Set("VideoDriver", "none");
		settings.Set("DeterministicMode", "1");
		settings.Set("DeterministicSeed", fmt::format("{:#x}", seed));
#ifndef STATIC_LINK
		settings.Set("SkipPlugin", "GUIScript.so,SDLVideo.so,SDLAudio.so,OpenALAudio.so,TTFImporter.so,PNGImporter.so,"
					   "OGGReader.so,VLCPlayer.so,BIKPlayer.so,MVEPlayer.so,ACMReader.so,WAVReader.so");
#endif
		// a real game starts from a savegame folder (fork/VALHALLA.md, "A real game") or in the
		// session's lobby, where the host continues a save or starts a new game and the seats
		// create their characters ("A new game"); ValhallaMasterScript is what the start screen
		// picks (BG2: BALDUR,WORLDMAP; Throne of Bhaal: BALDUR25,WORLDM25)
		std::string save;
		std::string master;
		if (const std::string* value = settings.Get("ValhallaLoadSave")) save = *value;
		if (const std::string* value = settings.Get("ValhallaMasterScript")) master = *value;
		try {
			Engine() = std::make_unique<Interface>(LoadFromDictionary(std::move(settings)));
		} catch (const CoreInitializationException& cie) {
			if (error) *error = std::string("engine start failed: ") + cie.what();
			Engine().reset();
			return false;
		}
		// ValhallaLoadSave = auto: the newest save under SavePath (the session's save layer and the
		// game's runes, fork/VALHALLA.md "Saves"), the lobby without one; menu: the lobby;
		// ValhallaMasterScript = auto: the one for that save
		bool lobby = false;
		if (save == "menu") {
			save.clear();
			lobby = true;
		} else if (save == "auto") {
			const path_t saves = PathJoin(core->config.SavePath, "save");
			save = SaveGameIterator::LatestSaveFolder(saves);
			if (!save.empty()) {
				Log(MESSAGE, "Valhalla", "starting from the savegame {}", save);
			} else if (core->config.GameType != "demo") {
				Log(MESSAGE, "Valhalla", "no savegame in {}: the session starts in its lobby", saves);
				lobby = true;
			} // else the demo's new game
		}
		if (lobby) {
			// no game until the host picks one (Server::Start sees none)
			if (!master.empty() && master != "auto" && !ApplyMasterScript(master, error)) return false;
			core->SetDeterministicMode(true, seed);
			StartLobbyFlag() = true;
			return true;
		}
		if (master == "auto") {
			master = save.empty() ? std::string() : SaveGameIterator::MasterScriptFor(SaveGameIterator::ReadFolderInfo(save));
		}
		if (!master.empty() && !ApplyMasterScript(master, error)) return false;
		if (!save.empty()) {
			std::string why;
			Game* game = SimHarness::LoadSaveFolder(save, [&why](const std::string& what) { why = what; });
			if (!game) {
				if (error) *error = why;
				return false;
			}
			// the loading screen closes as the session starts: the players start playing
			game->SetPaused(false);
			if (loadedSave) *loadedSave = true;
			StartSaveName() = save;
			StartMasterName() = master;
		} else {
			// the demo: a game loaded and a GameControl started, then unpaused (gemrb-sim's main())
			auto gamStream = gamedata->GetResourceStream("gem-demo", IE_GAM_CLASS_ID);
			auto gamMgr = GetImporter<SaveGameMgr>(IE_GAM_CLASS_ID, gamStream);
			if (!gamMgr) {
				if (error) *error = "cannot load the demo's gem-demo.gam (set ValhallaLoadSave for another game)";
				return false;
			}
			core->SetGame(gamMgr->LoadGame(std::make_unique<Game>(), GAMVersion::GemRB));
		}
		core->StartGameControl();
		core->SetPause(PauseState::Off, PF_QUIET | PF_FORCED);
		core->SetDeterministicMode(true, seed);
		return true;
	}

	const std::string& Server::StartedSave()
	{
		return StartSaveName();
	}

	const std::string& Server::StartedMaster()
	{
		return StartMasterName();
	}

	bool Server::StartedLobby()
	{
		return StartLobbyFlag();
	}

	bool Server::ApplyMasterScript(const std::string& list, std::string* error)
	{
		// "SCRIPT,WORLDMAP[,WORLDMAP2]", as gemrb-sim's --master-script
		std::vector<std::string> parts;
		size_t start = 0;
		while (start <= list.size()) {
			size_t comma = list.find(',', start);
			if (comma == std::string::npos) comma = list.size();
			std::string part = list.substr(start, comma - start);
			part.erase(0, part.find_first_not_of(' '));
			part.erase(part.find_last_not_of(' ') + 1);
			if (!part.empty()) parts.push_back(part);
			start = comma + 1;
		}
		if (parts.empty() || parts.size() > 3 || std::any_of(parts.begin(), parts.end(), [](const std::string& p) { return p.size() > 8; })) {
			if (error) *error = "ValhallaMasterScript takes SCRIPT,WORLDMAP[,WORLDMAP2] (resource names)";
			return false;
		}
		core->GlobalScript = ResRef(parts[0]);
		if (parts.size() > 1) core->WorldMapName[0] = ResRef(parts[1]);
		core->WorldMapName[1] = parts.size() > 2 ? ResRef(parts[2]) : ResRef();
		return true;
	}

	void Server::StopEngine()
	{
		if (!Engine()) return;
		core->SetGame(nullptr);
		VideoDriver.reset();
		Engine().reset();
		core = nullptr;
		PluginMgr::Get()->RunCleanup();
	}

	// --- session -----------------------------------------------------------------------------

	Server::~Server()
	{
		if (GetPresentationSink() == this) SetPresentationSink(nullptr);
		if (game && core && core->GetGame() == game) {
			game->GetCommandQueue().recorder = nullptr;
		}
	}

	bool Server::Start(const ServerConfig& cfg, std::string* error)
	{
		if (!core) {
			if (error) *error = "the engine is not running";
			return false;
		}
		config = cfg;
		config.seats = std::max<uint8_t>(1, std::min(config.seats, MaxSeats));
		config.hostTicksPerSimTick = std::max(1u, config.hostTicksPerSimTick);
		config.viewMax = std::max(MinViewSize, std::min(config.viewMax, MaxViewSize));

		// presentation choices (footstep and voice variants, comment timers drawn when actors
		// are created...) from the session seed, not the clock, before anything is loaded:
		// replicated servers and replays then produce the same events
		RNG::Cosmetic().Seed(config.seed ^ 0xC05E7C1CULL);

		// a container or store left open by an earlier game of this process is not this one's
		core->PresentContainer(nullptr, false);
		if (core->GetCurrentStore()) core->CloseCurrentStore();
		// nor is its dialogue: choices name the serial counted from this game's start, so a
		// replay or a replicated server of it accepts the same choices
		GameControl* gc = core->GetGameControl();
		if (gc && gc->dialoghandler) gc->dialoghandler->SetChoiceSerial(0);
		core->GetDictionary().Set("DialogChoose", -3);
		// attack rolls go to the players as an event of their own (5e), for each one's options to show or hide
		const int feedback = core->GetDictionary().Get("Effect Text Level", 0) & ~FT_TOHIT;
		core->GetDictionary().Set("Effect Text Level", feedback);
		core->SetFeedbackLevel(feedback);

		game = nullptr;
		if (config.demoParty) {
			game = SimHarness::LoadDemoGame();
			if (!game) {
				if (error) *error = "could not load the game";
				return false;
			}
		} else {
			// none: the session's lobby (fork/VALHALLA.md, "A new game")
			game = core->GetGame();
		}
		started = true;
		phase = game ? SessionPhase::Playing : SessionPhase::Lobby;
		campaign = SessionCampaign::None;
		if (game) {
			// the campaign a character created in this game starts in (ToB: its experience and gear)
			const bool hasToB = gamedata->Exists(ResRef("worldm25"), IE_WMP_CLASS_ID, true);
			campaign = hasToB && game->Expansion >= 5 ? SessionCampaign::ThroneOfBhaal : SessionCampaign::ShadowsOfAmn;
			if (IsBaldursGateGame() || game->CurrentCampaign == ResRef("BG1")) campaign = SessionCampaign::BaldursGate;
			if (game->CurrentCampaign == ResRef("SOD")) campaign = SessionCampaign::SiegeOfDragonspear;
		}
		ResetSession();

		hash = 0;
		simTicks = 0;
		hostTicks = 0;
		accepted.clear();
		uploadParts.clear();
		active.assign(config.seats, true); // until the host says otherwise (SetSeatActive)
		pendingEvents.clear();
		events.clear();
		simEvents = 0;
		droppedEvents = 0;
		applied.clear();
		rejections.assign(config.seats, 0);
		lastSequence.assign(config.seats, 0);
		sentDetails.clear();
		detailDirty.clear();
		detailTurn = 0;
		containerOpener = Opener();
		dialogueInitiator = 0;
		config.viewVersion = config.viewVersion == ViewVersion ? ViewVersion : ViewVersion2;
		cameraAreas.assign(config.seats, ResRef());
		if (!game) {
			StartLobby();
			return true;
		}

		SetupQueue();

		hash = ComputeStateHash(*game);
		BuildViews();
		pendingEvents.clear(); // no AreaChange for the first view
		if (sessionEvents) SessionChanged();
		return true;
	}

	void Server::SetupQueue()
	{
		CommandQueue& queue = game->GetCommandQueue();
		// every player seat is a peer: CheckPeerCommand() runs again when commands apply, and
		// a seat commands only the party members the host gave it (Game::SeatOf)
		queue.hostSeat = config.hostSeat;
		queue.seatOwnership = true;
		queue.recorder = [this](const Command& cmd) {
			applied.push_back({ cmd.tick, cmd.seat, cmd.sequence, cmd.verb });
			if (cmd.seat < lastSequence.size()) lastSequence[cmd.seat] = std::max(lastSequence[cmd.seat], cmd.sequence + 1);
			// whatever a command names may have changed its sheet
			detailDirty.insert(detailDirty.end(), cmd.actors.begin(), cmd.actors.end());
			if (cmd.target) detailDirty.push_back(cmd.target);
			// a container's contents go to the seat that opened it
			if (cmd.verb == CommandVerb::Action && (cmd.flags & CommandFlag::OpenContainer) && !cmd.actors.empty()) {
				containerOpener = { cmd.seat < config.seats ? int(cmd.seat) : -1, cmd.actors[0], cmd.target };
			}
			if (cmd.verb == CommandVerb::ConsolidateLoot && !cmd.actors.empty()) {
				containerOpener = { cmd.seat < config.seats ? int(cmd.seat) : -1, cmd.actors[0], 0, true };
			}
		};
		SetPresentationSink(this);
	}

	void Server::SetOwner(const Actor* actor, uint8_t seat)
	{
		// what an AssignSeat command does, at once (tests and scripted hosts set a session up)
		if (game && actor && actor->InParty && seat < config.seats) game->AssignSeat(actor->GetGlobalID(), seat);
	}

	int Server::OwnerOf(const Actor* actor) const
	{
		if (!actor || !actor->InParty || !game) return -1;
		return game->SeatOf(actor);
	}

	bool Server::SeatActive(uint8_t seat) const
	{
		return seat < active.size() && active[seat];
	}

	uint16_t Server::ActiveSeats() const
	{
		uint16_t mask = 0;
		for (size_t seat = 0; seat < active.size() && seat < 16; ++seat) {
			if (active[seat]) mask |= uint16_t(1u << seat);
		}
		return mask;
	}

	void Server::SetSeatActive(uint8_t seat, bool on, bool sendDetails)
	{
		if (!started || seat >= config.seats || active[seat] == on) return;
		active[seat] = on;
		if (on) {
			if (!sendDetails) return;
			// the session's state first: a seat joining a lobby or character creation shows it
			if (sessionEvents) AddEvent(seat, SessionEvent());
			// the players' portraits and voice sets the game has (its save has them too)
			const std::vector<std::string> assets = AssetFiles();
			if (!assets.empty()) StreamAssets(seat, assets);
			if (!game || phase != SessionPhase::Playing) return;
			// what the seats may do, once the host changed it (with the defaults, nothing: the goldens stay)
			if (!game->GetSeatPermissions().empty()) AddEvent(seat, PermissionsEvent());
			for (std::vector<uint8_t>& event : DetailsForJoin(seat)) {
				AddEvent(seat, std::move(event));
			}
			return;
		}
		// (a character it made that waits for the protagonist is still made: the host's then)
		if (seat < uploads.size()) uploads[seat] = SessionAssets::Staging();
		if (seat == Game::HostSeat || !game) return;
		// a seat that left: its party members go back to the host, by a command of the session's
		// own seat for the coming tick (recorded and replayed like any command)
		bool owns = false;
		for (int i = 0; i < game->GetPartySize(false); ++i) {
			owns = owns || game->SeatOf(game->GetPC(size_t(i), false)) == seat;
		}
		if (!owns) return;
		Command cmd(CommandVerb::AssignSeat);
		cmd.seat = ServerSeat;
		cmd.tick = game->RealTime;
		cmd.ints[0] = Game::HostSeat;
		cmd.ints[1] = seat;
		accepted.push_back(std::move(cmd));
	}

	bool Server::CheckOwnership(const Command& cmd, uint8_t seat, std::string* why) const
	{
		Command stamped = cmd;
		stamped.seat = seat;
		return CommandDetail::CheckSeatOwnership(*game, stamped, why);
	}

	SubmitResult Server::Submit(uint8_t seat, const uint8_t* data, size_t length)
	{
		SubmitResult result;
		if (!started || seat >= config.seats || !active[seat]) {
			result.rejected = 1;
			return result;
		}
		if (length == 0) return result;
		if (length > config.commandMax) {
			Reject(seat, 0, RejectReason::TooLong, fmt::format("{} bytes, at most {}", length, config.commandMax));
			result.rejected = 1;
			return result;
		}
		if (!data) {
			Reject(seat, 0, RejectReason::Malformed, "no data");
			result.rejected = 1;
			return result;
		}

		const std::vector<uint8_t> bytes(data, data + length); // length ≤ commandMax, checked above
		std::vector<Command> cmds;
		if (!DeserializeCommands(bytes, cmds)) {
			Reject(seat, 0, RejectReason::Malformed, "not a command list");
			result.rejected = 1;
			return result;
		}
		if (cmds.size() > MaxCommandsPerSubmit) {
			Reject(seat, 0, RejectReason::TooMany, fmt::format("{} commands, at most {}", cmds.size(), MaxCommandsPerSubmit));
			result.rejected = cmds.size();
			return result;
		}

		for (size_t i = 0; i < cmds.size(); ++i) {
			Command& cmd = cmds[i];
			// a player speaks only for its own seat and only for the coming tick
			cmd.seat = seat;
			cmd.tick = game ? game->RealTime : 0;
			cmd.sequence = 0; // stamped when queued
			std::string why;
			if (phase != SessionPhase::Playing) {
				// no game runs: only the session's own commands (fork/VALHALLA.md, "A new game")
				if (!IsSessionVerb(cmd.verb)) {
					Reject(seat, i, RejectReason::Refused, "the session's game has not started");
					++result.rejected;
					continue;
				}
				if (!CheckSessionCommand(cmd, &why)) {
					Reject(seat, i, RejectReason::Refused, why);
					++result.rejected;
					continue;
				}
				accepted.push_back(std::move(cmd));
				++result.accepted;
				continue;
			}
			if (!CheckOwnership(cmd, seat, &why)) {
				Reject(seat, i, RejectReason::NotOwner, why);
				++result.rejected;
				continue;
			}
			// what the host allows the seat (fork/CLIENT.md §10b); checked again when it applies
			if (!CommandDetail::CheckSeatPermissions(*game, cmd, &why)) {
				Reject(seat, i, RejectReason::NotPermitted, why);
				++result.rejected;
				continue;
			}
			if (seat != config.hostSeat && !CheckPeerCommand(*game, cmd, &why)) {
				Reject(seat, i, RejectReason::Refused, why);
				++result.rejected;
				continue;
			}
			accepted.push_back(std::move(cmd));
			++result.accepted;
		}
		return result;
	}

	bool DecodeUploadMessage(const uint8_t* data, size_t length, size_t commandMax, std::vector<Command>& parts, std::string* why)
	{
		parts.clear();
		const auto refuse = [why](const char* text) {
			if (why) *why = text;
			return false;
		};
		if (!data || length < 5 || length > MaxUploadMessage || std::memcmp(data, "GRBU", 4) != 0) return refuse("not an upload");
		if (data[4] != 1) return refuse("an upload of another version");
		size_t at = 5;
		while (at < length) {
			if (length - at < 2) return refuse("a part cut short");
			const size_t size = size_t(data[at]) | size_t(data[at + 1]) << 8;
			at += 2;
			if (size == 0 || size > commandMax || size > length - at) return refuse("a part of a wrong size");
			if (parts.size() >= MaxUploadMessageParts) return refuse("too many parts");
			std::vector<Command> cmds;
			if (!DeserializeCommands(std::vector<uint8_t>(data + at, data + at + size), cmds) || cmds.size() != 1 || cmds[0].verb != CommandVerb::CharacterAsset) {
				return refuse("a part that is not a portrait's, voice set's or character's");
			}
			parts.push_back(std::move(cmds[0]));
			at += size;
		}
		if (parts.empty()) return refuse("an empty upload");
		return true;
	}

	SubmitResult Server::SubmitUpload(uint8_t seat, const uint8_t* data, size_t length)
	{
		SubmitResult result;
		if (!started || seat >= config.seats || !active[seat]) {
			result.rejected = 1;
			return result;
		}
		std::vector<Command> parts;
		std::string why;
		if (!DecodeUploadMessage(data, length, config.commandMax, parts, &why)) {
			Reject(seat, 0, RejectReason::Malformed, "your upload was refused: " + why);
			result.rejected = 1;
			return result;
		}
		for (Command& cmd : parts) {
			// as Submit: the seat's own, for the coming tick, and the session's checks
			cmd.seat = seat;
			cmd.tick = game ? game->RealTime : 0;
			cmd.sequence = 0;
			if (!CheckSessionCommand(cmd, &why)) {
				Reject(seat, 0, RejectReason::Refused, "your upload was refused: " + why);
				result.rejected = parts.size();
				return result;
			}
		}
		result.accepted = parts.size();
		uploadParts.insert(uploadParts.end(), std::make_move_iterator(parts.begin()), std::make_move_iterator(parts.end()));
		return result;
	}

	void Server::Reject(uint8_t seat, size_t index, RejectReason reason, const std::string& why)
	{
		if (seat >= config.seats) return;
		if (rejections.size() < config.seats) rejections.resize(config.seats);
		if (++rejections[seat] > MaxRejectEventsPerSeat) return;
		std::vector<uint8_t> bytes = EventStart(EventType::CommandRejected, game ? game->RealTime : 0);
		Writer w(bytes);
		w.U16(uint16_t(std::min<size_t>(index, 0xFFFF)));
		w.U8(uint8_t(reason));
		w.Text(why, 256);
		AddEvent(seat, std::move(bytes));
	}

	void Server::AddEvent(int seat, std::vector<uint8_t> bytes)
	{
		pendingEvents.push_back({ seat, std::move(bytes) });
	}

	void Server::Emit(const PresentationEvent& event)
	{
		// a store opened in a dialogue is the trade of the seat whose party member started it
		if (event.type == PresentationEventType::DialogOpen) dialogueInitiator = event.speaker;
		if (simEvents >= MaxEventsPerTick) {
			++droppedEvents;
			return;
		}
		++simEvents;
		AddEvent(-1, EncodeEvent(event, game ? game->RealTime : 0));
	}

	bool Server::HostTick()
	{
		if (!started) return false;
		const bool run = hostTicks % config.hostTicksPerSimTick == 0;
		++hostTicks;
		if (run) SimTick();
		return run;
	}

	void Server::SimTick()
	{
		if (!started) return;
		if (phase != SessionPhase::Playing || !game) {
			SessionTick();
			return;
		}
		applied.clear();
		// in arrival order; the queue applies them by (tick, seat, sequence); saves, loads and
		// character creation are the session's, run once the tick is done (an upload message's
		// parts first: they came whole, before the commands that use them)
		std::vector<Command> requests = std::move(uploadParts);
		uploadParts.clear();
		RequestCounts counts;
		for (Command& cmd : accepted) {
			if (IsSessionVerb(cmd.verb)) {
				TakeSessionRequest(cmd, requests, counts);
				continue;
			}
			SimHarness::InsertNow(game, std::move(cmd));
		}
		accepted.clear();

		// a script's MoveToExpansion or MoveToCampaign("ToB") asks the GUI for Game.GameExpansion:
		// the server has none, it runs the same steps itself
		core->ResetEventFlag(EF_EXPANSION);
		if (config.autoUnpause) {
			SimHarness::Tick(game);
		} else {
			game->SimulationTick();
		}
		if (core->EventFlag & EF_EXPANSION) {
			core->ResetEventFlag(EF_EXPANSION);
			if (SessionCharGen::GameExpansion(*game)) notes.push_back(fmt::format("the game moved to expansion {} at tick {}", game->Expansion, simTicks));
		}
		++simTicks;

		OpenDialogue();
		AnnounceSequencerOffers();
		AnnouncePermissions();
		hash = ComputeStateHash(*game);
		BuildViews();
		if (config.details) BuildDetails(false);
		if (droppedEvents) {
			std::vector<uint8_t> bytes = EventStart(EventType::EventsDropped, game->RealTime);
			Writer(bytes).U32(uint32_t(droppedEvents));
			AddEvent(-1, std::move(bytes));
		}
		events = std::move(pendingEvents);
		pendingEvents.clear();
		simEvents = 0;
		droppedEvents = 0;
		rejections.assign(config.seats, 0);

		// the tests' saves and loads, as if a seat had asked
		if (config.testSaveAt && simTicks == config.testSaveAt) {
			Command cmd(CommandVerb::SaveGame);
			cmd.seat = ServerSeat;
			cmd.text = "valhalla-test";
			requests.push_back(std::move(cmd));
		}
		if (config.testLoadAt && simTicks == config.testLoadAt) {
			Command cmd(CommandVerb::LoadGame);
			cmd.seat = ServerSeat;
			// no folder: the newest when it runs (after a test save in this tick)
			requests.push_back(std::move(cmd));
		}
		if (!requests.empty()) RunSessionRequests(requests);
		FlushSession();
		DrainSaveStream();
	}

	// --- session saves (fork/VALHALLA.md, "Saves") -------------------------------------------

	namespace {

		path_t SaveFolderRoot()
		{
			return PathJoin(core->config.SavePath, "save");
		}

		// the savegame folders under root, by name
		std::set<std::string> SaveFolders(const path_t& root)
		{
			std::set<std::string> names;
			DirectoryIterator dir(root);
			if (!dir) return names;
			dir.SetFlags(DirectoryIterator::Directories);
			do {
				const path_t name = dir.GetName();
				if (name.empty() || name[0] == '.') continue;
				names.insert(name);
			} while (++dir);
			return names;
		}

		bool GoodFileName(const std::string& name)
		{
			if (name.empty() || name.size() > MaxSaveNameSize || name[0] == '.') return false;
			return std::none_of(name.begin(), name.end(), [](char c) { return uint8_t(c) < 0x20 || c == '/' || c == '\\' || c == ':' || uint8_t(c) == 0x7F; });
		}

	}

	void Server::SetSessionSave(const std::string& folder, const std::string& master)
	{
		sessionSave = folder;
		sessionMaster = master;
	}

	std::vector<std::string> Server::TakeNotes()
	{
		std::vector<std::string> out = std::move(notes);
		notes.clear();
		return out;
	}

	void Server::RunSessionRequests(std::vector<Command>& requests)
	{
		for (const Command& cmd : requests) {
			std::string why;
			if (cmd.verb == CommandVerb::CharacterAsset) {
				const size_t mark = pendingEvents.size();
				UploadNow(cmd);
				if (mark < pendingEvents.size()) {
					events.insert(events.end(), std::make_move_iterator(pendingEvents.begin() + std::ptrdiff_t(mark)), std::make_move_iterator(pendingEvents.end()));
					pendingEvents.resize(mark);
				}
				continue;
			}
			if (cmd.verb == CommandVerb::NewGame || cmd.verb == CommandVerb::StartGame || cmd.verb == CommandVerb::RollAbilities || cmd.verb == CommandVerb::CreateCharacter ||
			    cmd.verb == CommandVerb::ConvertImport) {
				bool ok = true;
				const size_t mark = pendingEvents.size();
				if (cmd.verb == CommandVerb::NewGame) {
					ok = NewGameNow(cmd, &why);
				} else if (cmd.verb == CommandVerb::StartGame) {
					ok = StartGameNow(&why);
				} else if (cmd.verb == CommandVerb::RollAbilities) {
					ok = RollNow(cmd, &why);
				} else if (cmd.verb == CommandVerb::ConvertImport) {
					ok = ConvertNow(cmd, &why);
				} else {
					ok = CharacterNow(cmd, &why);
				}
				if (!ok) {
					notes.push_back(fmt::format("session command {} of seat {} at tick {} refused: {}", int(cmd.verb), cmd.seat, simTicks, why));
					Reject(cmd.seat, 0, RejectReason::Refused, why);
				}
				// what it answers (a roll, a refusal) goes out with this tick's events
				if (mark <= pendingEvents.size()) {
					events.insert(events.end(), std::make_move_iterator(pendingEvents.begin() + std::ptrdiff_t(mark)), std::make_move_iterator(pendingEvents.end()));
					pendingEvents.resize(mark);
				}
				continue;
			}
			if (cmd.verb == CommandVerb::SaveGame) {
				if (phase != SessionPhase::Playing || !game) {
					Reject(cmd.seat, 0, RejectReason::Refused, "no game to save yet");
					continue;
				}
				std::string folder;
				if (!SaveNow(cmd, &folder, &why)) {
					notes.push_back(fmt::format("save at tick {} failed: {}", simTicks, why));
					Reject(cmd.seat, 0, RejectReason::Refused, "cannot save: " + why);
					continue;
				}
				++savesDone;
				WriteLatestMarker(folder);
				notes.push_back(fmt::format("saved {} at tick {} (game state 0x{:016X})", folder, simTicks, hash));
				const std::string master = SaveGameIterator::MasterScriptFor(SaveGameIterator::ReadFolderInfo(PathJoin(SaveFolderRoot(), folder)));
				if (!StreamFolder(-1, folder, master, SaveAction::Saved, &why)) {
					notes.push_back(fmt::format("the save {} could not be sent to the seats: {}", folder, why));
				}
			} else {
				const uint32_t ticks = simTicks;
				const uint64_t host = hostTicks;
				std::vector<OutEvent> done = std::move(events);
				// the server's own (a test) may leave the folder to it: the newest (a seat's never
				// does: CheckPeerCommand)
				const std::string name = cmd.text.empty() && cmd.seat == ServerSeat ? ExtractFileFromPath(SaveGameIterator::LatestSaveFolder(SaveFolderRoot())) : cmd.text;
				const bool loaded = LoadNow(name, &why);
				// the session's clocks run on; this tick's events still go out
				simTicks = ticks;
				hostTicks = host;
				done.insert(done.end(), std::make_move_iterator(events.begin()), std::make_move_iterator(events.end()));
				events = std::move(done);
				if (!loaded) {
					notes.push_back(fmt::format("load of {} at tick {} failed: {}", name, simTicks, why));
					if (!game && phase == SessionPhase::Playing) {
						started = false; // nothing left to play
						return;
					}
					if (!game && phase == SessionPhase::CharGen) {
						// the new game being set up went with the failed load: back to the lobby
						phase = SessionPhase::Lobby;
						campaign = SessionCampaign::None;
						ResetSession();
						SessionChanged();
					}
					Reject(cmd.seat, 0, RejectReason::Refused, "cannot load: " + why);
					continue;
				}
				++loadsDone;
				WriteLatestMarker(name);
				notes.push_back(fmt::format("loaded {} at tick {} (game state 0x{:016X})", name, simTicks, hash));
				SendSessionSave(-1);
			}
		}
	}

	bool Server::SaveNow(const Command& cmd, std::string* folder, std::string* why)
	{
		const auto& sgi = core->GetSaveGameIterator();
		if (!sgi) {
			*why = "no savegame iterator";
			return false;
		}
		const path_t root = SaveFolderRoot();
		const std::set<std::string> before = SaveFolders(root);
		const auto& slots = sgi->GetSaveGames(); // a rescan: the folders as they are now
		std::string expected;
		int result = GEM_ERROR;
		if (cmd.ints[0] == 1) {
			// a quick save (or another of savegame.2da's slots): no PruneQuickSave, as Valhalla
			// cannot rename folders (MultipleQuickSaves keeps one)
			AutoTable tab = gamedata->LoadTable("savegame", true);
			if (!tab || cmd.ints[1] < 0 || TableMgr::index_t(cmd.ints[1]) >= tab->GetRowCount()) {
				*why = fmt::format("no save slot {}", cmd.ints[1]);
				return false;
			}
			expected = fmt::format("{:09d}-{}", cmd.ints[1], tab->QueryField(TableMgr::index_t(cmd.ints[1]), 0));
			result = sgi->CreateSaveGame(cmd.ints[1], false, nullptr);
		} else {
			Holder<SaveGame> old;
			if (cmd.ints[1]) {
				for (const auto& slot : slots) {
					if (slot && slot->GetSaveID() == cmd.ints[1]) old = slot;
				}
				if (!old) {
					*why = fmt::format("no save {} to replace", cmd.ints[1]);
					return false;
				}
				expected = fmt::format("{:09d}-{}", cmd.ints[1], cmd.text);
			}
			result = sgi->CreateSaveGame(old, StringView(cmd.text), nullptr);
		}
		if (result != GEM_OK) {
			*why = result > 0 ? fmt::format("the game cannot be saved now (reason {}: a cutscene, dialogue, store, combat...)", result) : std::string("writing the save failed");
			return false;
		}
		const std::set<std::string> after = SaveFolders(root);
		if (expected.empty()) {
			for (const std::string& name : after) {
				if (!before.count(name)) expected = name;
			}
		}
		if (expected.empty() || !after.count(expected)) {
			*why = "the new savegame folder was not found";
			return false;
		}
		*folder = expected;
		return true;
	}

	bool Server::LoadNow(const std::string& name, std::string* why)
	{
		const path_t root = SaveFolderRoot();
		if (name.empty() || !SaveFolders(root).count(name)) {
			*why = fmt::format("no savegame folder {}", name);
			return false;
		}
		const path_t folder = PathJoin(root, name);
		const SaveGameIterator::FolderInfo info = SaveGameIterator::ReadFolderInfo(folder);
		if (!info.valid) {
			*why = fmt::format("{} holds no savegame of this game", name);
			return false;
		}
		std::string master;
		if (const std::string* value = config.settings.Get("ValhallaMasterScript")) master = *value;
		if (master.empty() || master == "auto") master = SaveGameIterator::MasterScriptFor(info);
		if (!master.empty() && !ApplyMasterScript(master, why)) return false;

		// the same as a session that starts from it (StartEngine), so that both play on alike
		if (game) game->GetCommandQueue().recorder = nullptr;
		game = nullptr;
		// a new GameControl, as at the session's start (its dialogue and targeting state are the old game's)
		core->StopGameControl();
		// what the new game's objects roll as they are made comes from the session's seed (a
		// session's start loads with it too)
		core->SetDeterministicMode(true, config.seed);
		Game* loaded = SimHarness::LoadSaveFolder(folder, [why](const std::string& what) { *why = what; });
		if (!loaded) return false;
		loaded->SetPaused(false);
		core->StartGameControl();
		core->SetPause(PauseState::Off, PF_QUIET | PF_FORCED);
		core->SetDeterministicMode(true, config.seed);
		ServerConfig cfg = config;
		cfg.demoParty = false;
		const std::vector<bool> present = active; // Start makes every seat active again
		if (!Start(cfg, why)) return false;
		// the seats that are not here stay out (the views say so), and party members the save gives
		// them go back to the host, as when a seat leaves
		if (present != active) {
			for (size_t seat = 0; seat < present.size() && seat < active.size(); ++seat) {
				if (!present[seat]) SetSeatActive(uint8_t(seat), false, false);
			}
			BuildViews(); // Start's were made with every seat in
		}
		SetSessionSave(folder, master);
		return true;
	}

	void Server::WriteLatestMarker(const std::string& name) const
	{
		// the next session starts from it (SaveGameIterator::LatestSaveFolder)
		FileStream marker;
		if (!marker.Create(PathJoin(SaveFolderRoot(), SaveGameIterator::LatestMarker))) return;
		const std::string line = name + "\n";
		marker.Write(line.data(), line.size());
	}

	bool Server::SendSessionSave(int seat)
	{
		if (sessionSave.empty()) return false;
		std::string why;
		if (!StreamFolder(seat, ExtractFileFromPath(sessionSave), sessionMaster, SaveAction::Join, &why)) {
			notes.push_back(fmt::format("the savegame {} could not be sent: {}", sessionSave, why));
			return false;
		}
		return true;
	}

	bool Server::StreamFolder(int seat, const std::string& name, const std::string& master, SaveAction action, std::string* why)
	{
		if (name.empty() || name.size() > MaxSaveFolderName) {
			*why = "bad savegame folder name";
			return false;
		}
		const path_t folder = PathJoin(SaveFolderRoot(), name);
		std::vector<std::string> files;
		{
			DirectoryIterator dir(folder);
			if (!dir) {
				*why = fmt::format("cannot list {}", folder);
				return false;
			}
			dir.SetFlags(DirectoryIterator::Files);
			do {
				const path_t file = dir.GetName();
				if (!GoodFileName(file)) continue; // nothing GemRB writes
				files.push_back(file);
			} while (++dir);
		}
		std::sort(files.begin(), files.end());
		if (files.empty() || files.size() > MaxSaveFiles) {
			*why = fmt::format("{} files in {}", files.size(), folder);
			return false;
		}
		std::vector<std::vector<uint8_t>> contents(files.size());
		size_t total = 0;
		for (size_t i = 0; i < files.size(); ++i) {
			if (!SaveGameIterator::ReadSaveFile(folder, files[i], contents[i], MaxSaveTransfer - total)) {
				*why = fmt::format("cannot read {} (or the folder is over {} MiB)", files[i], MaxSaveTransfer >> 20);
				return false;
			}
			total += contents[i].size();
		}
		return StreamFiles(seat, name, master, action, files, contents, total, why);
	}

	bool Server::StreamFiles(int seat, const std::string& name, const std::string& master, SaveAction action, const std::vector<std::string>& files,
				 std::vector<std::vector<uint8_t>>& contents, size_t total, std::string* why)
	{
		if (files.empty() || files.size() != contents.size() || files.size() > MaxSaveFiles || total > MaxSaveTransfer) {
			*why = "bad file list";
			return false;
		}
		const uint32_t transfer = ++saveTransfer;
		const uint32_t tick = game ? game->RealTime : 0;
		for (size_t i = 0; i < files.size(); ++i) {
			const std::vector<uint8_t>& bytes = contents[i];
			size_t offset = 0;
			do { // an empty file is one empty chunk
				const size_t n = std::min(SaveChunkPayload, bytes.size() - offset);
				std::vector<uint8_t> event = EventStart(EventType::SaveFile, tick);
				Writer w(event);
				w.U32(transfer);
				w.U16(uint16_t(i));
				w.U16(uint16_t(files.size()));
				w.U32(uint32_t(bytes.size()));
				w.U32(uint32_t(offset));
				w.Text(files[i], MaxSaveNameSize, true);
				w.Bytes(bytes.data() + offset, n);
				saveStream.push_back({ seat, std::move(event) });
				offset += n;
			} while (offset < bytes.size());
		}
		std::vector<uint8_t> ready = EventStart(EventType::SaveReady, tick);
		Writer w(ready);
		w.U32(transfer);
		w.U8(uint8_t(action));
		w.Text(name, MaxSaveFolderName, true);
		w.Text(master, 64, true);
		w.U16(uint16_t(files.size()));
		w.U32(uint32_t(total));
		saveStream.push_back({ seat, std::move(ready) });
		return true;
	}

	void Server::DrainSaveStream()
	{
		// after the tick's own events, within Valhalla's events per call
		constexpr size_t callLimit = 1000;
		size_t room = events.size() < callLimit ? std::min(MaxSaveEventsPerTick, callLimit - events.size()) : 0;
		while (room > 0 && saveStreamAt < saveStream.size()) {
			events.push_back(std::move(saveStream[saveStreamAt++]));
			--room;
		}
		if (saveStreamAt == saveStream.size()) {
			saveStream.clear();
			saveStreamAt = 0;
		}
	}

	std::vector<uint8_t> Server::PermissionsEvent() const
	{
		std::vector<uint8_t> bytes = EventStart(EventType::Permissions, game ? game->RealTime : 0);
		Writer w(bytes);
		const uint8_t count = std::min<uint8_t>(config.seats, MaxSeats);
		w.U8(count);
		for (uint8_t seat = 0; seat < count; ++seat) {
			w.U8(game ? game->SeatPermissions(seat) : uint8_t(seat == Game::HostSeat ? SeatPermission::All : SeatPermission::Default));
		}
		return bytes;
	}

	void Server::AnnouncePermissions()
	{
		if (!game || game->GetSeatPermissions() == sentPermissions) return;
		sentPermissions = game->GetSeatPermissions();
		AddEvent(-1, PermissionsEvent());
	}

	void Server::AnnounceSequencerOffers()
	{
		// the GUI event (EF_SEQUENCER) the effect raised is the server's own: the seat owning the
		// actor is told, so its client opens the sequencer or contingency window (fork/CLIENT.md §10)
		std::map<ieDword, std::tuple<ResRef, ieDword, ieDword>> offers;
		for (const auto& entry : game->GetSequencerOffers()) {
			const auto offer = std::make_tuple(entry.second.source, entry.second.level, entry.second.param2);
			offers[entry.first] = offer;
			const auto known = announcedOffers.find(entry.first);
			if (known != announcedOffers.end() && known->second == offer) continue;
			const Actor* actor = game->GetActorByGlobalID(entry.first);
			const int seat = actor ? OwnerOf(actor) : -1;
			if (seat < 0) continue;
			std::vector<uint8_t> bytes = EventStart(EventType::SequencerOffer, game->RealTime);
			Writer w(bytes);
			w.U32(entry.first);
			w.U32(entry.second.level);
			w.U32(entry.second.param2);
			w.Name8(entry.second.source);
			AddEvent(seat, std::move(bytes));
		}
		announcedOffers = std::move(offers);
	}

	void Server::OpenDialogue()
	{
		// what the GUI does once a dialogue started (Interface::HandleGUIBehaviour): the opening
		// choice, a command for the next tick from the server's own seat (a headless server has
		// no GUI, and its clients only show the dialogue: fork/CLIENT.md §8)
		const GameControl* gc = core->GetGameControl();
		if (!gc || !gc->dialoghandler || !(gc->GetDialogueFlags() & DF_IN_DIALOG)) return;
		auto& vars = core->GetDictionary();
		if (int(vars.Get("DialogChoose", -3)) != -1) return;
		vars.Set("DialogChoose", -3);
		Command cmd(CommandVerb::DialogChoose);
		cmd.seat = ServerSeat;
		cmd.ints[0] = -1;
		cmd.ints[1] = int32_t(gc->dialoghandler->GetChoiceSerial());
		cmd.ints[2] = 1;
		accepted.push_back(std::move(cmd));
	}

	// --- a new game (fork/VALHALLA.md, "A new game") -----------------------------------------

	namespace {

		uint16_t SeatBit(int seat)
		{
			return seat >= 0 && seat < 16 ? uint16_t(1u << seat) : 0;
		}

		size_t PartyMax()
		{
			const int max = int(core->GetDictionary().Get("MaxPartySize", core->config.MaxPartySize));
			return size_t(std::max(1, std::min(max, 10)));
		}

		bool HasThroneOfBhaal()
		{
			return gamedata->Exists(ResRef("worldm25"), IE_WMP_CLASS_ID, true);
		}

		// the newest first (the one a session continues from), then by name, newest IDs first
		std::vector<std::string> NewestSaves()
		{
			std::vector<std::string> out;
			const path_t root = SaveFolderRoot();
			const std::string latest = ExtractFileFromPath(SaveGameIterator::LatestSaveFolder(root));
			if (!latest.empty() && latest.size() <= MaxSaveFolderName) out.push_back(latest);
			const std::set<std::string> all = SaveFolders(root);
			for (auto it = all.rbegin(); it != all.rend() && out.size() < MaxSessionSaves; ++it) {
				if (*it != latest && it->size() <= MaxSaveFolderName) out.push_back(*it);
			}
			return out;
		}

		void Mix(uint64_t& h, uint64_t value)
		{
			for (int i = 0; i < 8; ++i) {
				h ^= (value >> (8 * i)) & 0xFF;
				h *= 0x100000001B3ULL;
			}
		}

		bool Fail(std::string* why, const std::string& text)
		{
			if (why) *why = text;
			return false;
		}

	}

	const std::vector<SessionCharGen::Roll>& Server::Rolls(uint8_t seat) const
	{
		static const std::vector<SessionCharGen::Roll> none;
		return seat < rolls.size() ? rolls[seat] : none;
	}

	void Server::ResetSession()
	{
		rolls.assign(config.seats, {});
		rollSerial.assign(config.seats, 0);
		conversions.clear();
		conversions.resize(config.seats);
		conversionSerial.assign(config.seats, 0);
		pendingCharacters.clear();
		uploads.assign(config.seats, {});
	}

	void Server::StartLobby()
	{
		// no game: views are headers, the Session event says what the host may do
		sessionEvents = true;
		SetSessionSave(std::string(), std::string());
		hash = SessionHash();
		BuildViews();
		pendingEvents.clear();
		SessionChanged();
	}

	void Server::SessionChanged()
	{
		if (sessionEvents) sessionDirty = true;
	}

	void Server::FlushSession()
	{
		if (!sessionDirty) return;
		sessionDirty = false;
		++sessionSerial;
		AddEvent(-1, SessionEvent());
	}

	std::vector<uint8_t> Server::SessionEvent() const
	{
		std::vector<uint8_t> bytes = EventStart(EventType::Session, game ? game->RealTime : 0);
		Writer w(bytes);
		w.U8(uint8_t(phase));
		w.U8(uint8_t(campaign));
		w.U8(Game::HostSeat);
		uint16_t owners = 0;
		int partySize = 0;
		if (game) {
			partySize = std::min(game->GetPartySize(false), 255);
			for (int i = 0; i < partySize; ++i) {
				const Actor* pc = game->GetPC(size_t(i), false);
				if (pc) owners |= SeatBit(game->SeatOf(pc));
			}
		}
		uint16_t waiting = 0;
		for (const PendingCharacter& pending : pendingCharacters) {
			waiting |= SeatBit(pending.seat);
		}
		w.U8(uint8_t(partySize));
		w.U8(uint8_t(PartyMax()));
		w.U16(owners);
		w.U16(waiting);
		w.U32(sessionSerial);
		const std::vector<std::string> saves = phase == SessionPhase::Playing ? std::vector<std::string>() : NewestSaves();
		w.U8(uint8_t(saves.size()));
		for (const std::string& name : saves) {
			w.Text(name, MaxSaveFolderName, true);
		}
		// the seats whose characters were converted from ones made elsewhere (the lobby says so)
		uint16_t converted = 0;
		if (game) {
			for (int i = 0; i < partySize; ++i) {
				const Actor* pc = game->GetPC(size_t(i), false);
				if (pc && SessionCharGen::IsConverted(*pc)) converted |= SeatBit(game->SeatOf(pc));
			}
		}
		for (const PendingCharacter& pending : pendingCharacters) {
			if (pending.description.converted) converted |= SeatBit(pending.seat);
		}
		w.U16(converted);
		return bytes;
	}

	uint64_t Server::SessionHash() const
	{
		// the lobby's and character creation's state; a running game's is ComputeStateHash()'s alone
		uint64_t h = 0xCBF29CE484222325ULL;
		Mix(h, uint64_t(phase));
		Mix(h, uint64_t(campaign));
		if (game) Mix(h, ComputeStateHash(*game));
		for (size_t seat = 0; seat < rolls.size(); ++seat) {
			Mix(h, seat < rollSerial.size() ? rollSerial[seat] : 0);
			for (const SessionCharGen::Roll& roll : rolls[seat]) {
				for (int score : roll.scores) {
					Mix(h, uint64_t(score));
				}
				Mix(h, uint64_t(roll.strExtra));
			}
		}
		for (size_t seat = 0; seat < conversions.size(); ++seat) {
			Mix(h, seat < conversionSerial.size() ? conversionSerial[seat] : 0);
			if (!conversions[seat]) continue;
			for (int score : conversions[seat]->identity.abilities) {
				Mix(h, uint64_t(score));
			}
			Mix(h, uint64_t(conversions[seat]->identity.strExtra));
		}
		for (const SessionAssets::Staging& staging : uploads) {
			Mix(h, staging.digest);
		}
		for (const PendingCharacter& pending : pendingCharacters) {
			Mix(h, pending.seat);
			for (char c : SessionCharGen::Encode(pending.description)) {
				Mix(h, uint8_t(c));
			}
		}
		return h;
	}

	void Server::BuildLobbyView(uint8_t seat, std::vector<uint8_t>& out) const
	{
		// a version 2 header without areas or party: no game is shown yet
		out.clear();
		Writer w(out);
		w.U32(ViewMagic);
		w.U16(ViewVersion2);
		w.U16(uint16_t(ViewHeaderSize2));
		w.U32(0); // length, patched
		w.U32(game ? uint32_t(game->RealTime) : 0);
		w.U32(game ? uint32_t(game->GameTime) : 0);
		w.U64(hash);
		w.U8(seat);
		w.U8(uint8_t(ViewFlag::Paused));
		w.U8(0); // areas
		w.U8(0); // party
		w.U32(0); // gold
		w.U8(uint8_t(std::min(config.hostTicksPerSimTick, 255u)));
		w.U8(config.seats);
		w.U16(0); // sections
		w.U32(seat < lastSequence.size() ? lastSequence[seat] : 0);
		w.I16(0); // reputation
		w.U16(ActiveSeats());
		w.PatchU32(8, uint32_t(out.size()));
	}

	void Server::TakeSessionRequest(Command& cmd, std::vector<Command>& requests, RequestCounts& counts)
	{
		if (cmd.verb == CommandVerb::SaveGame || cmd.verb == CommandVerb::LoadGame) {
			if (counts.saves >= MaxSessionRequestsPerTick) {
				Reject(cmd.seat, 0, RejectReason::TooMany, "too many saves and loads at once");
				return;
			}
			++counts.saves;
		} else if (cmd.verb == CommandVerb::CharacterAsset) {
			size_t& count = counts.uploads[std::min<size_t>(cmd.seat, MaxSeats)];
			if (count >= MaxUploadChunksPerSeat) {
				Reject(cmd.seat, 0, RejectReason::TooMany, "too many parts of an upload at once");
				return;
			}
			++count;
		} else {
			size_t& count = counts.chargen[std::min<size_t>(cmd.seat, MaxSeats)];
			if (count >= MaxCharGenRequestsPerSeat) {
				Reject(cmd.seat, 0, RejectReason::TooMany, "too many character requests at once");
				return;
			}
			++count;
		}
		requests.push_back(std::move(cmd));
	}

	void Server::SessionTick()
	{
		applied.clear();
		std::vector<Command> requests = std::move(uploadParts);
		uploadParts.clear();
		RequestCounts counts;
		for (Command& cmd : accepted) {
			TakeSessionRequest(cmd, requests, counts);
		}
		accepted.clear();
		++simTicks;
		events.clear();
		if (!requests.empty()) RunSessionRequests(requests);
		if (!started) return;
		if (phase != SessionPhase::Playing || !game) {
			hash = SessionHash();
			BuildViews();
		}
		FlushSession();
		std::vector<OutEvent> out = std::move(events);
		out.insert(out.end(), std::make_move_iterator(pendingEvents.begin()), std::make_move_iterator(pendingEvents.end()));
		events = std::move(out);
		pendingEvents.clear();
		simEvents = 0;
		droppedEvents = 0;
		rejections.assign(config.seats, 0);
		DrainSaveStream();
	}

	bool Server::NewGameNow(const Command& cmd, std::string* why)
	{
		if (phase != SessionPhase::Lobby) return Fail(why, "a new game starts from the session's lobby");
		const bool tob = cmd.ints[0] == 1;
		const bool sod = cmd.ints[0] == 3;
		// Baldur's Gate: a BG:EE game is its own; an EET install has it as the campaign BG1
		const bool bg1Game = IsBaldursGateGame();
		const bool bg1 = cmd.ints[0] == 2 || (bg1Game && !sod);
		const bool hasToB = HasThroneOfBhaal();
		if (tob && !hasToB) return Fail(why, "this game has no Throne of Bhaal");
		if (cmd.ints[0] == 2 && !bg1Game && !Campaign::Has(ResRef("BG1"))) return Fail(why, "this game has no Baldur's Gate campaign");
		// Siege of Dragonspear: the campaign SOD (EET, or BG:EE with the DLC merged)
		if (sod && !Campaign::Has(ResRef("SOD"))) return Fail(why, "this game has no Siege of Dragonspear campaign");
		if (bg1Game && cmd.ints[0] == 1) return Fail(why, "this game has no Throne of Bhaal");
		// bg2's Start.py: the campaign's master script, Start2.NewSingle's play mode
		if (hasToB && !ApplyMasterScript(tob ? "BALDUR25,WORLDM25" : "BALDUR,WORLDMAP", why)) return false;
		// the campaign of campaign.2da (EET: BG1, SOD, SOA, TOB): its tables, world script and world map;
		// none in the vanilla games (an empty table)
		ResRef campaignName = "SOA";
		SessionCampaign chosen = SessionCampaign::ShadowsOfAmn;
		const char* title = "Shadows of Amn";
		if (tob) {
			campaignName = "TOB";
			chosen = SessionCampaign::ThroneOfBhaal;
			title = "Throne of Bhaal";
		} else if (sod) {
			campaignName = "SOD";
			chosen = SessionCampaign::SiegeOfDragonspear;
			title = "Siege of Dragonspear";
		} else if (bg1) {
			campaignName = "BG1";
			chosen = SessionCampaign::BaldursGate;
			title = "Baldur's Gate";
		}
		core->SelectCampaign(Campaign::Has(campaignName) ? campaignName : ResRef(), true);
		auto& vars = core->GetDictionary();
		vars.Set("PlayMode", tob ? 2 : 0);
		vars.Set("oldgame", tob ? 0 : 1);
		// GemRB.LoadGame (None): the game's starting state, its rolls from the session's seed
		core->CloseCurrentStore();
		core->StopGameControl();
		core->SetGame(nullptr);
		core->SetDeterministicMode(true, config.seed);
		if (!core->TryLoadGame(nullptr, GAMVersion::GemRB) || !core->GetGame()) {
			game = nullptr;
			return Fail(why, "cannot load the game's starting state (its default .gam and world map)");
		}
		game = core->GetGame();
		core->SetDeterministicMode(true, config.seed);
		// the host's 5e game options (rules-spec 7b), chosen in the lobby
		if (!cmd.text.empty() && game->rules5e.loaded) {
			FifthEditionRules::HostOptions options = game->options5e;
			if (options.Decode(cmd.text)) game->SetHostOptions5e(options);
		}
		SetupQueue();
		phase = SessionPhase::CharGen;
		campaign = chosen;
		ResetSession();
		SetSessionSave(std::string(), std::string());
		notes.push_back(fmt::format("a new {} game at tick {}: the seats create their characters", title, simTicks));
		SessionChanged();
		return true;
	}

	bool Server::StartGameNow(std::string* why)
	{
		if (phase != SessionPhase::CharGen || !game) return Fail(why, "no new game is being set up");
		if (!game->FindPC(1)) return Fail(why, "the host's character (the protagonist) is not made yet");
		CreatePending();
		// GemRB.EnterGame, then what EF_EXPANSION and CharGenEnd.RunGame's postSetup do
		if (!core->EnterGame()) return Fail(why, "cannot enter the new game (its starting area cannot be loaded)");
		core->StartGameControl();
		const SessionCharGen::Campaign c = CharGenCampaign(campaign);
		SessionCharGen::EnterNewGame(*game, c);
		game->SetPaused(false);
		core->SetPause(PauseState::Off, PF_QUIET | PF_FORCED);
		phase = SessionPhase::Playing;
		pendingEvents.clear();
		hash = ComputeStateHash(*game);
		BuildViews();
		pendingEvents.clear(); // no AreaChange for the first view
		// the session's first save: every seat loads it (the save channel), a later session continues from it
		Command save(CommandVerb::SaveGame);
		save.seat = ServerSeat;
		save.text = "Session Start";
		std::string folder;
		std::string saveWhy;
		if (!SaveNow(save, &folder, &saveWhy)) {
			notes.push_back(fmt::format("the new game at tick {} could not be saved for the seats: {}", simTicks, saveWhy));
		} else {
			++savesDone;
			WriteLatestMarker(folder);
			const path_t path = PathJoin(SaveFolderRoot(), folder);
			SetSessionSave(path, SaveGameIterator::MasterScriptFor(SaveGameIterator::ReadFolderInfo(path)));
			SendSessionSave(-1);
			notes.push_back(fmt::format("the new game started at tick {} with {} characters (game state 0x{:016X}); saved as {}", simTicks, game->GetPartySize(false), hash, folder));
		}
		SessionChanged();
		return true;
	}

	bool Server::RollNow(const Command& cmd, std::string* why)
	{
		if (phase == SessionPhase::Lobby || !game) return Fail(why, "no game to roll a character for");
		const uint8_t seat = cmd.seat < config.seats ? cmd.seat : Game::HostSeat;
		const size_t comma = cmd.text.find(',');
		if (comma == std::string::npos || cmd.text.find(',', comma + 1) != std::string::npos) return Fail(why, "a roll names RACE,CLASS");
		SessionCharGen::Limits limits;
		if (!SessionCharGen::AbilityLimits(cmd.text.substr(0, comma), cmd.text.substr(comma + 1), cmd.ints[0], limits, why)) return false;
		// GUICG4.RollPress, from the simulation's RNG (the replicas roll alike)
		const SessionCharGen::Roll roll = SessionCharGen::RollAbilities(limits);
		std::vector<SessionCharGen::Roll>& list = rolls[seat];
		list.push_back(roll);
		if (list.size() > SessionCharGen::MaxRolls) list.erase(list.begin());
		const uint32_t serial = ++rollSerial[seat];
		std::vector<uint8_t> bytes = EventStart(EventType::AbilityRoll, game->RealTime);
		Writer w(bytes);
		w.U32(serial);
		for (int score : roll.scores) {
			w.U8(uint8_t(std::max(0, std::min(score, 255))));
		}
		w.U8(uint8_t(std::max(0, std::min(roll.strExtra, 255))));
		w.U16(uint16_t(std::max(0, std::min(roll.total, 0xFFFF))));
		AddEvent(seat, std::move(bytes));
		return true;
	}

	bool Server::ConvertNow(const Command& cmd, std::string* why)
	{
		if (phase == SessionPhase::Lobby || !game) return Fail(why, "no game to import a character into");
		const uint8_t seat = cmd.seat < config.seats ? cmd.seat : Game::HostSeat;
		if (seat >= conversions.size()) return Fail(why, "no such seat");
		// the file: the server's own copy of the game's folder, or the seat's upload (never the client's scores)
		const auto* sentFiles = seat < uploads.size() ? &uploads[seat].characters : nullptr;
		const std::vector<uint8_t>* sent = nullptr;
		if (sentFiles) {
			for (const auto& upload : *sentFiles) {
				if (upload.first.size() == cmd.text.size() &&
				    std::equal(upload.first.begin(), upload.first.end(), cmd.text.begin(), [](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); })) {
					sent = &upload.second;
				}
			}
		}
		const uint32_t serial = ++conversionSerial[seat];
		std::vector<uint8_t> bytes = EventStart(EventType::ImportConversion, game->RealTime);
		Writer w(bytes);
		w.U32(serial);
		SessionCharGen::Description file;
		std::string reason;
		std::unique_ptr<SessionCharGen::Conversion> made;
		uint8_t kind = 2;
		if (!SessionCharGen::ReadCharacterFile(cmd.text, file, &reason, sent)) {
			kind = 2;
		} else if (!SessionCharGen::NeedsConversion(file)) {
			kind = 1;
		} else {
			made = std::make_unique<SessionCharGen::Conversion>();
			kind = SessionCharGen::ConvertImport(file, CharGenCampaign(campaign), *made, &reason) ? 0 : 2;
			if (kind != 0) made.reset();
		}
		conversions[seat] = std::move(made);
		w.U8(kind);
		w.Text(cmd.text, SessionCharGen::MaxImportName, true);
		const SessionCharGen::Conversion* c = conversions[seat].get();
		w.Text(c ? c->identity.race : std::string(), 32, true);
		w.U16(uint16_t(c ? std::max(0, std::min(c->identity.kit, 0xFFFF)) : 0));
		for (size_t i = 0; i < 6; ++i) {
			w.U8(uint8_t(c ? std::max(0, std::min(c->identity.abilities[i], 255)) : 0));
		}
		w.U8(uint8_t(c ? std::max(0, std::min(c->identity.strExtra, 100)) : 0));
		w.Text(c ? Chargen5e::EncodeChoice(c->identity.background) : std::string(), 64, true);
		w.Text(c ? c->summary : reason, SessionCharGen::MaxConversionSummary);
		AddEvent(seat, std::move(bytes));
		if (c) notes.push_back(fmt::format("seat {}'s import {} converted at tick {}", seat, cmd.text, simTicks));
		SessionChanged();
		return true;
	}

	bool Server::CharacterNow(const Command& cmd, std::string* why)
	{
		if (phase == SessionPhase::Lobby || !game) return Fail(why, "no game to create a character in");
		sessionEvents = true; // the seats hear of the party's new members from now on
		SessionCharGen::Description description;
		if (!SessionCharGen::Decode(cmd.text, description, why)) return false;
		const uint8_t seat = cmd.seat < config.seats ? cmd.seat : Game::HostSeat;
		const bool host = seat == Game::HostSeat;
		// a player makes one character; the host may fill the party's other places too
		if (!host) {
			for (int i = 0; i < game->GetPartySize(false); ++i) {
				if (game->SeatOf(game->GetPC(size_t(i), false)) == seat) return Fail(why, "this seat has a character already");
			}
			for (const PendingCharacter& pending : pendingCharacters) {
				if (pending.seat == seat) return Fail(why, "this seat's character waits for the protagonist already");
			}
		}
		// the seat's own portrait and voice set, uploaded before (SessionAssets): into the cache
		std::vector<std::string> installed;
		if (!InstallAssets(seat, description, installed, why)) return false;
		const auto undo = [&installed]() {
			for (const std::string& file : installed) {
				core->GetCache().Remove(file);
			}
			return false;
		};
		const SessionCharGen::Campaign c = CharGenCampaign(campaign);
		// an import of a file the seat picked reads the one it sent (SessionAssets::Kind::CharacterFile)
		const auto* sentFiles = seat < uploads.size() ? &uploads[seat].characters : nullptr;
		const SessionCharGen::Conversion* conversion = seat < conversions.size() ? conversions[seat].get() : nullptr;
		if (!SessionCharGen::Validate(description, c, rolls[seat], why, sentFiles, conversion)) return undo();
		if (game->GetPartySize(false) == 0) {
			if (!host) {
				// the protagonist is the host's: this one joins after it
				if (phase != SessionPhase::CharGen) return Fail(why, "the party has no protagonist") || undo();
				if (1 + pendingCharacters.size() >= PartyMax()) return Fail(why, "the party is full") || undo();
				pendingCharacters.push_back({ seat, description });
			} else {
				if (!CreateNow(seat, description, why)) return undo();
				CreatePending();
			}
		} else if (!CreateNow(seat, description, why)) {
			return undo();
		}
		rolls[seat].clear();
		if (seat < conversions.size()) conversions[seat].reset();
		// every seat shows the character with its portrait (and a joiner gets them: SetSeatActive)
		if (!installed.empty()) StreamAssets(-1, installed);
		SessionChanged();
		return true;
	}

	// --- a player's own portrait and voice set (fork/VALHALLA.md, "Portraits and voice sets") ------

	void Server::UploadNow(const Command& cmd)
	{
		const uint8_t seat = cmd.seat < config.seats ? cmd.seat : Game::HostSeat;
		if (seat >= uploads.size()) return;
		std::string done;
		std::string why;
		if (!SessionAssets::TakeChunk(uploads[seat], cmd.ints[0], cmd.ints[1], cmd.ints[2], cmd.ints[3], cmd.text, &done, &why)) {
			notes.push_back(fmt::format("seat {}'s upload refused at tick {}: {}", seat, simTicks, why));
			Reject(cmd.seat, 0, RejectReason::Refused, "your upload was refused: " + why);
			return;
		}
		if (!done.empty()) notes.push_back(fmt::format("seat {} uploaded {} at tick {}", seat, done, simTicks));
	}

	bool Server::InstallAssets(uint8_t seat, const SessionCharGen::Description& d, std::vector<std::string>& installed, std::string* why)
	{
		CacheDir& cache = core->GetCache();
		const auto lower = [](std::string text) {
			std::transform(text.begin(), text.end(), text.begin(), [](char ch) { return char(std::tolower(uint8_t(ch))); });
			return text;
		};
		const auto write = [&](const std::string& file, const std::vector<uint8_t>& bytes) {
			std::unique_ptr<DataStream> out { cache.Create(file) };
			if (!out || out->Write(bytes.data(), bytes.size()) != static_cast<strret_t>(bytes.size())) {
				cache.Remove(file);
				return false;
			}
			installed.push_back(file);
			return true;
		};
		const SessionAssets::Staging* staged = seat < uploads.size() ? &uploads[seat] : nullptr;
		const std::pair<const ResRef*, char> portraits[2] = { { &d.portraitLarge, 'l' }, { &d.portraitSmall, 's' } };
		for (const auto& portrait : portraits) {
			const std::string name = lower(portrait.first->c_str());
			if (!SessionAssets::IsPortraitName(name)) continue;
			if (name.back() != portrait.second) return Fail(why, "an uploaded portrait in the wrong place");
			const std::string file = name + ".bmp";
			const auto at = staged ? staged->portraits.find(name) : decltype(staged->portraits.end())();
			const bool arrived = staged && at != staged->portraits.end();
			if (cache.Exists(file)) {
				// the same content has the same name; another with it (24 bits) is refused
				if (!arrived) continue;
				std::vector<uint8_t> kept;
				std::unique_ptr<DataStream> in { cache.OpenRead(file) };
				if (in && in->Size() == at->second.size()) {
					kept.resize(at->second.size());
					in->Read(kept.data(), kept.size());
				}
				if (kept != at->second) return Fail(why, "another portrait has this one's name: choose another");
				continue;
			}
			if (!arrived) return Fail(why, "your portrait has not arrived");
			if (!write(file, at->second)) return Fail(why, "the portrait cannot be kept");
		}
		const std::string sound = lower(d.sound);
		if (SessionAssets::IsVoiceSetName(sound)) {
			const auto at = staged ? staged->voiceSets.find(sound) : decltype(staged->voiceSets.end())();
			if (staged && at != staged->voiceSets.end()) {
				for (const auto& clip : at->second) {
					const std::string file = sound + std::string(1, clip.first) + ".wav";
					if (!cache.Exists(file) && !write(file, clip.second)) return Fail(why, "the voice set cannot be kept");
				}
			} else {
				const std::vector<path_t> files = cache.List();
				const bool kept = std::any_of(files.begin(), files.end(), [&](const path_t& file) {
					return SessionAssets::IsAssetFile(file) && lower(file.substr(0, 7)) == sound && lower(file.substr(9)) == "wav";
				});
				if (!kept) return Fail(why, "your voice set has not arrived");
			}
		}
		return true;
	}

	std::vector<std::string> Server::AssetFiles() const
	{
		std::vector<std::string> out;
		for (const path_t& file : core->GetCache().List()) {
			if (SessionAssets::IsAssetFile(file)) out.push_back(file);
		}
		std::sort(out.begin(), out.end());
		return out;
	}

	bool Server::StreamAssets(int seat, const std::vector<std::string>& files)
	{
		std::vector<std::vector<uint8_t>> contents;
		std::vector<std::string> names;
		size_t total = 0;
		for (const std::string& file : files) {
			std::unique_ptr<DataStream> in { core->GetCache().OpenRead(file) };
			if (!in || in->Size() > SessionAssets::MaxPortrait || in->Size() > MaxSaveTransfer - total || names.size() >= MaxSaveFiles) continue;
			std::vector<uint8_t> bytes(in->Size());
			if (in->Read(bytes.data(), bytes.size()) != static_cast<strret_t>(bytes.size())) continue;
			total += bytes.size();
			names.push_back(file);
			contents.push_back(std::move(bytes));
		}
		if (names.empty()) return false;
		std::string why;
		if (!StreamFiles(seat, "assets", std::string(), SaveAction::Assets, names, contents, total, &why)) {
			notes.push_back(fmt::format("the uploaded files could not be sent: {}", why));
			return false;
		}
		return true;
	}

	bool Server::CreateNow(uint8_t seat, const SessionCharGen::Description& description, std::string* why)
	{
		const size_t max = PartyMax();
		if (size_t(game->GetPartySize(false)) >= max) return Fail(why, "the party is full");
		unsigned int slot = 1;
		while (slot <= max && game->FindPC(slot)) {
			++slot;
		}
		if (slot > max) return Fail(why, "the party is full");
		const SessionCharGen::Campaign c = CharGenCampaign(campaign);
		Actor* pc = SessionCharGen::Create(*game, description, slot, c, why);
		if (!pc) return false;
		if (phase == SessionPhase::Playing) {
			// a character made in a running game joins beside the protagonist
			const Actor* protagonist = nullptr;
			for (int i = 0; i < game->GetPartySize(false) && !protagonist; ++i) {
				const Actor* other = game->GetPC(size_t(i), false);
				if (other && other != pc && other->GetCurrentArea()) protagonist = other;
			}
			Map* map = protagonist ? protagonist->GetCurrentArea() : game->GetCurrentArea();
			if (map) {
				pc->AreaName = map->GetScriptRef();
				map->AddActor(pc, true);
				pc->SetPosition(protagonist ? protagonist->Pos : pc->Pos, true, Size(4, 4));
			}
			SessionCharGen::FinishCharacter(*game, *pc, c);
			// the campaign's experience, as the others got at the start: it levels up in the game
			SessionCharGen::GrantStartExperience(*game, *pc, c);
		}
		// the host's unless a player in the session made it
		if (seat != Game::HostSeat && seat < config.seats && active[seat]) game->AssignSeat(pc->GetGlobalID(), seat);
		detailDirty.push_back(pc->GetGlobalID());
		notes.push_back(fmt::format("seat {} created {} in party slot {} at tick {}", seat, description.name, slot, simTicks));
		return true;
	}

	void Server::CreatePending()
	{
		std::vector<PendingCharacter> waiting = std::move(pendingCharacters);
		pendingCharacters.clear();
		for (const PendingCharacter& pending : waiting) {
			std::string why;
			if (!CreateNow(pending.seat, pending.description, &why)) {
				notes.push_back(fmt::format("the character of seat {} could not join: {}", pending.seat, why));
				Reject(pending.seat, 0, RejectReason::Refused, "your character could not join: " + why);
			}
		}
	}

	// --- views -------------------------------------------------------------------------------

	std::vector<Map*> Server::SeatAreas(uint8_t seat) const
	{
		std::vector<Map*> areas;
		const Actor* camera = FirstOwnedOrFirst(*game, seat);
		Map* first = camera ? camera->GetCurrentArea() : game->GetCurrentArea();
		if (first) areas.push_back(first);
		for (int i = 0; i < game->GetPartySize(false); ++i) {
			const Actor* pc = game->GetPC(size_t(i), false);
			Map* map = pc ? pc->GetCurrentArea() : nullptr;
			if (map && std::find(areas.begin(), areas.end(), map) == areas.end()) areas.push_back(map);
		}
		return areas;
	}

	const std::vector<uint8_t>& Server::View(uint8_t seat) const
	{
		static const std::vector<uint8_t> none;
		return seat < views.size() ? views[seat] : none;
	}

	void Server::BuildViews()
	{
		views.resize(config.seats);
		if (phase != SessionPhase::Playing || !game) {
			for (uint8_t seat = 0; seat < config.seats; ++seat) {
				BuildLobbyView(seat, views[seat]);
			}
			return;
		}
		for (uint8_t seat = 0; seat < config.seats; ++seat) {
			BuildView(seat, views[seat]);
			const std::vector<Map*> areas = SeatAreas(seat);
			const ResRef camera = areas.empty() ? ResRef() : areas[0]->GetScriptRef();
			if (camera != cameraAreas[seat]) {
				std::vector<uint8_t> bytes = EventStart(EventType::AreaChange, game->RealTime);
				Writer w(bytes);
				w.Name8(cameraAreas[seat]);
				w.Name8(camera);
				AddEvent(seat, std::move(bytes));
				cameraAreas[seat] = camera;
			}
		}
	}

	void Server::BuildView(uint8_t seat, std::vector<uint8_t>& out) const
	{
		if (config.viewVersion == ViewVersion2) {
			BuildViewV2(seat, out);
			return;
		}
		out.clear();
		Writer w(out);
		const std::vector<Map*> areas = SeatAreas(seat);
		const int partySize = std::min(game->GetPartySize(false), 255);
		const GameControl* gc = core->GetGameControl();

		uint8_t flags = 0;
		if (game->IsPaused()) flags |= uint8_t(ViewFlag::Paused);
		if (game->InCutscene()) flags |= uint8_t(ViewFlag::Cutscene);
		if (gc && gc->InDialog()) flags |= uint8_t(ViewFlag::Dialogue);

		// header
		w.U32(ViewMagic);
		w.U16(ViewVersion);
		w.U16(uint16_t(ViewHeaderSize));
		w.U32(0); // length, patched
		w.U32(game->RealTime);
		w.U32(game->GameTime);
		w.U64(hash);
		w.U8(seat);
		w.U8(flags); // truncation patched
		w.U8(0); // area count, patched
		w.U8(uint8_t(partySize));
		w.U32(game->PartyGold);
		w.U8(uint8_t(std::min(config.hostTicksPerSimTick, 255u)));
		w.U8(config.seats);
		w.U16(ActiveSeats());

		// the party (always complete: at most 255 × 16 bytes, well inside the smallest view_max)
		for (int i = 0; i < partySize; ++i) {
			const Actor* pc = game->GetPC(size_t(i), false);
			const Map* map = pc ? pc->GetCurrentArea() : nullptr;
			const int owner = OwnerOf(pc);
			auto where = std::find(areas.begin(), areas.end(), map);
			uint8_t pcFlags = 0;
			if (owner == seat) pcFlags |= uint8_t(ActorFlag::Owned);
			if (pc && pc->IsSelected()) pcFlags |= uint8_t(ActorFlag::Selected);
			w.U32(pc ? pc->GetGlobalID() : 0);
			w.U8(uint8_t(i));
			w.U8(owner < 0 ? 255 : uint8_t(owner));
			w.U8(pcFlags);
			w.U8(where == areas.end() ? 255 : uint8_t(where - areas.begin()));
			w.Name8(map ? map->GetScriptRef() : ResRef());
		}

		bool truncated = out.size() > config.viewMax;
		const auto fits = [&](size_t record) {
			if (out.size() + record <= config.viewMax) return true;
			truncated = true;
			return false;
		};

		uint8_t areaCount = 0;
		for (const Map* map : areas) {
			if (areaCount == 255 || !fits(ViewAreaHeaderSize)) break;
			++areaCount;
			const size_t at = w.Size();
			w.Name8(map->GetScriptRef());
			w.U16(0);
			w.U16(0);
			w.U16(0);
			w.U16(0);

			uint16_t actors = 0;
			for (const Actor* actor : map->GetAllActors()) {
				if (actors == 0xFFFF || !fits(ViewActorSize)) break;
				const ieDword state = actor->GetStat(IE_STATE_ID);
				uint8_t actorFlags = 0;
				if (actor->InParty) actorFlags |= uint8_t(ActorFlag::InParty);
				if (actor->IsSelected()) actorFlags |= uint8_t(ActorFlag::Selected);
				if (actor->InParty && OwnerOf(actor) == seat) actorFlags |= uint8_t(ActorFlag::Owned);
				if (state & STATE_DEAD) actorFlags |= uint8_t(ActorFlag::Dead);
				if (actor->IsInMovingStance()) actorFlags |= uint8_t(ActorFlag::Moving);
				w.U32(actor->GetGlobalID());
				w.I32(actor->Pos.x);
				w.I32(actor->Pos.y);
				w.U8(uint8_t(actor->GetOrientation()));
				w.U8(actor->GetStance());
				w.U16(uint16_t(actor->GetStat(IE_ANIMATION_ID)));
				w.I32(int32_t(actor->GetStat(IE_HITPOINTS)));
				w.I32(int32_t(actor->GetStat(IE_MAXHITPOINTS)));
				w.U32(state);
				w.U32(uint32_t(actor->ShortStrRef));
				w.U8(uint8_t(actor->GetStat(IE_EA)));
				w.U8(actor->InParty ? uint8_t(actor->InParty - 1) : 255);
				w.U8(actorFlags);
				w.U8(0);
				w.U32(actor->GetStanceTicks());
				++actors;
			}

			uint16_t doors = 0;
			uint16_t containers = 0;
			const TileMap* tiles = map->GetTileMap();
			if (tiles) {
				const auto& doorList = tiles->GetDoors();
				for (size_t i = 0; i < doorList.size() && i < 0xFFFF; ++i) {
					if (!fits(ViewDoorSize)) break;
					const Door* door = doorList[i].get();
					w.U32(door->GetGlobalID());
					w.U16(uint16_t(i));
					w.U8(door->IsOpen() ? 1 : 0);
					w.U8(0);
					w.U32(door->Flags);
					++doors;
				}
				const auto& containerList = tiles->GetContainers();
				for (size_t i = 0; i < containerList.size() && i < 0xFFFF; ++i) {
					if (!fits(ViewContainerSize)) break;
					const Container* box = containerList[i].get();
					w.U32(box->GetGlobalID());
					w.U16(uint16_t(i));
					w.U16(box->containerType);
					w.I32(box->Pos.x);
					w.I32(box->Pos.y);
					w.U32(box->Flags);
					w.U16(uint16_t(std::min(box->inventory.GetSlotCount(), 0xFFFF)));
					w.U16(0);
					++containers;
				}
			}

			uint16_t projectiles = 0;
			proIterator iter;
			map->GetProjectileCount(iter);
			while (const Projectile* pro = map->GetNextProjectile(iter)) {
				++iter;
				if (projectiles == 0xFFFF || !fits(ViewProjectileSize)) break;
				w.Name8(pro->GetName());
				w.U16(pro->GetType());
				w.U8(uint8_t(pro->GetOrientation()));
				w.U8(0);
				w.U32(pro->GetCaster());
				w.U32(pro->GetTargetID());
				w.I32(pro->GetPos().x);
				w.I32(pro->GetPos().y);
				w.I32(pro->GetZPos());
				w.I32(pro->GetDestination().x);
				w.I32(pro->GetDestination().y);
				++projectiles;
			}

			w.PatchU16(at + 8, actors);
			w.PatchU16(at + 10, doors);
			w.PatchU16(at + 12, containers);
			w.PatchU16(at + 14, projectiles);
		}

		if (truncated) flags |= uint8_t(ViewFlag::Truncated);
		w.PatchU32(8, uint32_t(out.size()));
		w.PatchU8(29, flags);
		w.PatchU8(30, areaCount);
	}

}
}
