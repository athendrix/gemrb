// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The Valhalla session server (fork/VALHALLA.md): see ValhallaServer.h.

#include "ValhallaServer.h"

#include "ie_stats.h"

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
#include <fmt/format.h>
#include <memory>
#include <set>
#include <utility>

namespace GemRB {
namespace Valhalla {

	namespace {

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

		const Actor* FirstOwnedOrFirst(const Game& game, const std::map<ieDword, uint8_t>& owners, uint8_t seat)
		{
			const Actor* first = nullptr;
			for (int i = 0; i < game.GetPartySize(false); ++i) {
				const Actor* pc = game.GetPC(size_t(i), false);
				if (!pc) continue;
				if (!first) first = pc;
				auto it = owners.find(pc->GetGlobalID());
				if (it != owners.end() && it->second == seat) return pc;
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
		// a real game starts from a savegame folder (fork/VALHALLA.md, "A real game"): there is
		// no character generation in a session; ValhallaMasterScript is what the start screen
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
		// game's runes, fork/VALHALLA.md "Saves"); ValhallaMasterScript = auto: the one for that save
		if (save == "auto") {
			const path_t saves = PathJoin(core->config.SavePath, "save");
			save = SaveGameIterator::LatestSaveFolder(saves);
			if (!save.empty()) {
				Log(MESSAGE, "Valhalla", "starting from the savegame {}", save);
			} else if (core->config.GameType != "demo") {
				// no character generation in a session: a real game needs a save to start from
				if (error) *error = fmt::format("no savegame to start from in {} (add a save rune or copy one into the save layer, fork/VALHALLA.md \"Saves\")", saves);
				return false;
			} // else the demo's new game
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

		game = nullptr;
		if (config.demoParty) {
			game = SimHarness::LoadDemoGame();
		} else {
			game = core->GetGame();
		}
		if (!game) {
			if (error) *error = "could not load the game";
			return false;
		}

		hash = 0;
		simTicks = 0;
		hostTicks = 0;
		owners.clear();
		accepted.clear();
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

		CommandQueue& queue = game->GetCommandQueue();
		// every player seat is a peer: CheckPeerCommand() runs again when commands apply
		queue.hostSeat = config.hostSeat;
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

		AssignOwners();
		hash = ComputeStateHash(*game);
		cameraAreas.assign(config.seats, ResRef());
		BuildViews();
		pendingEvents.clear(); // no AreaChange for the first view
		return true;
	}

	void Server::AssignOwners()
	{
		// party members nobody owns yet go round-robin by party slot (deterministic)
		for (int i = 0; i < game->GetPartySize(false); ++i) {
			const Actor* pc = game->GetPC(size_t(i), false);
			if (!pc) continue;
			owners.emplace(pc->GetGlobalID(), uint8_t(i % config.seats));
		}
	}

	void Server::SetOwner(const Actor* actor, uint8_t seat)
	{
		if (actor && seat < config.seats) owners[actor->GetGlobalID()] = seat;
	}

	int Server::OwnerOf(const Actor* actor) const
	{
		if (!actor || !actor->InParty) return -1;
		auto it = owners.find(actor->GetGlobalID());
		return it == owners.end() ? -1 : it->second;
	}

	bool Server::OwnsActorID(ieDword id, uint8_t seat, std::string* why) const
	{
		const Actor* actor = game->GetActorByGlobalID(id);
		if (!actor) {
			*why = fmt::format("no actor {}", id);
			return false;
		}
		if (actor->InParty) {
			if (OwnerOf(actor) == seat) return true;
			*why = fmt::format("actor {} belongs to another seat", id);
			return false;
		}
		// charmed creatures and summons answer to every seat
		if (actor->GetStat(IE_EA) <= EA_CHARMED) return true;
		*why = fmt::format("actor {} is not under the players' control", id);
		return false;
	}

	bool Server::CheckOwnership(const Command& cmd, uint8_t seat, std::string* why) const
	{
		for (ieDword id : cmd.actors) {
			if (!OwnsActorID(id, seat, why)) return false;
		}
		switch (cmd.verb) {
			case CommandVerb::DropItem:
				// the party member handing the item over
				if (cmd.target && !OwnsActorID(cmd.target, seat, why)) return false;
				break;
			case CommandVerb::SwapPCs:
				for (int i = 0; i < 2; ++i) {
					const int slot = cmd.ints[size_t(i)];
					const Actor* pc = slot >= 0 && slot < game->GetPartySize(false) ? game->GetPC(size_t(slot), false) : nullptr;
					if (!pc || OwnerOf(pc) != seat) {
						*why = fmt::format("party slot {} is not this seat's", slot);
						return false;
					}
				}
				break;
			case CommandVerb::Batch:
				{
					std::vector<uint8_t> bytes(cmd.text.begin(), cmd.text.end());
					std::vector<Command> parts;
					if (!DeserializeCommands(bytes, parts)) {
						*why = "malformed batch";
						return false;
					}
					for (const Command& part : parts) {
						if (part.verb == CommandVerb::Batch) {
							*why = "nested batch";
							return false;
						}
						if (!CheckOwnership(part, seat, why)) return false;
					}
					break;
				}
			default:
				break;
		}
		return true;
	}

	SubmitResult Server::Submit(uint8_t seat, const uint8_t* data, size_t length)
	{
		SubmitResult result;
		if (!game || seat >= config.seats) {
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
			cmd.tick = game->RealTime;
			cmd.sequence = 0; // stamped when queued
			std::string why;
			if (!CheckOwnership(cmd, seat, &why)) {
				Reject(seat, i, RejectReason::NotOwner, why);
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
		if (!game) return false;
		const bool run = hostTicks % config.hostTicksPerSimTick == 0;
		++hostTicks;
		if (run) SimTick();
		return run;
	}

	void Server::SimTick()
	{
		if (!game) return;
		applied.clear();
		// in arrival order; the queue applies them by (tick, seat, sequence); saves and loads
		// are the session's, run once the tick is done
		std::vector<Command> requests;
		for (Command& cmd : accepted) {
			if (cmd.verb == CommandVerb::SaveGame || cmd.verb == CommandVerb::LoadGame) {
				if (requests.size() < MaxSessionRequestsPerTick) {
					requests.push_back(std::move(cmd));
				} else {
					Reject(cmd.seat, 0, RejectReason::TooMany, "too many saves and loads at once");
				}
				continue;
			}
			SimHarness::InsertNow(game, std::move(cmd));
		}
		accepted.clear();

		if (config.autoUnpause) {
			SimHarness::Tick(game);
		} else {
			game->SimulationTick();
		}
		++simTicks;

		AssignOwners();
		OpenDialogue();
		AnnounceSequencerOffers();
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
			if (cmd.verb == CommandVerb::SaveGame) {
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
					if (!game) return; // nothing left to play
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
		if (!Start(cfg, why)) return false;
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

	// --- views -------------------------------------------------------------------------------

	std::vector<Map*> Server::SeatAreas(uint8_t seat) const
	{
		std::vector<Map*> areas;
		const Actor* camera = FirstOwnedOrFirst(*game, owners, seat);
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
		w.U16(0);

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
