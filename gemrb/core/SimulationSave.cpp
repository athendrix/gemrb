// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "SimulationSave.h"

#include "ie_stats.h"

#include "Command.h"
#include "Determinism.h"
#include "Game.h"
#include "GameData.h"
#include "GlobalTimer.h"
#include "Interface.h"
#include "Item.h"
#include "Map.h"
#include "RNG.h"
#include "SaveGameIterator.h"
#include "TileMap.h"

#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"
#include "Scriptable/Door.h"
#include "Scriptable/InfoPoint.h"
#include "Streams/FileStream.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace GemRB {
namespace SimulationSave {

	namespace {

		constexpr size_t V1Size = 76;
		// a sidecar from another machine: read whole, so bounded
		constexpr size_t MaxFileSize = 64u << 20;
		constexpr uint32_t FlagDeterministic = 1;

		class Writer {
		public:
			void U32(uint32_t value)
			{
				for (int i = 0; i < 4; ++i) {
					bytes.push_back(uint8_t(value >> (8 * i)));
				}
			}
			void U64(uint64_t value)
			{
				U32(uint32_t(value));
				U32(uint32_t(value >> 32));
			}
			void Name(const char* str, size_t length)
			{
				U32(uint32_t(length));
				bytes.insert(bytes.end(), str, str + length);
			}
			/** Starts a tagged chunk; returns where its size goes, for EndChunk(). */
			size_t BeginChunk(const char tag[4])
			{
				bytes.insert(bytes.end(), tag, tag + 4);
				size_t at = bytes.size();
				U32(0);
				return at;
			}
			void EndChunk(size_t at)
			{
				const uint32_t size = uint32_t(bytes.size() - at - 4);
				for (int i = 0; i < 4; ++i) {
					bytes[at + i] = uint8_t(size >> (8 * i));
				}
			}
			std::vector<uint8_t> bytes;
		};

		// the per-actor state that waits for Commit(), when the area's actors exist
		struct ActorClock {
			std::string name;
			ieDword stanceTicks = 0;
		};

		// the scripting clocks of a scriptable: when its scripts run and what they wait for
		struct ScriptClock {
			std::string name;
			ieDword ticks = 0;
			ieDword adjustedTicks = 0;
			ieDword scriptTicks = 0;
			ieDword idleTicks = 0;
			uint64_t wait = 0;
			std::map<ieDword, ieDword> timers;
		};

		// the RNG state Apply() restored, waiting for Commit()
		struct Pending {
			const Game* game = nullptr;
			RNG::State state {};
			bool hasOptions = false;
			std::map<ieDword, ActorClock> actorClocks; // by global ID
			std::map<ieDword, ScriptClock> scriptClocks; // by global ID
			std::map<ieDword, std::pair<std::string, ActorCombat5e>> combat5e; // by global ID: scripting name, state
			// by global ID: scripting name, class feature state (metamagic, pools; C5EF)
			std::map<ieDword, std::pair<std::string, std::pair<uint8_t, std::map<ResRef, uint8_t>>>> features5e;
		};
		Pending pending;

		// a saved turn-based fight (TBST), resolved in Commit() when the area actors exist: each
		// combatant by party slot or by area, scripting name and its rank among the area's actors of
		// that name (global IDs are not kept outside deterministic mode)
		struct TurnLocator {
			uint8_t list = 0; // 0 a party slot, 1 an area actor
			uint32_t index = 0; // the party slot, or the rank among the area's non-party actors of that name
			std::string area;
			std::string name;
			TurnCombatant5e combatant;
		};
		struct PendingTurn {
			const Game* game = nullptr;
			TurnBasedState5e state; // without its order
			std::vector<TurnLocator> order;
		};
		PendingTurn pendingTurn;

		// bounds-checked: reading past the end gives zeros and marks the reader failed
		class Reader {
		public:
			Reader(const uint8_t* data, size_t size) noexcept
				: data(data), size(size) {}
			uint32_t U32() noexcept
			{
				if (pos > size || size - pos < 4) {
					failed = true;
					pos = size;
					return 0;
				}
				uint32_t value = 0;
				for (int i = 0; i < 4; ++i) {
					value |= uint32_t(data[pos++]) << (8 * i);
				}
				return value;
			}
			uint64_t U64() noexcept
			{
				uint64_t low = U32();
				return low | (uint64_t(U32()) << 32);
			}
			std::string Name()
			{
				const uint32_t length = U32();
				if (length > size - pos) {
					failed = true;
					pos = size;
					return std::string();
				}
				std::string name(reinterpret_cast<const char*>(data + pos), length);
				pos += length;
				return name;
			}
			void Tag(char tag[4]) noexcept
			{
				if (size - pos < 4) {
					failed = true;
					pos = size;
					return;
				}
				std::memcpy(tag, data + pos, 4);
				pos += 4;
			}
			bool AtEnd() const noexcept { return pos >= size; }
			bool Failed() const noexcept { return failed; }
			size_t Pos() const noexcept { return pos; }
			void Skip(size_t count) noexcept { pos = count > size - pos ? size : pos + count; }

		private:
			const uint8_t* data;
			size_t size;
			size_t pos = 0;
			bool failed = false;
		};

		// S3: the queued commands not yet applied, with the seats' sequence counters
		void WriteCommands(Writer& w, const Game& game)
		{
			const size_t chunk = w.BeginChunk("CMDQ");
			const CommandQueue& queue = game.GetCommandQueue();
			w.U32(uint32_t(queue.Sequences().size()));
			for (const auto& seq : queue.Sequences()) {
				w.U32(seq.first);
				w.U32(seq.second);
			}
			const std::vector<uint8_t> bytes = SerializeCommands(queue.PendingCommands());
			w.U32(uint32_t(bytes.size()));
			w.bytes.insert(w.bytes.end(), bytes.begin(), bytes.end());
			w.EndChunk(chunk);
		}

		void ReadCommands(Reader& r, Game& game, const uint8_t* chunkData)
		{
			std::map<uint8_t, uint32_t> sequences;
			const uint32_t seats = r.U32();
			for (uint32_t i = 0; i < seats && i < 256 && !r.Failed(); ++i) {
				const uint32_t seat = r.U32();
				const uint32_t next = r.U32();
				if (seat < 256) sequences[uint8_t(seat)] = next;
			}
			const uint32_t length = r.U32();
			if (r.Failed()) return;
			std::vector<uint8_t> bytes;
			const size_t at = r.Pos();
			r.Skip(length);
			if (r.Pos() - at != length) return;
			bytes.assign(chunkData + at, chunkData + at + length);
			std::vector<Command> cmds;
			if (!DeserializeCommands(bytes, cmds)) {
				Log(WARNING, "SimulationSave", "The saved command queue is malformed, dropping it");
				return;
			}
			game.GetCommandQueue().Restore(std::move(cmds), sequences, game.RealTime);
		}

		// S3: the items held by the seats (picked up, not yet dropped)
		void WriteHeldItems(Writer& w, const Game& game)
		{
			const size_t chunk = w.BeginChunk("HAND");
			w.U32(uint32_t(game.GetHeldItems().size()));
			for (const auto& held : game.GetHeldItems()) {
				const CREItem* item = held.second;
				w.U32(held.first);
				w.Name(item->ItemResRef.c_str(), item->ItemResRef.length());
				w.U32(item->Expired);
				for (ieWord usage : item->Usages) {
					w.U32(usage);
				}
				w.U32(item->Flags);
			}
			w.EndChunk(chunk);
		}

		void ReadHeldItems(Reader& r, Game& game)
		{
			const uint32_t count = r.U32();
			for (uint32_t i = 0; i < count && !r.Failed(); ++i) {
				const uint32_t seat = r.U32();
				auto item = std::make_unique<CREItem>();
				const std::string name = r.Name();
				item->ItemResRef = ResRef(name.c_str(), name.size());
				item->Expired = ieWord(r.U32());
				for (ieWord& usage : item->Usages) {
					usage = ieWord(r.U32());
				}
				item->Flags = r.U32();
				const Item* data = gamedata->GetItem(item->ItemResRef, true);
				if (r.Failed() || seat > 255 || !data || game.GetHeldItem(uint8_t(seat))) continue;
				item->Weight = data->Weight;
				item->MaxStackAmount = data->MaxStackAmount;
				gamedata->FreeItem(data, item->ItemResRef, false);
				game.SetHeldItem(uint8_t(seat), item.release());
			}
		}

		// the player's journal notes (CommandVerb::JournalEntry): the GAM keeps only their strrefs
		void WritePlayerNotes(Writer& w, const Game& game)
		{
			if (game.GetPlayerNotes().empty()) return; // no chunk without notes
			const size_t chunk = w.BeginChunk("NOTE");
			w.U32(uint32_t(game.GetPlayerNotes().size()));
			for (const auto& note : game.GetPlayerNotes()) {
				w.U32(note.first);
				w.Name(note.second.c_str(), note.second.size());
			}
			w.EndChunk(chunk);
		}

		bool SameName(const Scriptable& scr, const std::string& name);

		// which seat commands which party member (CommandVerb::AssignSeat), by party slot and
		// scripting name: the global IDs of a loaded game are its own
		void WriteSeatAssignments(Writer& w, const Game& game)
		{
			if (game.GetSeatAssignments().empty()) return; // no chunk while the host has everyone
			std::vector<std::pair<uint32_t, uint8_t>> entries;
			for (int i = 0; i < game.GetPartySize(false); ++i) {
				const Actor* pc = game.GetPC(size_t(i), false);
				const uint8_t seat = game.SeatOf(pc);
				if (pc && seat != Game::HostSeat) entries.emplace_back(uint32_t(i), seat);
			}
			if (entries.empty()) return;
			const size_t chunk = w.BeginChunk("SEAT");
			w.U32(uint32_t(entries.size()));
			for (const auto& entry : entries) {
				const auto& name = game.GetPC(entry.first, false)->GetScriptName();
				w.U32(entry.first);
				w.U32(entry.second);
				w.Name(name.c_str(), name.length());
			}
			w.EndChunk(chunk);
		}

		// untrusted: party slots that exist and hold the named member, seats in range
		size_t ReadSeatAssignments(Reader& r, Game& game)
		{
			const uint32_t count = r.U32();
			if (r.Failed() || count > uint32_t(game.GetPartySize(false))) return 0;
			std::map<ieDword, uint8_t> assignments;
			for (uint32_t i = 0; i < count && !r.Failed(); ++i) {
				const uint32_t slot = r.U32();
				const uint32_t seat = r.U32();
				const std::string name = r.Name();
				if (r.Failed() || seat >= Game::MaxSeats) return 0;
				const Actor* pc = slot < uint32_t(game.GetPartySize(false)) ? game.GetPC(slot, false) : nullptr;
				if (!pc || !SameName(*pc, name)) {
					Log(WARNING, "SimulationSave", "Party slot {} is no longer '{}': its seat is the host's", slot, name);
					continue;
				}
				assignments[pc->GetGlobalID()] = uint8_t(seat);
			}
			const size_t read = assignments.size();
			game.SetSeatAssignments(std::move(assignments));
			return read;
		}

		// what the seats may do (CommandVerb::SetPermissions): only the seats the host changed
		void WriteSeatPermissions(Writer& w, const Game& game)
		{
			if (game.GetSeatPermissions().empty()) return; // no chunk while every seat has the defaults
			const size_t chunk = w.BeginChunk("PERM");
			w.U32(uint32_t(game.GetSeatPermissions().size()));
			for (const auto& entry : game.GetSeatPermissions()) {
				w.U32(entry.first);
				w.U32(entry.second);
			}
			w.EndChunk(chunk);
		}

		// untrusted: player seats in range (never the host's), known permission bits only
		size_t ReadSeatPermissions(Reader& r, Game& game)
		{
			const uint32_t count = r.U32();
			if (r.Failed() || count >= Game::MaxSeats) return 0;
			std::map<uint8_t, uint8_t> permissions;
			for (uint32_t i = 0; i < count; ++i) {
				const uint32_t seat = r.U32();
				const uint32_t bits = r.U32();
				if (r.Failed() || seat == Game::HostSeat || seat >= Game::MaxSeats || bits > SeatPermission::All) return 0;
				permissions[uint8_t(seat)] = uint8_t(bits);
			}
			game.SetAllSeatPermissions(permissions);
			return game.GetSeatPermissions().size();
		}

		// untrusted like any file: the note rules, the strref range, the count and size caps
		size_t ReadPlayerNotes(Reader& r, Game& game)
		{
			const uint32_t count = r.U32();
			if (r.Failed() || count > Game::MaxPlayerNotes) return 0;
			std::map<ieDword, std::string> notes;
			size_t total = 0;
			for (uint32_t i = 0; i < count && !r.Failed(); ++i) {
				const uint32_t strref = r.U32();
				std::string text = r.Name();
				if (r.Failed() || strref < Game::PlayerNoteBase || strref >= Game::PlayerNoteBase + Game::PlayerNoteRange) return 0;
				if (!Game::ValidPlayerNote(text)) return 0;
				total += text.size();
				if (total > Game::MaxPlayerNoteBytes) return 0;
				notes[strref] = std::move(text);
			}
			const size_t read = notes.size();
			game.SetPlayerNotes(std::move(notes));
			return read;
		}

		// the text screens (fork/CLIENT.md §8a): the serial and whether it is open, so a Done
		// after a load still closes it; no chunk before the first text screen
		void WriteTextScreen(Writer& w, const Game& game)
		{
			if (!game.TextScreenSerial()) return;
			const size_t chunk = w.BeginChunk("TXSC");
			w.U32(game.TextScreenSerial());
			w.U32(game.OpenTextScreen() ? 1 : 0);
			w.EndChunk(chunk);
		}

		void ReadTextScreen(Reader& r, Game& game)
		{
			const uint32_t serial = r.U32();
			const uint32_t open = r.U32();
			if (r.Failed() || open > 1) return;
			game.SetTextScreenState(serial, open != 0);
		}

		constexpr uint32_t GameFlagPaused = 1;
		constexpr uint32_t GameFlagCutscene = 2;
		constexpr uint32_t GameFlagResting = 4;

		void WriteGameState(Writer& w, const Game& game)
		{
			const size_t chunk = w.BeginChunk("GAME");
			uint32_t flags = 0;
			if (game.IsPaused()) flags |= GameFlagPaused;
			if (game.InCutscene()) flags |= GameFlagCutscene;
			if (game.IsRestingUntilHealed()) flags |= GameFlagResting;
			w.U32(flags);
			const GlobalTimer::SimState timer = core->timer.GetSimState();
			w.U64(timer.lastFadeDuration);
			w.U64(timer.fadeToCounter);
			w.U64(timer.fadeToMax);
			w.U64(timer.fadeOutFallback);
			w.U64(timer.fadeFromCounter);
			w.U64(timer.fadeFromMax);
			w.U32(timer.fadeToFactor);
			w.U32(timer.fadeFromFactor);
			w.U32(uint32_t(timer.shakeCounter));
			w.U32(uint32_t(timer.shakeVec.x));
			w.U32(uint32_t(timer.shakeVec.y));
			w.EndChunk(chunk);
		}

		void ReadGameState(Reader& r, Game& game)
		{
			const uint32_t flags = r.U32();
			GlobalTimer::SimState timer;
			timer.lastFadeDuration = r.U64();
			timer.fadeToCounter = r.U64();
			timer.fadeToMax = r.U64();
			timer.fadeOutFallback = r.U64();
			timer.fadeFromCounter = r.U64();
			timer.fadeFromMax = r.U64();
			timer.fadeToFactor = static_cast<unsigned short>(r.U32());
			timer.fadeFromFactor = static_cast<unsigned short>(r.U32());
			timer.shakeCounter = int(r.U32());
			timer.shakeVec.x = int(r.U32());
			timer.shakeVec.y = int(r.U32());
			if (r.Failed()) return;
			game.SetPaused(flags & GameFlagPaused);
			game.SetCutscene(flags & GameFlagCutscene);
			game.SetRestingUntilHealed(flags & GameFlagResting);
			core->timer.SetSimState(timer);
		}

		enum OptionBits : uint32_t {
			OptNightmare = 1,
			OptStory = 2,
			OptNoExtraDifficultyDamage = 4,
			OptSneakAttack = 8,
			OptCritHitShake = 16,
			OptGore = 32,
			OptWeather = 64
		};

		void WriteRuleOptions(Writer& w, const Game::RuleOptions& o)
		{
			const size_t chunk = w.BeginChunk("OPTS");
			w.U32(o.difficultyLevel);
			w.U32(o.healPartyOnRest);
			w.U32(o.detailLevel);
			w.U32(o.boredTimeout);
			uint32_t bits = 0;
			if (o.nightmareMode) bits |= OptNightmare;
			if (o.storyMode) bits |= OptStory;
			if (o.suppressExtraDifficultyDamage) bits |= OptNoExtraDifficultyDamage;
			if (o.preferSneakAttack) bits |= OptSneakAttack;
			if (o.critHitShake) bits |= OptCritHitShake;
			if (o.gore) bits |= OptGore;
			if (o.weather) bits |= OptWeather;
			w.U32(bits);
			w.EndChunk(chunk);
		}

		bool ReadRuleOptions(Reader& r, Game::RuleOptions& o)
		{
			Game::RuleOptions read;
			read.difficultyLevel = r.U32();
			read.healPartyOnRest = r.U32();
			read.detailLevel = r.U32();
			read.boredTimeout = r.U32();
			const uint32_t bits = r.U32();
			read.nightmareMode = bits & OptNightmare;
			read.storyMode = bits & OptStory;
			read.suppressExtraDifficultyDamage = bits & OptNoExtraDifficultyDamage;
			read.preferSneakAttack = bits & OptSneakAttack;
			read.critHitShake = bits & OptCritHitShake;
			read.gore = bits & OptGore;
			read.weather = bits & OptWeather;
			if (r.Failed()) return false;
			o = read;
			return true;
		}

		template<typename F>
		void ForEachActor(const Game& game, F&& visit)
		{
			for (size_t i = 0; i < game.GetLoadedMapCount(); ++i) {
				for (Actor* actor : game.GetMap(unsigned(i))->GetAllActors()) {
					visit(*actor);
				}
			}
		}

		void WriteActorClocks(Writer& w, const Game& game)
		{
			const size_t chunk = w.BeginChunk("CLKS");
			uint32_t count = 0;
			ForEachActor(game, [&count](const Actor&) { ++count; });
			w.U32(count);
			ForEachActor(game, [&w](const Actor& actor) {
				w.U32(actor.GetGlobalID());
				const auto& name = actor.GetScriptName();
				w.Name(name.c_str(), name.length());
				w.U32(actor.GetStanceTicks());
			});
			w.EndChunk(chunk);
		}

		// the game, then every loaded area with its doors, containers, info points and actors
		template<typename F>
		void ForEachScriptable(const Game& game, F&& visit)
		{
			visit(const_cast<Game&>(game));
			for (size_t i = 0; i < game.GetLoadedMapCount(); ++i) {
				Map* map = game.GetMap(unsigned(i));
				visit(*map);
				const TileMap* tiles = map->GetTileMap();
				if (tiles) {
					for (size_t d = 0; d < tiles->GetDoorCount(); ++d) {
						visit(*tiles->GetDoor(d));
					}
					for (size_t c = 0; c < tiles->GetContainerCount(); ++c) {
						visit(*tiles->GetContainer(c));
					}
					for (size_t p = 0; p < tiles->GetInfoPointCount(); ++p) {
						visit(*tiles->GetInfoPoint(p));
					}
				}
				for (Actor* actor : map->GetAllActors()) {
					visit(*actor);
				}
			}
		}

		void WriteScriptClocks(Writer& w, const Game& game)
		{
			const size_t chunk = w.BeginChunk("SCRP");
			uint32_t count = 0;
			ForEachScriptable(game, [&count](const Scriptable&) { ++count; });
			w.U32(count);
			ForEachScriptable(game, [&w](const Scriptable& scr) {
				w.U32(scr.GetGlobalID());
				const auto& name = scr.GetScriptName();
				w.Name(name.c_str(), name.length());
				w.U32(scr.Ticks);
				w.U32(scr.AdjustedTicks);
				w.U32(scr.ScriptTicks);
				w.U32(scr.IdleTicks);
				w.U64(scr.GetWait());
				const auto& timers = scr.GetScriptTimers();
				w.U32(uint32_t(timers.size()));
				for (const auto& timer : timers) {
					w.U32(timer.first);
					w.U32(timer.second);
				}
			});
			w.EndChunk(chunk);
		}

		void ReadScriptClocks(Reader& r, std::map<ieDword, ScriptClock>& clocks)
		{
			const uint32_t count = r.U32();
			for (uint32_t i = 0; i < count && !r.Failed(); ++i) {
				const ieDword id = r.U32();
				ScriptClock clock;
				clock.name = r.Name();
				clock.ticks = r.U32();
				clock.adjustedTicks = r.U32();
				clock.scriptTicks = r.U32();
				clock.idleTicks = r.U32();
				clock.wait = r.U64();
				const uint32_t timers = r.U32();
				for (uint32_t t = 0; t < timers && !r.Failed(); ++t) {
					const ieDword timerID = r.U32();
					clock.timers[timerID] = r.U32();
				}
				if (!r.Failed()) clocks[id] = std::move(clock);
			}
		}

		bool SameName(const Scriptable& scr, const std::string& name)
		{
			const auto& own = scr.GetScriptName();
			return name == std::string(own.c_str(), own.length());
		}

		void ReadActorClocks(Reader& r, std::map<ieDword, ActorClock>& clocks)
		{
			const uint32_t count = r.U32();
			for (uint32_t i = 0; i < count && !r.Failed(); ++i) {
				const ieDword id = r.U32();
				ActorClock clock;
				clock.name = r.Name();
				clock.stanceTicks = r.U32();
				if (!r.Failed()) clocks[id] = std::move(clock);
			}
		}

		// 5e per-class levels of the party and of the global NPCs (former party members), keyed by
		// list (0 party, 1 NPCs) and index, checked against the scripting name, class, level and XP
		struct ClassLevelsEntry {
			uint32_t list = 0;
			uint32_t index = 0;
			std::string name;
			ieDword classID = 0;
			ieDword level = 0;
			ieDword xp = 0;
			ClassLevels5e levels;
		};

		template<typename F>
		void ForEachGlobalActor(const Game& game, F&& visit)
		{
			for (int i = 0; i < game.GetPartySize(false); ++i) {
				Actor* actor = game.GetPC(size_t(i), false);
				if (actor) visit(*actor, 0, uint32_t(i));
			}
			for (int i = 0; i < game.GetNPCCount(); ++i) {
				Actor* actor = game.GetNPC(unsigned(i));
				if (actor) visit(*actor, 1, uint32_t(i));
			}
		}

		void WriteClassLevels(Writer& w, const Game& game)
		{
			uint32_t count = 0;
			ForEachGlobalActor(game, [&count](const Actor& actor, uint32_t, uint32_t) {
				if (!actor.classLevels5e.Empty()) ++count;
			});
			if (!count) return; // no chunk without per-class levels
			const size_t chunk = w.BeginChunk("CLSL");
			w.U32(count);
			ForEachGlobalActor(game, [&w](const Actor& actor, uint32_t list, uint32_t index) {
				if (actor.classLevels5e.Empty()) return;
				w.U32(list);
				w.U32(index);
				const auto& name = actor.GetScriptName();
				w.Name(name.c_str(), name.length());
				w.U32(actor.GetBase(IE_CLASS));
				w.U32(actor.GetBase(IE_LEVEL));
				w.U32(actor.GetBase(IE_XP));
				const auto taken = actor.classLevels5e.Taken();
				w.U32(uint32_t(taken.size()));
				for (const auto& cls : taken) {
					w.U32(cls.first);
					w.U32(uint32_t(cls.second));
				}
			});
			w.EndChunk(chunk);
		}

		std::vector<ClassLevelsEntry> ReadClassLevels(Reader& r)
		{
			std::vector<ClassLevelsEntry> entries;
			const uint32_t count = r.U32();
			for (uint32_t i = 0; i < count && !r.Failed(); ++i) {
				ClassLevelsEntry entry;
				entry.list = r.U32();
				entry.index = r.U32();
				entry.name = r.Name();
				entry.classID = r.U32();
				entry.level = r.U32();
				entry.xp = r.U32();
				const uint32_t classes = r.U32();
				for (uint32_t c = 0; c < classes && !r.Failed(); ++c) {
					const ieDword classID = r.U32();
					const uint32_t level = r.U32();
					if (classID < ClassLevels5e::MaxClassID) entry.levels.Set(classID, int(std::min<uint32_t>(level, 255)));
				}
				if (!r.Failed()) entries.push_back(std::move(entry));
			}
			return entries;
		}

		// the saved levels belong to this actor: the same name, class, level (their sum) and XP
		bool Matches(const Actor& actor, const ClassLevelsEntry& entry)
		{
			return actor.classLevels5e.Empty() && SameName(actor, entry.name) && actor.GetBase(IE_CLASS) == entry.classID &&
				actor.GetBase(IE_LEVEL) == entry.level && actor.GetBase(IE_XP) == entry.xp &&
				entry.levels.Get(entry.classID) > 0 && int(entry.level) == entry.levels.Total();
		}

		size_t ApplyClassLevelsEntries(const std::vector<ClassLevelsEntry>& entries, Game& game)
		{
			size_t applied = 0;
			for (const ClassLevelsEntry& entry : entries) {
				Actor* actor = entry.list == 0 ? game.GetPC(entry.index, false) : game.GetNPC(entry.index);
				if (!actor || !Matches(*actor, entry)) {
					// the list may have been reordered: the one actor of that list that matches
					actor = nullptr;
					ForEachGlobalActor(game, [&](Actor& candidate, uint32_t list, uint32_t) {
						if (!actor && list == entry.list && Matches(candidate, entry)) actor = &candidate;
					});
				}
				if (!actor) {
					Log(WARNING, "SimulationSave", "The class levels of '{}' no longer match the saved character, dropped", entry.name);
					continue;
				}
				actor->classLevels5e = entry.levels;
				actor->RefreshClassLevels5e();
				++applied;
			}
			return applied;
		}
	}

	namespace {
		// --- the 5e turn-based fight (core/TurnBased5e.h): TBST, only while one is on ---

		constexpr uint32_t MaxTurnCombatants = 1024;

		// where a combatant is: its party slot, or its area and rank among the area's non-party actors of its name
		bool LocateCombatant(const Game& game, ieDword id, TurnLocator& out)
		{
			const Actor* actor = game.GetActorByGlobalID(id);
			if (!actor) return false;
			const auto& name = actor->GetScriptName();
			out.name = std::string(name.c_str(), name.length());
			if (actor->InParty) {
				out.list = 0;
				out.index = uint32_t(actor->InParty - 1);
				return true;
			}
			const Map* map = actor->GetCurrentArea();
			if (!map) return false;
			out.list = 1;
			out.area = std::string(map->GetScriptName().c_str(), map->GetScriptName().length());
			uint32_t rank = 0;
			for (const Actor* other : map->GetAllActors()) {
				if (other == actor) break;
				if (!other->InParty && SameName(*other, out.name)) ++rank;
			}
			out.index = rank;
			return true;
		}

		Actor* FindCombatant(const Game& game, const TurnLocator& where)
		{
			if (where.list == 0) {
				Actor* pc = where.index < uint32_t(game.GetPartySize(false)) ? game.GetPC(where.index, false) : nullptr;
				return pc && SameName(*pc, where.name) ? pc : nullptr;
			}
			for (size_t m = 0; m < game.GetLoadedMapCount(); ++m) {
				const Map* map = game.GetMap(unsigned(m));
				if (!map || std::string(map->GetScriptName().c_str(), map->GetScriptName().length()) != where.area) continue;
				uint32_t rank = 0;
				for (Actor* other : map->GetAllActors()) {
					if (other->InParty || !SameName(*other, where.name)) continue;
					if (rank++ == where.index) return other;
				}
			}
			return nullptr;
		}

		void WriteTurnBased(Writer& w, const Game& game)
		{
			const TurnBasedState5e& tb = game.turnBased5e;
			if (!tb.active) return;
			std::vector<TurnLocator> order;
			for (const TurnCombatant5e& c : tb.order) {
				TurnLocator where;
				where.combatant = c;
				if (LocateCombatant(game, c.id, where)) order.push_back(std::move(where));
			}
			const size_t chunk = w.BeginChunk("TBST");
			w.U32(1); // format
			w.U32(tb.suspended ? 1 : 0);
			for (uint32_t value : { tb.round, tb.roundBase, tb.current, tb.turnSerial, tb.turnStart, tb.turnTicks, tb.idleTicks, tb.moved,
						tb.moveBudget, uint32_t(tb.flags), tb.worldTicks, tb.actionClock }) {
				w.U32(value);
			}
			w.U32(uint32_t(order.size()));
			for (const TurnLocator& where : order) {
				w.U32(where.list);
				w.U32(where.index);
				w.Name(where.area.c_str(), where.area.size());
				w.Name(where.name.c_str(), where.name.size());
				w.U32(uint32_t(int32_t(where.combatant.initiative)));
				w.U32(where.combatant.dex);
				w.U32(where.combatant.id);
			}
			w.EndChunk(chunk);
		}

		// untrusted: bounded counts, plain names, values in range; resolved by Commit()
		bool ReadTurnBased(Reader& r, const Game& game, PendingTurn& out)
		{
			PendingTurn read;
			if (r.U32() != 1) return false;
			const uint32_t suspended = r.U32();
			TurnBasedState5e& tb = read.state;
			uint32_t* fields[] = { &tb.round, &tb.roundBase, &tb.current, &tb.turnSerial, &tb.turnStart, &tb.turnTicks, &tb.idleTicks,
					       &tb.moved, &tb.moveBudget, nullptr, &tb.worldTicks, &tb.actionClock };
			uint32_t flags = 0;
			for (uint32_t* field : fields) {
				*(field ? field : &flags) = r.U32();
			}
			const uint32_t count = r.U32();
			if (r.Failed() || suspended > 1 || flags > 0xFF || count == 0 || count > MaxTurnCombatants || tb.current >= count) return false;
			tb.suspended = suspended != 0;
			tb.flags = uint8_t(flags);
			for (uint32_t i = 0; i < count && !r.Failed(); ++i) {
				TurnLocator where;
				where.list = uint8_t(std::min<uint32_t>(r.U32(), 255));
				where.index = r.U32();
				where.area = r.Name();
				where.name = r.Name();
				const int32_t initiative = int32_t(r.U32());
				const uint32_t dex = r.U32();
				where.combatant.id = r.U32();
				if (where.list > 1 || where.area.size() > 8 || where.name.size() > 32 || initiative < -100 || initiative > 100 || dex > 255) return false;
				where.combatant.initiative = int16_t(initiative);
				where.combatant.dex = uint8_t(dex);
				read.order.push_back(std::move(where));
			}
			if (r.Failed()) return false;
			read.game = &game;
			out = std::move(read);
			return true;
		}

		// the area actors exist: the fight goes on with the combatants found (a missing one drops out)
		void CommitTurnBased(Game& game)
		{
			if (pendingTurn.game != &game) return;
			TurnBasedState5e tb = pendingTurn.state;
			const uint32_t current = tb.current;
			tb.current = 0;
			for (uint32_t i = 0; i < pendingTurn.order.size(); ++i) {
				const TurnLocator& where = pendingTurn.order[i];
				const Actor* actor = FindCombatant(game, where);
				if (!actor) {
					Log(WARNING, "SimulationSave", "Turn-based fight: '{}' is gone, it leaves the order", where.name);
					continue;
				}
				if (i < current) ++tb.current;
				TurnCombatant5e c = where.combatant;
				c.id = actor->GetGlobalID();
				tb.order.push_back(c);
			}
			pendingTurn = PendingTurn();
			if (tb.order.empty()) return;
			if (tb.current >= tb.order.size()) tb.current = 0;
			tb.active = true;
			game.turnBased5e = std::move(tb);
		}

		// --- 5e combat state (core/Combat5e.h): C5EG the game's, C5EA the actors' ---

		void WriteCombat5eFields(Writer& w, const ActorCombat5e& c)
		{
			w.U32(c.bonusRound);
			w.U32(c.reactionRound);
			w.U32(c.slottedRound);
			w.U32(c.disengageRound);
			w.U32(c.attackRound);
			w.Name(c.concentration.c_str(), c.concentration.length());
			w.Name(c.upcastSpell.c_str(), c.upcastSpell.length());
			w.U32(c.upcastLevels);
			w.U32(uint32_t(c.reactionSettings.size()));
			for (const auto& setting : c.reactionSettings) {
				w.Name(setting.first.c_str(), setting.first.length());
				w.U32(setting.second);
			}
		}

		ActorCombat5e ReadCombat5eFields(Reader& r)
		{
			ActorCombat5e c;
			c.bonusRound = r.U32();
			c.reactionRound = r.U32();
			c.slottedRound = r.U32();
			c.disengageRound = r.U32();
			c.attackRound = r.U32();
			c.concentration = ResRef(r.Name().substr(0, 8).c_str());
			c.upcastSpell = ResRef(r.Name().substr(0, 8).c_str());
			c.upcastLevels = uint8_t(std::min<uint32_t>(r.U32(), 9));
			const uint32_t settings = r.U32();
			for (uint32_t i = 0; i < settings && i < 256 && !r.Failed(); ++i) {
				const std::string key = r.Name();
				const uint32_t value = r.U32();
				if (!key.empty() && key.size() <= 8 && value <= 2) c.reactionSettings[ResRef(key.c_str())] = uint8_t(value);
			}
			return c;
		}

		// the game's: host options and open reaction questions; only in games with 5erules.2da (or questions)
		void WriteCombat5eGame(Writer& w, const Game& game)
		{
			if (!game.rules5e.loaded && game.reactionPrompts5e.empty()) return;
			const size_t chunk = w.BeginChunk("C5EG");
			const auto& names = FifthEditionRules::HostOptions::Names();
			w.U32(uint32_t(names.size()));
			for (const std::string& name : names) {
				int value = 0;
				game.options5e.Get(name, value);
				w.Name(name.c_str(), name.size());
				w.U32(uint32_t(value));
			}
			w.U32(game.nextReactionPrompt5e);
			w.U32(uint32_t(game.reactionPrompts5e.size()));
			for (const ReactionPrompt5e& prompt : game.reactionPrompts5e) {
				w.U32(prompt.id);
				w.U32(prompt.actor);
				w.Name(prompt.reaction.c_str(), prompt.reaction.length());
				w.U32(prompt.source);
				w.U32(prompt.tick);
			}
			w.EndChunk(chunk);
		}

		size_t ReadCombat5eGame(Reader& r, Game& game)
		{
			FifthEditionRules::HostOptions options = game.options5e;
			const uint32_t count = r.U32();
			for (uint32_t i = 0; i < count && i < 64 && !r.Failed(); ++i) {
				const std::string name = r.Name();
				const int value = int(r.U32());
				if (!r.Failed() && !options.Set(name, value)) {
					Log(WARNING, "SimulationSave", "Unknown or invalid 5e game option {} = {}, ignored", name, value);
				}
			}
			if (r.Failed()) return 0;
			game.SetHostOptions5e(options);
			const uint32_t next = r.U32();
			std::vector<ReactionPrompt5e> prompts;
			const uint32_t promptCount = r.U32();
			for (uint32_t i = 0; i < promptCount && i < 256 && !r.Failed(); ++i) {
				ReactionPrompt5e prompt;
				prompt.id = r.U32();
				prompt.actor = r.U32();
				prompt.reaction = ResRef(r.Name().substr(0, 8).c_str());
				prompt.source = r.U32();
				prompt.tick = r.U32();
				prompts.push_back(prompt);
			}
			if (!r.Failed()) {
				game.nextReactionPrompt5e = std::max<uint32_t>(next, 1);
				game.reactionPrompts5e = std::move(prompts);
			}
			return 1;
		}

		// the actors': the party and the global NPCs by list and index (applied in every mode, as CLSL),
		// the other actors of the loaded areas by global ID (deterministic mode, on Commit)
		void WriteCombat5eActors(Writer& w, const Game& game)
		{
			uint32_t count = 0;
			ForEachGlobalActor(game, [&count](const Actor& actor, uint32_t, uint32_t) {
				if (!actor.combat5e.Empty()) ++count;
			});
			ForEachActor(game, [&count](const Actor& actor) {
				if (!actor.InParty && !actor.combat5e.Empty()) ++count;
			});
			if (!count) return;
			const size_t chunk = w.BeginChunk("C5EA");
			w.U32(count);
			ForEachGlobalActor(game, [&w](const Actor& actor, uint32_t list, uint32_t index) {
				if (actor.combat5e.Empty()) return;
				w.U32(list);
				w.U32(index);
				const auto& name = actor.GetScriptName();
				w.Name(name.c_str(), name.length());
				WriteCombat5eFields(w, actor.combat5e);
			});
			ForEachActor(game, [&w](const Actor& actor) {
				if (actor.InParty || actor.combat5e.Empty()) return;
				w.U32(2);
				w.U32(actor.GetGlobalID());
				const auto& name = actor.GetScriptName();
				w.Name(name.c_str(), name.length());
				WriteCombat5eFields(w, actor.combat5e);
			});
			w.EndChunk(chunk);
		}

		// C5EF: the actors' class feature state (pools, metamagic), the same list and keys as C5EA (whose entries it
		// extends); only actors that have any
		void WriteFeatures5eActors(Writer& w, const Game& game)
		{
			uint32_t count = 0;
			ForEachGlobalActor(game, [&count](const Actor& actor, uint32_t, uint32_t) {
				if (!actor.combat5e.FeaturesEmpty()) ++count;
			});
			ForEachActor(game, [&count](const Actor& actor) {
				if (!actor.InParty && !actor.combat5e.FeaturesEmpty()) ++count;
			});
			if (!count) return;
			auto fields = [&w](const ActorCombat5e& c) {
				w.U32(c.metamagic);
				w.U32(uint32_t(c.poolsUsed.size()));
				for (const auto& pool : c.poolsUsed) {
					w.Name(pool.first.c_str(), pool.first.length());
					w.U32(pool.second);
				}
			};
			const size_t chunk = w.BeginChunk("C5EF");
			w.U32(count);
			ForEachGlobalActor(game, [&w, &fields](const Actor& actor, uint32_t list, uint32_t index) {
				if (actor.combat5e.FeaturesEmpty()) return;
				w.U32(list);
				w.U32(index);
				const auto& name = actor.GetScriptName();
				w.Name(name.c_str(), name.length());
				fields(actor.combat5e);
			});
			ForEachActor(game, [&w, &fields](const Actor& actor) {
				if (actor.InParty || actor.combat5e.FeaturesEmpty()) return;
				w.U32(2);
				w.U32(actor.GetGlobalID());
				const auto& name = actor.GetScriptName();
				w.Name(name.c_str(), name.length());
				fields(actor.combat5e);
			});
			w.EndChunk(chunk);
		}

		struct Features5eEntry {
			uint32_t list = 0;
			uint32_t index = 0;
			std::string name;
			uint8_t metamagic = 0;
			std::map<ResRef, uint8_t> pools;
		};

		std::vector<Features5eEntry> ReadFeatures5eActors(Reader& r)
		{
			std::vector<Features5eEntry> entries;
			const uint32_t count = r.U32();
			for (uint32_t i = 0; i < count && !r.Failed(); ++i) {
				Features5eEntry entry;
				entry.list = r.U32();
				entry.index = r.U32();
				entry.name = r.Name();
				entry.metamagic = uint8_t(r.U32() & 0xff);
				const uint32_t pools = r.U32();
				for (uint32_t p = 0; p < pools && p < 64 && !r.Failed(); ++p) {
					const std::string key = r.Name();
					const uint32_t used = r.U32();
					if (!key.empty() && key.size() <= 8) entry.pools[ResRef(key.c_str())] = uint8_t(std::min<uint32_t>(used, 255));
				}
				if (!r.Failed()) entries.push_back(std::move(entry));
			}
			return entries;
		}

		void ApplyFeatures5e(Actor& actor, const Features5eEntry& entry)
		{
			actor.combat5e.metamagic = entry.metamagic;
			actor.combat5e.poolsUsed = entry.pools;
		}

		size_t ApplyFeatures5eGlobal(const std::vector<Features5eEntry>& entries, Game& game)
		{
			size_t applied = 0;
			for (const Features5eEntry& entry : entries) {
				if (entry.list > 1) continue;
				Actor* actor = entry.list == 0 ? game.GetPC(entry.index, false) : game.GetNPC(entry.index);
				if (!actor || !SameName(*actor, entry.name)) continue;
				ApplyFeatures5e(*actor, entry);
				++applied;
			}
			return applied;
		}

		struct Combat5eEntry {
			uint32_t list = 0;
			uint32_t index = 0;
			std::string name;
			ActorCombat5e state;
		};

		std::vector<Combat5eEntry> ReadCombat5eActors(Reader& r)
		{
			std::vector<Combat5eEntry> entries;
			const uint32_t count = r.U32();
			for (uint32_t i = 0; i < count && !r.Failed(); ++i) {
				Combat5eEntry entry;
				entry.list = r.U32();
				entry.index = r.U32();
				entry.name = r.Name();
				entry.state = ReadCombat5eFields(r);
				if (!r.Failed()) entries.push_back(std::move(entry));
			}
			return entries;
		}

		size_t ApplyCombat5eGlobal(const std::vector<Combat5eEntry>& entries, Game& game)
		{
			size_t applied = 0;
			for (const Combat5eEntry& entry : entries) {
				if (entry.list > 1) continue;
				Actor* actor = entry.list == 0 ? game.GetPC(entry.index, false) : game.GetNPC(entry.index);
				if (!actor || !SameName(*actor, entry.name)) continue;
				actor->combat5e = entry.state;
				++applied;
			}
			return applied;
		}
	}

	size_t ApplyRulesState(const path_t& folder, Game& game)
	{
		pendingTurn = PendingTurn();
		game.turnBased5e = TurnBasedState5e();
		if (folder.empty()) return 0;
		// on disk, or in memory (a session client's copy of its server's save)
		std::vector<uint8_t> data;
		if (!SaveGameIterator::ReadSaveFile(folder, FileName, data, MaxFileSize)) return 0;
		const size_t size = data.size();
		if (size < V1Size || std::memcmp(data.data(), "GSIM", 4) != 0) {
			return 0;
		}
		Reader header(data.data() + 4, 4);
		if (header.U32() < 2) return 0;

		size_t applied = 0;
		Reader chunks(data.data() + V1Size, size - V1Size);
		while (!chunks.AtEnd() && !chunks.Failed()) {
			char tag[4] = {};
			chunks.Tag(tag);
			const uint32_t chunkSize = chunks.U32();
			if (chunks.Failed() || chunkSize > size - V1Size - chunks.Pos()) break;
			if (std::memcmp(tag, "CLSL", 4) == 0) {
				Reader r(data.data() + V1Size + chunks.Pos(), chunkSize);
				applied += ApplyClassLevelsEntries(ReadClassLevels(r), game);
			} else if (std::memcmp(tag, "NOTE", 4) == 0) {
				Reader r(data.data() + V1Size + chunks.Pos(), chunkSize);
				applied += ReadPlayerNotes(r, game);
			} else if (std::memcmp(tag, "SEAT", 4) == 0) {
				Reader r(data.data() + V1Size + chunks.Pos(), chunkSize);
				applied += ReadSeatAssignments(r, game);
			} else if (std::memcmp(tag, "PERM", 4) == 0) {
				Reader r(data.data() + V1Size + chunks.Pos(), chunkSize);
				applied += ReadSeatPermissions(r, game);
			} else if (std::memcmp(tag, "C5EG", 4) == 0) {
				Reader r(data.data() + V1Size + chunks.Pos(), chunkSize);
				applied += ReadCombat5eGame(r, game);
			} else if (std::memcmp(tag, "TBST", 4) == 0) {
				Reader r(data.data() + V1Size + chunks.Pos(), chunkSize);
				if (ReadTurnBased(r, game, pendingTurn)) {
					++applied;
				} else {
					Log(WARNING, "SimulationSave", "The saved turn-based fight is unreadable: real time");
				}
			} else if (std::memcmp(tag, "C5EA", 4) == 0) {
				Reader r(data.data() + V1Size + chunks.Pos(), chunkSize);
				applied += ApplyCombat5eGlobal(ReadCombat5eActors(r), game);
			} else if (std::memcmp(tag, "C5EF", 4) == 0) {
				Reader r(data.data() + V1Size + chunks.Pos(), chunkSize);
				applied += ApplyFeatures5eGlobal(ReadFeatures5eActors(r), game);
			}
			chunks.Skip(chunkSize);
		}
		return applied;
	}

	bool Write(const path_t& folder, const Game& game)
	{
		Writer w;
		w.bytes.insert(w.bytes.end(), { 'G', 'S', 'I', 'M' });
		w.U32(FormatVersion);
		w.U32(Determinism::IsEnabled() ? FlagDeterministic : 0);
		w.U64(Determinism::IsEnabled() ? Determinism::GetSeed() : 0);
		for (const uint64_t word : game.GetSimRNG().GetState()) {
			w.U64(word);
		}
		w.U32(game.GameTime);
		w.U32(game.RealTime);
		w.U32(game.Ticks);
		w.U32(game.AdjustedTicks);
		w.U32(game.ScriptTicks);
		w.U32(game.IdleTicks);
		// version 2: tagged chunks
		WriteGameState(w, game);
		WriteRuleOptions(w, game.ruleOptions);
		WriteActorClocks(w, game);
		WriteScriptClocks(w, game);
		WriteClassLevels(w, game);
		WriteCommands(w, game);
		WriteHeldItems(w, game);
		WritePlayerNotes(w, game);
		WriteTextScreen(w, game);
		WriteSeatAssignments(w, game);
		WriteSeatPermissions(w, game);
		WriteCombat5eGame(w, game);
		WriteTurnBased(w, game);
		WriteCombat5eActors(w, game);
		WriteFeatures5eActors(w, game);

		FileStream str;
		const path_t path = PathJoin(folder, FileName);
		if (!str.Create(path) || str.Write(w.bytes.data(), w.bytes.size()) != static_cast<strret_t>(w.bytes.size())) {
			Log(ERROR, "SimulationSave", "Could not write {}", path);
			return false;
		}
		return true;
	}

	LoadResult Apply(const path_t& folder, Game& game)
	{
		pending = Pending();
		// game rules state, which the CRE cannot hold: applied in every mode
		ApplyRulesState(folder, game);
		if (!Determinism::IsEnabled()) {
			return LoadResult::Disabled;
		}

		if (folder.empty()) {
			return LoadResult::Missing; // a new game
		}
		const path_t path = PathJoin(folder, FileName);
		std::vector<uint8_t> data;
		if (!SaveGameIterator::ReadSaveFile(folder, FileName, data, MaxFileSize)) {
			Log(MESSAGE, "SimulationSave", "No {} in the save, the simulation RNG keeps its fresh seed", FileName);
			return LoadResult::Missing;
		}
		const size_t size = data.size();
		if (size < V1Size) {
			Log(WARNING, "SimulationSave", "{} is unreadable or truncated, ignoring it", path);
			return LoadResult::Invalid;
		}
		if (std::memcmp(data.data(), "GSIM", 4) != 0) {
			Log(WARNING, "SimulationSave", "{} is not a simulation state file, ignoring it", path);
			return LoadResult::Invalid;
		}

		Reader r(data.data() + 4, V1Size - 4);
		const uint32_t version = r.U32();
		if (version < 1) {
			Log(WARNING, "SimulationSave", "{} has an unknown version {}, ignoring it", path, version);
			return LoadResult::Invalid;
		}
		r.U32(); // flags, informational
		r.U64(); // seed, informational
		RNG::State state;
		for (auto& word : state) {
			word = r.U64();
		}
		const uint32_t gameTime = r.U32();
		const uint32_t realTime = r.U32();
		const uint32_t ticks = r.U32();
		const uint32_t adjustedTicks = r.U32();
		const uint32_t scriptTicks = r.U32();
		const uint32_t idleTicks = r.U32();

		// the GAM keeps game time in whole seconds
		const ieDword tps = core->Time.defaultTicksPerSec;
		if (gameTime / tps != game.GameTime / tps || realTime != game.RealTime) {
			Log(WARNING, "SimulationSave", "{} does not match the saved game (game time {} vs {}), ignoring it", path, gameTime, game.GameTime);
			return LoadResult::Stale;
		}

		game.GetSimRNG().SetState(state);
		game.GameTime = gameTime;
		game.Ticks = ticks;
		game.AdjustedTicks = adjustedTicks;
		game.ScriptTicks = scriptTicks;
		game.IdleTicks = idleTicks;
		pending.game = &game;
		pending.state = state;

		// version 2 and later: tagged chunks, unknown ones are skipped
		if (version >= 2) {
			Reader chunks(data.data() + V1Size, size - V1Size);
			while (!chunks.AtEnd() && !chunks.Failed()) {
				char tag[4] = {};
				chunks.Tag(tag);
				const uint32_t chunkSize = chunks.U32();
				if (chunks.Failed() || chunkSize > size - V1Size - chunks.Pos()) {
					Log(WARNING, "SimulationSave", "{} has a truncated chunk, ignoring the rest", path);
					break;
				}
				Reader r2(data.data() + V1Size + chunks.Pos(), chunkSize);
				if (std::memcmp(tag, "GAME", 4) == 0) {
					ReadGameState(r2, game);
				} else if (std::memcmp(tag, "OPTS", 4) == 0) {
					pending.hasOptions = ReadRuleOptions(r2, game.ruleOptions);
				} else if (std::memcmp(tag, "CLKS", 4) == 0) {
					ReadActorClocks(r2, pending.actorClocks);
				} else if (std::memcmp(tag, "SCRP", 4) == 0) {
					ReadScriptClocks(r2, pending.scriptClocks);
				} else if (std::memcmp(tag, "CMDQ", 4) == 0) {
					ReadCommands(r2, game, data.data() + V1Size + chunks.Pos());
				} else if (std::memcmp(tag, "HAND", 4) == 0) {
					ReadHeldItems(r2, game);
				} else if (std::memcmp(tag, "TXSC", 4) == 0) {
					ReadTextScreen(r2, game);
				} else if (std::memcmp(tag, "C5EA", 4) == 0) {
					for (Combat5eEntry& entry : ReadCombat5eActors(r2)) {
						if (entry.list == 2) pending.combat5e[entry.index] = std::make_pair(std::move(entry.name), entry.state);
					}
				} else if (std::memcmp(tag, "C5EF", 4) == 0) {
					for (Features5eEntry& entry : ReadFeatures5eActors(r2)) {
						if (entry.list == 2) {
							pending.features5e[entry.index] = std::make_pair(std::move(entry.name), std::make_pair(entry.metamagic, std::move(entry.pools)));
						}
					}
				}
				chunks.Skip(chunkSize);
			}
		}
		return LoadResult::Applied;
	}

	bool Commit(Game& game)
	{
		// a turn-based fight, in every mode (its combatants are found by place and name)
		CommitTurnBased(game);
		if (pending.game != &game) {
			return false;
		}
		// the saved rule options are the game's: apply them to the rules' caches
		if (pending.hasOptions && core->GetGame() == &game) {
			UpdateActorConfig(false);
		}
		game.GetSimRNG().SetState(pending.state);

		// the actors exist now: put their clocks back, where the global ID still names the
		// same actor
		ForEachActor(game, [](Actor& actor) {
			const auto it = pending.actorClocks.find(actor.GetGlobalID());
			if (it == pending.actorClocks.end()) return;
			const auto& name = actor.GetScriptName();
			if (it->second.name != std::string(name.c_str(), name.length())) return;
			actor.SetStanceTicks(it->second.stanceTicks);
		});
		// the 5e combat state of the area actors (the party's was applied with the rules state)
		ForEachActor(game, [](Actor& actor) {
			const auto it = pending.combat5e.find(actor.GetGlobalID());
			if (it == pending.combat5e.end() || actor.InParty || !SameName(actor, it->second.first)) return;
			actor.combat5e = it->second.second;
		});
		ForEachActor(game, [](Actor& actor) {
			const auto it = pending.features5e.find(actor.GetGlobalID());
			if (it == pending.features5e.end() || actor.InParty || !SameName(actor, it->second.first)) return;
			actor.combat5e.metamagic = it->second.second.first;
			actor.combat5e.poolsUsed = it->second.second.second;
		});
		// and every object's scripting clocks: when its scripts run (Ticks against the global
		// ID staggers them), waits and script timers
		ForEachScriptable(game, [](Scriptable& scr) {
			const auto it = pending.scriptClocks.find(scr.GetGlobalID());
			if (it == pending.scriptClocks.end() || !SameName(scr, it->second.name)) return;
			const ScriptClock& clock = it->second;
			scr.Ticks = clock.ticks;
			scr.AdjustedTicks = clock.adjustedTicks;
			scr.ScriptTicks = clock.scriptTicks;
			scr.IdleTicks = clock.idleTicks;
			scr.SetWait(clock.wait);
			scr.SetScriptTimers(clock.timers);
		});
		pending = Pending();
		return true;
	}

	void Discard(const Game* game)
	{
		if (game && pending.game == game) {
			pending = Pending();
		}
	}
}
}
