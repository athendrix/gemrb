// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// View version 2 and the detail channel of the Valhalla server (fork/CLIENT.md §4, §5). Read
// only: nothing here may change the game (the golden hashes are checked with views and details
// built every tick).

#include "ie_stats.h"

#include "ActorMgr.h"
#include "CharAnimations.h"
#include "Game.h"
#include "GameData.h"
#include "Interface.h"
#include "Inventory.h"
#include "Map.h"
#include "PluginMgr.h"
#include "Projectile.h"
#include "ScriptedAnimation.h"
#include "Store.h"
#include "StoreMgr.h"
#include "TileMap.h"
#include "VEFObject.h"
#include "ValhallaServer.h"
#include "ValhallaWire.h"

#include "GUI/GameControl.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"
#include "Scriptable/Door.h"
#include "Streams/MemoryStream.h"

#include <algorithm>
#include <cstdlib>

namespace GemRB {
namespace Valhalla {

	namespace {

		uint16_t Coord(int v)
		{
			return uint16_t(v < 0 ? 0 : (v > 0xFFFF ? 0xFFFF : v));
		}

		int16_t Short(int64_t v)
		{
			return int16_t(v < -0x8000 ? -0x8000 : (v > 0x7FFF ? 0x7FFF : v));
		}

		void Ref2(Writer& w, const AnimRef& ref)
		{
			const char* s = ref.c_str();
			const size_t n = ref.length();
			w.U8(n > 0 ? uint8_t(s[0]) : 0);
			w.U8(n > 1 ? uint8_t(s[1]) : 0);
		}

		void WriteVfx(Writer& w, uint32_t owner, const ScriptedAnimation& sca)
		{
			w.U32(owner);
			w.Name8(sca.ResName);
			w.U16(Coord(sca.Pos.x));
			w.U16(Coord(sca.Pos.y));
			w.I16(Short(sca.ZOffset));
			w.U8(uint8_t(sca.Phase));
			w.U8((sca.SequenceFlags & IE_VVC_STATIC) ? uint8_t(VfxFlag::Static) : 0);
			w.U16(uint16_t(std::min<ieDword>(sca.phaseTicks, 0xFFFF)));
			w.U16(uint16_t(std::min<ieDword>(sca.delayTicks, 0xFFFF)));
		}

		/** The rule Map::DrawMap() draws actors by: what the party sees (shared fog). */
		bool PartySees(const Map& map, const Actor& actor)
		{
			return actor.InParty || (map.IsExplored(actor.Pos) && map.IsActorSeen(&actor));
		}

	}

	void Server::BuildViewV2(uint8_t seat, std::vector<uint8_t>& out) const
	{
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
		w.U16(ViewVersion2);
		w.U16(uint16_t(ViewHeaderSize2));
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
		w.U16(0); // sections, patched
		w.U32(seat < lastSequence.size() ? lastSequence[seat] : 0);
		w.I16(Short(game->Reputation));
		w.U16(ActiveSeats());

		// the party, as version 1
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
			if (areaCount == 255 || !fits(ViewAreaHeaderSize2)) break;
			++areaCount;
			const size_t at = w.Size();
			w.Name8(map->GetScriptRef());
			for (int i = 0; i < 8; ++i) {
				w.U16(0); // six counts, two reserved
			}

			uint16_t actors = 0;
			for (const Actor* actor : map->GetAllActors()) {
				if (!PartySees(*map, *actor)) continue;
				if (actors == 0xFFFF || !fits(ViewActorSize2)) break;
				const ieDword state = actor->GetStat(IE_STATE_ID);
				uint8_t actorFlags = 0;
				if (actor->InParty) actorFlags |= uint8_t(ActorFlag::InParty);
				if (actor->IsSelected()) actorFlags |= uint8_t(ActorFlag::Selected);
				if (actor->InParty && OwnerOf(actor) == seat) actorFlags |= uint8_t(ActorFlag::Owned);
				if (state & STATE_DEAD) actorFlags |= uint8_t(ActorFlag::Dead);
				if (actor->IsInMovingStance()) actorFlags |= uint8_t(ActorFlag::Moving);
				uint8_t visual = 0;
				if (actor->Modified[IE_AVATARREMOVAL]) visual |= uint8_t(VisualFlag::AvatarRemoved);
				if (state & STATE_INVISIBLE) visual |= uint8_t(VisualFlag::Hidden);
				const CharAnimations* anims = actor->GetAnims();

				w.U32(actor->GetGlobalID());
				w.U16(Coord(actor->Pos.x));
				w.U16(Coord(actor->Pos.y));
				w.U8(uint8_t(actor->GetOrientation()));
				w.U8(actor->GetStance());
				w.U16(uint16_t(actor->GetStat(IE_ANIMATION_ID)));
				w.I16(Short(int32_t(actor->GetStat(IE_HITPOINTS))));
				w.I16(Short(int32_t(actor->GetStat(IE_MAXHITPOINTS))));
				w.U32(state);
				w.U32(uint32_t(actor->ShortStrRef));
				w.U8(uint8_t(actor->GetStat(IE_EA)));
				w.U8(actor->InParty ? uint8_t(actor->InParty - 1) : 255);
				w.U8(actorFlags);
				w.U8(uint8_t(actor->Modified[IE_ARMOR_TYPE]));
				w.U16(uint16_t(std::min<ieDword>(actor->GetStanceTicks(), 0xFFFF)));
				for (int i = 0; i < 7; ++i) {
					w.U8(uint8_t(actor->Modified[IE_METAL_COLOR + i]));
				}
				w.U8(uint8_t(actor->Modified[IE_TRANSLUCENT]));
				Ref2(w, actor->WeaponRef);
				Ref2(w, actor->ShieldRef);
				Ref2(w, actor->HelmetRef);
				w.U8(anims ? uint8_t((anims->WeaponType & 0x0F) | (anims->RangedType << 4)) : 0);
				w.U8(visual);
				w.U16(0);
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
					if (!fits(ViewContainerSize2)) break;
					const Container* box = containerList[i].get();
					const int slots = box->inventory.GetSlotCount();
					w.U32(box->GetGlobalID());
					w.U16(uint16_t(i));
					w.U16(box->containerType);
					w.U16(Coord(box->Pos.x));
					w.U16(Coord(box->Pos.y));
					w.U32(box->Flags);
					w.U16(uint16_t(std::min(slots, 0xFFFF)));
					w.U16(0);
					for (int k = 0; k < 3; ++k) {
						const CREItem* item = k < slots ? box->inventory.GetSlotItem(ieDword(k)) : nullptr;
						w.Name8(item ? item->ItemResRef : ResRef());
					}
					++containers;
				}
			}

			uint16_t projectiles = 0;
			proIterator iter;
			map->GetProjectileCount(iter);
			while (const Projectile* pro = map->GetNextProjectile(iter)) {
				++iter;
				if (projectiles == 0xFFFF || !fits(ViewProjectileSize2)) break;
				w.Name8(pro->GetName());
				w.U16(pro->GetType());
				w.U8(uint8_t(pro->GetOrientation()));
				w.U8(uint8_t(pro->GetState())); // the phase
				w.U32(pro->GetCaster());
				w.U32(pro->GetTargetID());
				w.U16(Coord(pro->GetPos().x));
				w.U16(Coord(pro->GetPos().y));
				w.I16(Short(pro->GetZPos()));
				w.U16(Coord(pro->GetDestination().x));
				w.U16(Coord(pro->GetDestination().y));
				w.U16(uint16_t(std::min(pro->GetSimTicks(), 0xFFFFu)));
				++projectiles;
			}

			uint16_t vfx = 0;
			for (const auto& cell : map->GetVVCCells()) {
				if (vfx == 0xFFFF || !fits(ViewVfxSize2)) break;
				const ScriptedAnimation* single = cell->GetSingleObject();
				if (single) {
					WriteVfx(w, 0, *single);
				} else {
					w.U32(0);
					w.Name8(cell->ResName);
					w.U16(Coord(cell->Pos.x));
					w.U16(Coord(cell->Pos.y));
					w.I16(0);
					w.U8(0);
					w.U8(uint8_t(VfxFlag::Composite));
					w.U16(0);
					w.U16(0);
				}
				++vfx;
			}
			for (const Actor* actor : map->GetAllActors()) {
				if (actor->vfxQueue.empty() || !PartySees(*map, *actor)) continue;
				for (const auto& sca : actor->vfxQueue) {
					if (vfx == 0xFFFF || !fits(ViewVfxSize2)) break;
					WriteVfx(w, actor->GetGlobalID(), *sca);
					++vfx;
				}
			}

			uint16_t animations = 0;
			auto aniIter = map->GetFirstAnimation();
			while (const AreaAnimation* anim = map->GetNextAnimation(aniIter)) {
				if (animations == 0xFFFF || !fits(ViewAnimationSize2)) break;
				w.U16(uint16_t(UnderType(anim->flags)));
				++animations;
			}

			w.PatchU16(at + 8, actors);
			w.PatchU16(at + 10, doors);
			w.PatchU16(at + 12, containers);
			w.PatchU16(at + 14, projectiles);
			w.PatchU16(at + 16, vfx);
			w.PatchU16(at + 18, animations);
		}

		// the camera area's fog (explored and visible bitmaps), when it fits
		uint16_t sections = 0;
		if (areaCount > 0) {
			const Map* map = areas[0];
			const Size fog = map->ExploredBitmap.GetSize();
			const Size vis = map->VisibleBitmap.GetSize();
			const size_t bytes = size_t(map->ExploredBitmap.Bytes());
			if (fog == vis && fog.w > 0 && fog.h > 0 && fog.w <= 0xFFFF && fog.h <= 0xFFFF && size_t(map->VisibleBitmap.Bytes()) == bytes &&
			    bytes == (size_t(fog.w) * size_t(fog.h) + 7) / 8 && fits(4 + 2 * bytes)) {
				sections |= ViewSectionFog;
				w.U16(uint16_t(fog.w));
				w.U16(uint16_t(fog.h));
				w.Bytes(map->ExploredBitmap.data(), bytes);
				w.Bytes(map->VisibleBitmap.data(), bytes);
			}
		}

		if (truncated) flags |= uint8_t(ViewFlag::Truncated);
		w.PatchU32(8, uint32_t(out.size()));
		w.PatchU8(29, flags);
		w.PatchU8(30, areaCount);
		w.PatchU16(38, sections);
	}

	// --- details -------------------------------------------------------------------------------

	namespace {

		/** A party member's detail payload: format 1, the CHR export, the modified stats. */
		bool ActorDetailBytes(const Actor& actor, std::vector<uint8_t>& out)
		{
			auto am = GetImporter<ActorMgr>(IE_CRE_CLASS_ID);
			if (!am) return false;
			const int creSize = am->GetStoredFileSize(&actor);
			if (creSize <= 0) return false;
			// the CHR header is at most 0x21c bytes (IWD2); leave room
			const size_t capacity = size_t(creSize) + 0x800;
			void* buffer = calloc(capacity, 1);
			if (!buffer) return false;
			MemoryStream stream("detail", buffer, strpos_t(capacity)); // owns buffer
			if (am->PutActor(&stream, &actor, true) < 0) return false;
			const size_t length = stream.GetPos();
			if (length == 0 || length > capacity) return false;

			out.clear();
			out.reserve(1 + 4 + length + 2 + ModifiedStatCount * 4);
			Writer w(out);
			w.U8(1);
			w.U32(uint32_t(length));
			w.Bytes(buffer, length);
			w.U16(uint16_t(ModifiedStatCount));
			for (size_t i = 0; i < ModifiedStatCount; ++i) {
				w.U32(actor.Modified[i]);
			}
			// the 5e reaction settings that differ from the defaults (fork/CLIENT.md §5), only when
			// there are any: other details stay alike
			const auto& settings = actor.combat5e.reactionSettings;
			const bool features = !actor.combat5e.FeaturesEmpty();
			if (!settings.empty() || features) {
				const size_t count = std::min<size_t>(settings.size(), MaxReactionSettings);
				w.U8(uint8_t(count));
				size_t written = 0;
				for (const auto& setting : settings) {
					if (written++ == count) break;
					w.Name8(setting.first.c_str(), setting.first.length());
					w.U8(setting.second);
				}
			}
			// then the class feature state (pools, metamagic), only when there is any
			if (features) {
				const auto& pools = actor.combat5e.poolsUsed;
				const size_t count = std::min<size_t>(pools.size(), MaxPools5e);
				w.U8(actor.combat5e.metamagic);
				w.U8(uint8_t(count));
				size_t written = 0;
				for (const auto& pool : pools) {
					if (written++ == count) break;
					w.Name8(pool.first.c_str(), pool.first.length());
					w.U8(pool.second);
				}
			}
			return true;
		}

		void GameDetailBytes(const Game& game, std::vector<uint8_t>& out)
		{
			out.clear();
			Writer w(out);
			w.U8(1);
			w.I32(int32_t(game.Reputation));
			w.U8(uint8_t(game.WhichFormation));
			const unsigned int count = std::min(game.GetJournalCount(), 0xFFFFu);
			w.U16(uint16_t(count));
			for (unsigned int i = 0; i < count; ++i) {
				const GAMJournalEntry* e = game.GetJournalEntry(i);
				w.U32(e ? uint32_t(e->Text) : 0xFFFFFFFF);
				w.U32(e ? e->GameTime : 0);
				w.U8(e ? e->Chapter : 0);
				w.U8(e ? e->Section : 0);
				w.U8(e ? e->Group : 0);
			}
			// the player's notes, after the journal (only when there are any: older details stay alike)
			const auto& notes = game.GetPlayerNotes();
			const uint32_t screen = game.OpenTextScreen();
			const bool turnBased = game.turnBased5e.active && !game.turnBased5e.order.empty();
			if (!notes.empty() || screen || !game.reactionPrompts5e.empty() || turnBased) {
				w.U16(uint16_t(notes.size())); // at most Game::MaxPlayerNotes (0: a text screen follows)
				for (const auto& note : notes) {
					w.U32(note.first);
					w.U16(uint16_t(note.second.size())); // at most MaxJournalNote
					w.Bytes(note.second.data(), note.second.size());
				}
			}
			// the open text screen, after the notes (fork/CLIENT.md §8a): a client that joins
			// while it is open still shows it; only while one is open (or with serial 0 before
			// the reaction prompts)
			const auto& prompts = game.reactionPrompts5e;
			if (screen || !prompts.empty() || turnBased) {
				w.U32(screen);
				w.U32(screen ? uint32_t(game.GetGlobal("CHAPTER", 0)) : 0);
				const std::string resource = screen ? game.TextScreen.c_str() : "";
				w.U16(uint16_t(resource.size())); // at most 8
				w.Bytes(resource.data(), resource.size());
			}
			// the 5e reaction questions waiting for their players (Combat5e::Ask), after the text
			// screen: the client's Reactions5e.py shows each to the seat commanding the actor
			if (!prompts.empty() || turnBased) {
				const size_t count = std::min<size_t>(prompts.size(), MaxReactionPrompts);
				w.U16(uint16_t(count));
				for (size_t i = 0; i < count; ++i) {
					const ReactionPrompt5e& prompt = prompts[i];
					w.U32(prompt.id);
					w.U32(prompt.actor);
					w.U32(prompt.source);
					w.U32(prompt.tick);
					w.Name8(prompt.reaction.c_str(), prompt.reaction.length());
				}
			}
			// the 5e turn-based fight (core/TurnBased5e.h), after the prompts (whose count is then 0 when none
			// are open): the initiative strip and End Turn of the client's TurnBased5e.py. Only what changes
			// with the turns and steps (the turn's ticks are not sent: the client counts from its start)
			if (turnBased) {
				const TurnBasedState5e& tb = game.turnBased5e;
				const size_t count = std::min<size_t>(tb.order.size(), MaxTurnCombatants);
				w.U8(tb.suspended ? 1 : 0);
				w.U32(tb.round);
				w.U32(tb.roundBase);
				w.U32(tb.turnSerial);
				w.U32(tb.turnStart);
				w.U8(tb.flags);
				w.U32(tb.moved);
				w.U32(tb.moveBudget);
				w.U16(uint16_t(count));
				w.U16(uint16_t(std::min<size_t>(tb.current, count ? count - 1 : 0)));
				for (size_t i = 0; i < count; ++i) {
					w.U32(tb.order[i].id);
					w.I32(tb.order[i].initiative);
					w.U8(tb.order[i].dex);
				}
			}
		}

	}

	namespace {

		/** The container detail: format 1, opener, the container (0: none open), its items. */
		void ContainerDetailBytes(const Actor* opener, const Container* box, std::vector<uint8_t>& out)
		{
			out.clear();
			Writer w(out);
			w.U8(1);
			w.U32(box && opener ? opener->GetGlobalID() : 0);
			w.U32(box ? box->GetGlobalID() : 0);
			uint16_t index = 0xFFFF;
			const Map* map = box ? box->GetCurrentArea() : nullptr;
			if (map && map->GetTileMap()) {
				const auto& list = map->GetTileMap()->GetContainers();
				for (size_t i = 0; i < list.size() && i < 0xFFFF; ++i) {
					if (list[i].get() == box) index = uint16_t(i);
				}
			}
			w.U16(index);
			w.Name8(map ? map->GetScriptRef() : ResRef());
			w.U16(box ? box->containerType : 0);
			w.U32(box ? box->Flags : 0);
			// every item, bounded by the detail's size
			const size_t room = (MaxDetailSize - out.size() - 2) / ContainerItemSize;
			const int slots = box ? box->inventory.GetSlotCount() : 0;
			const size_t count = std::min({ size_t(std::max(slots, 0)), room, size_t(0xFFFF) });
			w.U16(uint16_t(count));
			for (size_t i = 0; i < count; ++i) {
				const CREItem* item = box->inventory.GetSlotItem(ieDword(i));
				w.Name8(item ? item->ItemResRef : ResRef());
				w.U16(item ? item->Expired : 0);
				for (int k = 0; k < 3; ++k) {
					w.U16(item ? item->Usages[k] : 0);
				}
				w.U32(item ? item->Flags : 0);
			}
		}

		/**
		 * The store detail: format 1, owner, name, the STO export, which items are available, and
		 * per item the amount being bought and whether it is selected.
		 */
		void StoreDetailBytes(Store* store, std::vector<uint8_t>& out)
		{
			out.clear();
			Writer w(out);
			w.U8(1);
			std::vector<uint8_t> sto;
			if (store) {
				auto sm = MakePluginHolder<StoreMgr>(IE_STO_CLASS_ID);
				// the largest STO layout (V9 header, V1.1 items) bounds the export
				const size_t capacity = 156 + 84 + store->drinks.size() * 20 + store->cures.size() * 12 +
					store->purchased_categories.size() * 4 + store->items.size() * 88 + 0x100;
				if (sm && capacity <= MaxDetailSize) {
					void* buffer = calloc(capacity, 1);
					if (buffer) {
						MemoryStream stream("store", buffer, strpos_t(capacity)); // owns buffer
						if (sm->PutStore(&stream, store) && stream.GetPos() <= capacity) {
							const auto* bytes = static_cast<const uint8_t*>(buffer);
							sto.assign(bytes, bytes + stream.GetPos());
						}
					}
				}
			}
			const bool open = store && !sto.empty();
			w.U32(open ? store->GetOwnerID() : 0);
			w.Name8(open ? store->Name : ResRef());
			w.U32(uint32_t(sto.size()));
			w.Bytes(sto.data(), sto.size());
			// availability: the triggers are simulation state, evaluated here
			const size_t count = open ? std::min<size_t>(store->items.size(), 0xFFFF) : 0;
			std::vector<uint8_t> available((count + 7) / 8, 0);
			if (open) {
				const int stock = store->GetRealStockSize();
				for (int i = 0; i < stock; ++i) {
					const STOItem* item = store->GetItem(unsigned(i), true);
					const auto at = std::find(store->items.begin(), store->items.end(), item);
					const size_t k = size_t(at - store->items.begin());
					if (item && k < count) available[k / 8] |= uint8_t(1u << (k % 8));
				}
			}
			w.U16(uint16_t(count));
			w.Bytes(available.data(), available.size());
			// the trade being prepared, which the STO import forgets
			for (size_t k = 0; k < count; ++k) {
				w.U16(store->items[k]->PurchasedAmount);
				w.U8((store->items[k]->Flags & IE_INV_ITEM_SELECTED) ? 1 : 0);
			}
		}

	}

	void Server::BuildSeatDetails()
	{
		// the open container goes to the seat whose party member opened it; a closed one once,
		// to whoever had it (the detail is sent only when its bytes change)
		std::vector<uint8_t> bytes;
		const Container* box = core->IsContainerInUse() ? core->GetCurrentContainer() : nullptr;
		const Actor* opener = containerOpener.actor ? game->GetActorByGlobalID(containerOpener.actor) : nullptr;
		int boxSeat = -1;
		if (box && opener && (containerOpener.target == box->GetGlobalID() || (containerOpener.pile && box->containerType == IE_CONTAINER_PILE && box->GetCurrentArea() == opener->GetCurrentArea()))) {
			boxSeat = containerOpener.seat;
		}
		// the store, for the seat that started the dialogue that opened it (else the first seat)
		Store* store = core->GetCurrentStore();
		int storeSeat = -1;
		if (store) {
			const Actor* initiator = dialogueInitiator ? game->GetActorByGlobalID(dialogueInitiator) : nullptr;
			storeSeat = std::max(0, OwnerOf(initiator));
			// a bag of holding opened as the store: the seat that opened it
			for (const auto& bag : game->GetOpenBags()) {
				if (bag.second.inventory && bag.second.store == store->Name && bag.first < config.seats) {
					storeSeat = bag.first;
					break;
				}
			}
		}
		for (uint8_t seat = 0; seat < config.seats; ++seat) {
			const uint32_t containerSubject = ContainerSubject(seat);
			if (boxSeat == seat || sentDetails.count(containerSubject)) {
				ContainerDetailBytes(opener, boxSeat == seat ? box : nullptr, bytes);
				SendDetail(containerSubject, DetailKind::Container, std::move(bytes), seat);
			}
			const uint32_t storeSubject = StoreSubject(seat);
			if (storeSeat == seat || sentDetails.count(storeSubject)) {
				StoreDetailBytes(storeSeat == seat ? store : nullptr, bytes);
				SendDetail(storeSubject, DetailKind::Store, std::move(bytes), seat);
			}
			// the seat's bag beside the store (stores are cached: a lookup)
			const Game::OpenBag* bag = game->GetOpenBag(seat);
			Store* bagStore = bag && !bag->inventory ? gamedata->GetStore(bag->store) : nullptr;
			const uint32_t bagSubject = BagSubject(seat);
			if (bagStore || sentDetails.count(bagSubject)) {
				StoreDetailBytes(bagStore, bytes);
				SendDetail(bagSubject, DetailKind::Store, std::move(bytes), seat);
			}
		}
	}

	namespace {
		// a detail as its Detail events (chunks)
		std::vector<std::vector<uint8_t>> DetailEvents(uint32_t tick, uint32_t subject, uint32_t version, DetailKind kind, const std::vector<uint8_t>& bytes)
		{
			std::vector<std::vector<uint8_t>> events;
			const size_t chunks = std::max<size_t>(1, (bytes.size() + DetailChunkPayload - 1) / DetailChunkPayload);
			for (size_t c = 0; c < chunks; ++c) {
				std::vector<uint8_t> event;
				event.reserve(MaxEventSize);
				Writer w(event);
				w.U8(uint8_t(EventType::Detail));
				w.U8(EventVersion);
				w.U32(tick);
				w.U32(subject);
				w.U32(version);
				w.U16(uint16_t(c));
				w.U16(uint16_t(chunks));
				w.U32(uint32_t(bytes.size()));
				w.U8(uint8_t(kind));
				const size_t from = c * DetailChunkPayload;
				const size_t n = std::min(DetailChunkPayload, bytes.size() - from);
				w.Bytes(bytes.data() + from, n);
				events.push_back(std::move(event));
			}
			return events;
		}

		// what a detail's subject is, and the seat it is for (-1: every seat)
		DetailKind KindOfSubject(uint32_t subject, int& seat)
		{
			seat = -1;
			if (subject == 0) return DetailKind::Game;
			if (subject < BagSubjectBase) return DetailKind::PartyMember;
			seat = int(subject & 0xFFFF);
			return subject == ContainerSubject(uint8_t(seat)) ? DetailKind::Container : DetailKind::Store;
		}
	}

	void Server::SendDetail(uint32_t subject, DetailKind kind, std::vector<uint8_t> bytes, int seat)
	{
		SentDetail& sent = sentDetails[subject];
		if (sent.version != 0 && sent.bytes == bytes) return;
		if (bytes.size() > MaxDetailSize) return; // never happens for a CHR; refuse rather than cut
		++sent.version;
		for (std::vector<uint8_t>& event : DetailEvents(game->RealTime, subject, sent.version, kind, bytes)) {
			AddEvent(seat, std::move(event));
			++detailsSent;
		}
		detailBytesSent += bytes.size();
		sent.bytes = std::move(bytes);
	}

	std::vector<std::vector<uint8_t>> Server::DetailsForJoin(uint8_t seat) const
	{
		std::vector<std::vector<uint8_t>> events;
		if (!game) return events;
		for (const auto& entry : sentDetails) {
			const uint32_t subject = entry.first;
			int to = -1;
			const DetailKind kind = KindOfSubject(subject, to);
			if (to >= 0 && to != seat) continue; // another seat's
			for (std::vector<uint8_t>& event : DetailEvents(game->RealTime, subject, entry.second.version, kind, entry.second.bytes)) {
				events.push_back(std::move(event));
			}
		}
		return events;
	}

	void Server::RefreshDetails()
	{
		// DetailRefreshTicks: not in the first round, when the clients have just been sent everything
		if (simTicks < 2 * DetailRefreshTicks) return;
		const uint32_t turn = simTicks % DetailRefreshTicks;
		if (turn == 0) {
			const GameControl* gc = core->GetGameControl();
			if (gc && !(gc->GetDialogueFlags() & DF_IN_DIALOG)) {
				std::vector<uint8_t> closed;
				Writer w(closed);
				w.U8(uint8_t(EventType::DialogClose));
				w.U8(EventVersion);
				w.U32(game->RealTime);
				AddEvent(-1, std::move(closed));
			}
		}
		if (turn >= sentDetails.size()) return;
		const auto& entry = *std::next(sentDetails.begin(), turn);
		int seat = -1;
		const DetailKind kind = DetailKind(uint8_t(KindOfSubject(entry.first, seat)) | DetailRefresh);
		for (std::vector<uint8_t>& event : DetailEvents(game->RealTime, entry.first, entry.second.version, kind, entry.second.bytes)) {
			AddEvent(seat, std::move(event));
		}
	}

	void Server::BuildDetails(bool all)
	{
		// one party member per tick round robin, those named by this tick's commands, and
		// anyone never sent; only what changed goes out (SendDetail compares)
		const int partySize = game->GetPartySize(false);
		std::vector<uint8_t> bytes;
		for (int i = 0; i < partySize; ++i) {
			const Actor* pc = game->GetPC(size_t(i), false);
			if (!pc) continue;
			const ieDword id = pc->GetGlobalID();
			const bool turn = partySize > 0 && detailTurn % unsigned(partySize) == unsigned(i);
			const bool named = std::find(detailDirty.begin(), detailDirty.end(), id) != detailDirty.end();
			const bool never = sentDetails.find(id) == sentDetails.end();
			if (!all && !turn && !named && !never) continue;
			if (ActorDetailBytes(*pc, bytes)) {
				SendDetail(id, DetailKind::PartyMember, std::move(bytes));
			}
		}
		++detailTurn;
		detailDirty.clear();
		GameDetailBytes(*game, bytes);
		SendDetail(0, DetailKind::Game, std::move(bytes));
		BuildSeatDetails();
		RefreshDetails();
	}

}
}
