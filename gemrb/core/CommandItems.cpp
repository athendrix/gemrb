// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Inventory, container and store commands (fork/ARCHITECTURE.md, S3). This is the logic of the
// GemRB.DragItem/DropDraggedItem/ChangeContainerItem/ChangeStoreItem/... functions, moved out
// of GUIScript so it runs as a command. The item between picking up and dropping is held by the
// seat (Game::GetHeldItem); the GUI's dragged item only shows the local seat's. Feedback strings
// and sounds are presentation: only the issuing machine shows them.

#include "ie_feats.h"
#include "ie_stats.h"

#include "CommandVerbs.h"
#include "DisplayMessage.h"
#include "Game.h"
#include "GameData.h"
#include "Interface.h"
#include "Item.h"
#include "Map.h"
#include "Store.h"
#include "TableMgr.h"
#include "TileMap.h"
#include "Unique5e.h"

#include "Audio/Playback.h"
#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"

#include <algorithm>
#include <limits>

namespace GemRB {
namespace CommandDetail {

	namespace {

		constexpr ieDword ItemSoundDrop = 0; // IS_DROP in GUIScript
		constexpr ieDword ItemSoundGet = 1; // IS_GET

		// removal/equip/swap restrictions by item and actor (item_use.2da)
		enum class CRI {
			Remove = 0,
			Equip = 1,
			Swap = 2,
			RemoveForSwap = 3,
		};

		struct UsedItemType {
			ResRef itemname;
			ieVariable username; //death variable
			std::vector<ieStrRef> feedback;
			int flags = 0;
			ieStrRef GetFeedback() const { return feedback[CosmeticRAND<size_t>(0, feedback.size() - 1)]; }
		};

		const std::vector<UsedItemType>& UsedItems()
		{
			static std::vector<UsedItemType> usedItems;
			static bool read = false;
			if (read) return usedItems;
			read = true;
			AutoTable table = gamedata->LoadTable("item_use", true);
			if (!table) return usedItems;
			TableMgr::index_t count = table->GetRowCount();
			usedItems.resize(count);
			for (TableMgr::index_t i = 0; i < count; i++) {
				usedItems[i].itemname = table->GetRowName(i);
				usedItems[i].username = table->QueryField(i, 0);
				if (IsStar(usedItems[i].username)) {
					usedItems[i].username.Reset();
				}
				// this is an strref, potentially more than one
				auto refs = Explode<StringView, std::string>(table->QueryField(i, 1));
				for (const auto& ref : refs) {
					usedItems[i].feedback.push_back(static_cast<ieStrRef>(strtounsigned<ieDword>(ref.c_str())));
				}
				//1 - named actor cannot remove it
				//2 - anyone else cannot equip it
				//4 - can only swap it for something else
				//8 - (pst) can only be equipped in eye slots
				//16 - (pst) can only be equipped in ear slots
				usedItems[i].flags = table->QueryFieldSigned<int>(i, 2);
			}
			return usedItems;
		}

		// true if the item may not be moved like that (with feedback for the local seat)
		bool CheckRemoveItem(const Actor* actor, const CREItem* si, CRI action, bool feedback)
		{
			for (const auto& usedItem : UsedItems()) {
				if (usedItem.itemname.IsEmpty() || usedItem.itemname != si->ItemResRef) {
					continue;
				}
				//true if names don't match
				bool nomatch = usedItem.username[0] && usedItem.username != actor->GetScriptName();

				switch (action) {
					//the named actor cannot remove it
					case CRI::Remove:
						if (!(usedItem.flags & 1) || nomatch) continue;
						break;
					//the named actor can equip it
					case CRI::Equip:
						if (!(usedItem.flags & 2) || !nomatch) continue;
						break;
					//the named actor can swap it
					case CRI::Swap:
						if (!(usedItem.flags & 4) || !nomatch) continue;
						break;
					//the named actor cannot remove it except when initiating a swap (used for plain inventory slots)
					// and make sure not to treat earrings improperly
					case CRI::RemoveForSwap:
						if (!(usedItem.flags & 1) || usedItem.flags & 4) continue;
						break;
					default:
						break;
				}

				if (feedback && !usedItem.feedback.empty()) {
					displaymsg->DisplayString(usedItem.GetFeedback(), GUIColors::WHITE, STRING_FLAGS::SOUND);
				}
				return true;
			}
			return false;
		}

		// TNO has an ear and an eye slot that share the same slot type, so normal checks fail
		// return false if we're trying to stick an earing into our eye socket or vice versa
		bool CheckEyeEarMatch(const CREItem* newItem, int slot)
		{
			for (const auto& usedItem : UsedItems()) {
				if (!usedItem.itemname.IsEmpty() && usedItem.itemname != newItem->ItemResRef) {
					continue;
				}
				if (usedItem.flags & 8) {
					return slot == 1; // eye/left ear/helmet
				} else if (usedItem.flags & 16) {
					return slot == 7; //right ear/caleidoscope
				}
				return true;
			}
			return true;
		}

		CREItem* TryToUnequip(Actor* actor, unsigned int slot, unsigned int count, bool dragging, bool feedback)
		{
			const CREItem* si = actor->inventory.GetSlotItem(slot);
			if (!si) return nullptr;

			//it is always possible to put these items into the inventory
			// however in pst, we need to ensure immovable swappables are swappable
			if (core->QuerySlotType(slot) & SLOT_INVENTORY) {
				if (CheckRemoveItem(actor, si, CRI::RemoveForSwap, feedback)) return nullptr;
			} else if (CheckRemoveItem(actor, si, dragging ? CRI::Swap : CRI::Remove, feedback)) {
				return nullptr;
			}
			if (!actor->inventory.UnEquipItem(slot, false)) {
				// Item is currently undroppable/cursed
				if (feedback) {
					displaymsg->DisplayConstantString(si->Flags & IE_INV_ITEM_CURSED ? HCStrings::Cursed : HCStrings::CantDropItem, GUIColors::WHITE);
				}
				return nullptr;
			}
			return actor->inventory.RemoveItem(slot, count);
		}

		void PlayItemSound(const Game& game, const Command& cmd, const ResRef& itemRef, ieDword col, bool speech = false)
		{
			if (!IsLocal(game, cmd)) return;
			const Item* item = gamedata->GetItem(itemRef);
			if (!item) return;
			ResRef sound;
			ResRef candidate = col == ItemSoundDrop ? item->ReplacementItem : item->DescriptionIcon;
			if (core->HasFeature(GFFlags::HAS_PICK_SOUND) && !candidate.IsEmpty()) {
				sound = candidate;
			} else {
				gamedata->GetItemSound(sound, item->ItemType, item->AnimationType, col);
			}
			gamedata->FreeItem(item, itemRef, false);
			if (sound.IsEmpty()) return;
			if (speech) {
				// speech means we'll only play the last sound if multiple items were bought
				core->GetAudioPlayback().PlaySpeech(sound, core->GetAudioSettings().ConfigPresetScreenAction(SFXChannel::GUI));
			} else {
				core->GetAudioPlayback().Play(sound, AudioPreset::ScreenAction, SFXChannel::GUI);
			}
		}

		void Feedback(const Game& game, const Command& cmd, HCStrings msg)
		{
			if (IsLocal(game, cmd)) displaymsg->DisplayConstantString(msg, GUIColors::WHITE);
		}

		Container* PileAt(const Actor* actor)
		{
			Map* map = actor->GetCurrentArea();
			return map ? map->GetPile(actor->Pos) : nullptr;
		}

		bool ValidGUISlot(int slot)
		{
			return slot >= 0 && size_t(slot) <= core->GetInventorySize();
		}

		// a held item a pending pick-up of seat will give it (networked prediction)
		bool WillHold(const Game& game, uint8_t seat)
		{
			if (game.GetHeldItem(seat)) return true;
			for (const Command& cmd : game.GetCommandQueue().PendingCommands()) {
				if (cmd.seat == seat && cmd.verb == CommandVerb::PickUpItem) return true;
			}
			return false;
		}

		int SellBetweenStores(STOItem* si, StoreActionFlags action, Store* store, int* moved = nullptr)
		{
			CREItem ci(si);
			ci.Flags &= ~IE_INV_ITEM_SELECTED;
			if (action == StoreActionFlags::Steal) {
				ci.Flags |= IE_INV_ITEM_STOLEN;
			}

			while (si->PurchasedAmount) {
				//store/bag is at full capacity
				if (store->Capacity && (store->Capacity <= store->GetRealStockSize())) {
					Log(MESSAGE, "Command", "Store is full.");
					return ASI_FAILED;
				}
				if (si->InfiniteSupply != -1) {
					if (!si->AmountInStock) {
						break;
					}
					si->AmountInStock--;
				}
				si->PurchasedAmount--;
				store->AddItem(&ci);
				if (moved) ++*moved;
			}
			return ASI_SUCCESS;
		}

		int ChangeSelectedStoreItem(Store* store, Store* rhstore, int slot, Actor* actor, StoreActionFlags action)
		{
			switch (action) {
				case StoreActionFlags::Buy:
				case StoreActionFlags::Steal:
					{
						STOItem* si = store->GetItem(slot, true);
						if (!si) return ASI_FAILED;
						si->Flags ^= IE_INV_ITEM_SELECTED;
						si->PurchasedAmount = (si->Flags & IE_INV_ITEM_SELECTED) ? 1 : 0;
						return ASI_SUCCESS;
					}
				case StoreActionFlags::Sell:
				case StoreActionFlags::ID:
					if (!rhstore) {
						//this is not removeitem, because the item is just marked
						CREItem* si = ValidGUISlot(slot) ? actor->inventory.GetSlotItem(core->QuerySlot(slot)) : nullptr;
						if (!si) return ASI_FAILED;
						si->Flags ^= IE_INV_ITEM_SELECTED;
					} else {
						STOItem* si = rhstore->GetItem(slot, true);
						if (!si) return ASI_FAILED;
						si->Flags ^= IE_INV_ITEM_SELECTED;
						si->PurchasedAmount = (si->Flags & IE_INV_ITEM_SELECTED) ? 1 : 0;
					}
					return ASI_SUCCESS;
				default:
					return ASI_FAILED;
			}
		}

		// moved (if given) counts the items that changed hands
		int ChangeStoreItem(const Game& game, const Command& cmd, Store* store, Store* rhstore, int slot, Actor* actor, StoreActionFlags action, int* moved = nullptr)
		{
			switch (action) {
				case StoreActionFlags::Steal:
				case StoreActionFlags::Buy:
					{
						STOItem* si = store->GetItem(slot, true);
						if (!si) return ASI_FAILED;
						//always stealing only one item
						if (action == StoreActionFlags::Steal) {
							si->PurchasedAmount = 1;
						}
						const ieWord wanted = si->PurchasedAmount;
						if (!rhstore) {
							//the amount of items is stored in si->PurchasedAmount
							//it will adjust AmountInStock/PurchasedAmount
							actor->inventory.AddStoreItem(si, action == StoreActionFlags::Steal ? StoreActionType::Steal : StoreActionType::BuySell);
						} else {
							SellBetweenStores(si, action, rhstore);
						}
						if (moved) *moved = wanted - si->PurchasedAmount;
						if (si->PurchasedAmount) {
							//was not able to buy it due to lack of space
							return ASI_FAILED;
						}
						// save the resref, since the pointer may get freed
						ResRef itemResRef = si->ItemResRef;
						//if no item remained, remove it
						if (si->AmountInStock) {
							si->Flags &= ~IE_INV_ITEM_SELECTED;
						} else {
							store->RemoveItem(si);
							delete si;
						}
						PlayItemSound(game, cmd, itemResRef, ItemSoundDrop, true);
						return ASI_SUCCESS;
					}
				case StoreActionFlags::ID:
					if (!rhstore) {
						CREItem* si = ValidGUISlot(slot) ? actor->inventory.GetSlotItem(core->QuerySlot(slot)) : nullptr;
						if (!si) return ASI_FAILED;
						si->Flags |= IE_INV_ITEM_IDENTIFIED;
					} else {
						STOItem* si = rhstore->GetItem(slot, true);
						if (!si) return ASI_FAILED;
						si->Flags |= IE_INV_ITEM_IDENTIFIED;
					}
					return ASI_SUCCESS;
				case StoreActionFlags::Sell:
					{
						//store/bag is at full capacity
						if (store->Capacity && (store->Capacity <= store->GetRealStockSize())) {
							Log(MESSAGE, "Command", "Store is full.");
							return ASI_FAILED;
						}

						if (rhstore) {
							STOItem* si = rhstore->GetItem(slot, true);
							if (!si) return ASI_FAILED;
							int res = SellBetweenStores(si, action, store, moved);
							//if no item remained, remove it
							if (si->AmountInStock) {
								si->Flags &= ~IE_INV_ITEM_SELECTED;
							} else {
								rhstore->RemoveItem(si);
								delete si;
							}
							return res;
						}
						// a unique item (5eunique.2da) is never sold or put in a bag
						const CREItem* selling = ValidGUISlot(slot) ? actor->inventory.GetSlotItem(core->QuerySlot(slot)) : nullptr;
						if (selling && !Unique5e::MayLeaveInventories(*selling)) return ASI_FAILED;
						//this is removeitem, because the item leaves our inventory
						CREItem* si = ValidGUISlot(slot) ? actor->inventory.RemoveItem(core->QuerySlot(slot)) : nullptr;
						if (!si) return ASI_FAILED;
						//well, it shouldn't be sold at all, but if it is here
						//it will vanish!!!
						if (!si->Expired && (si->Flags & IE_INV_ITEM_RESELLABLE)) {
							si->Flags &= ~IE_INV_ITEM_SELECTED;
							store->AddItem(si);
						}
						delete si;
						if (moved) *moved = 1;
						return ASI_SUCCESS;
					}
				default:
					return ASI_FAILED;
			}
		}

	}

	void ShowHeldItem(const Game& game)
	{
		if (core->GetGame() != &game) return;
		CREItem* held = game.GetHeldItem(game.GetCommandQueue().localSeat);
		const ItemDragOp* shown = core->GetDraggedItem();
		if ((shown ? shown->item : nullptr) == held) return;
		if (held) {
			core->DragItem(held, ResRef());
		} else {
			core->ReleaseDraggedItem();
		}
	}

	int ApplyPickUpItem(Game& game, const Command& cmd, bool& applied)
	{
		if (game.GetHeldItem(cmd.seat) || cmd.actors.empty()) return 0;
		Actor* actor = FindCommandable(game, cmd.actors[0]);
		if (!actor) return 0;

		bool local = IsLocal(game, cmd);
		CREItem* si;
		if (cmd.ints[2]) {
			Container* pile = PileAt(actor);
			if (!pile || cmd.ints[0] < 0 || cmd.ints[1] < 0) return 0;
			si = pile->RemoveItem(unsigned(cmd.ints[0]), unsigned(cmd.ints[1]));
		} else {
			if (!ValidGUISlot(cmd.ints[0]) || cmd.ints[1] < 0) return 0;
			si = TryToUnequip(actor, core->QuerySlot(cmd.ints[0]), unsigned(cmd.ints[1]), false, local);
			actor->RefreshEffects();
			actor->ReinitQuickSlots();
			core->SetEventFlag(EF_SELECTION);
		}
		if (!si) return 0;
		applied = true;

		PlayItemSound(game, cmd, si->ItemResRef, ItemSoundGet);
		//if res is positive, it is gold!
		int gold = core->CanMoveItem(si);
		if (gold > 0) {
			game.AddGold(gold);
			delete si;
			return 1;
		}
		game.SetHeldItem(cmd.seat, si);
		ShowHeldItem(game);
		return 1;
	}

	int ApplyDropItem(Game& game, const Command& cmd, bool& applied)
	{
		CREItem* held = game.GetHeldItem(cmd.seat);
		if (!held || cmd.actors.empty()) return ASI_FAILED;
		Actor* actor = FindCommandable(game, cmd.actors[0]);
		if (!actor) return ASI_FAILED;
		bool local = IsLocal(game, cmd);
		int slot = cmd.ints[0];

		if (slot == -2) {
			// a unique item (5eunique.2da) never goes on the ground
			if (!Unique5e::MayLeaveInventories(*held)) {
				Feedback(game, cmd, HCStrings::CantDropItem);
				return ASI_FAILED;
			}
			Container* pile = PileAt(actor);
			if (!pile) return ASI_FAILED;
			ResRef itemRef = held->ItemResRef;
			int res = pile->AddItem(held);
			PlayItemSound(game, cmd, itemRef, ItemSoundDrop);
			if (res == ASI_SUCCESS) {
				// whole amount was placed
				game.SetHeldItem(cmd.seat, nullptr);
				ShowHeldItem(game);
			}
			applied = true;
			return res;
		}

		// a unique item (5eunique.2da) only goes to party members
		if (!Unique5e::MayGive(*held, *actor)) {
			Feedback(game, cmd, HCStrings::CantDropItem);
			return ASI_FAILED;
		}

		int slotType;
		int effect;
		switch (slot) {
			case -1:
				//anything but inventory
				slotType = ~SLOT_INVENTORY;
				effect = 1;
				break;
			case -3:
				//only inventory
				slotType = -1;
				effect = 0;
				break;
			default:
				if (!ValidGUISlot(slot)) return ASI_FAILED;
				slot = int(core->QuerySlot(slot));
				slotType = int(core->QuerySlotType(slot));
				effect = int(core->QuerySlotEffects(slot));
		}

		// too far away?
		unsigned int maxPassingDistance = gamedata->GetMiscRule("MAX_DRAGGING_DISTANCE");
		const Actor* giver = cmd.target ? game.GetActorByGlobalID(cmd.target) : nullptr;
		if (giver && giver != actor &&
		    (actor->GetCurrentArea() != giver->GetCurrentArea() ||
		     SquaredPersonalDistance(actor, giver) > maxPassingDistance * maxPassingDistance)) {
			Feedback(game, cmd, HCStrings::TooFarAway);
			return ASI_FAILED;
		}

		const Item* item = gamedata->GetItem(held->ItemResRef);
		if (!item) return ASI_FAILED;
		bool ranged = item->GetWeaponHeader(true) != nullptr;
		auto fail = [&](HCStrings msg) {
			if (msg != HCStrings::count) Feedback(game, cmd, msg);
			gamedata->FreeItem(item, held->ItemResRef, false);
			return ASI_FAILED;
		};

		// can't equip item because of similar already equipped
		if (effect && (item->ItemExcl & actor->inventory.GetEquipExclusion(slot))) {
			return fail(HCStrings::ItemExclusion);
		}
		if (slotType != -1 && (slotType & SLOT_WEAPON)) {
			const CREItem* weapon = actor->inventory.GetUsedWeapon(false, effect);
			if (weapon && (weapon->Flags & IE_INV_ITEM_CURSED)) {
				return fail(HCStrings::Cursed);
			}
		}
		// can't equip item because it is not identified
		if (slotType == SLOT_ITEM && !(held->Flags & IE_INV_ITEM_IDENTIFIED)) {
			const ITMExtHeader* eh = item->GetExtHeader(0);
			if (eh && eh->IDReq) {
				return fail(HCStrings::ItemNeedsId);
			}
		}
		//it is always possible to put these items into the inventory
		if (!(slotType & SLOT_INVENTORY) && CheckRemoveItem(actor, held, CRI::Equip, local)) {
			return fail(HCStrings::count);
		}

		//CanUseItemType will check actor's class bits too
		slotType = core->CanUseItemType(slotType, item, actor, local) & SLOT_UMD_MASK;
		ResRef itemRef = held->ItemResRef;
		gamedata->FreeItem(item, itemRef, false);
		if (!slotType) {
			return ASI_FAILED;
		}

		int res = actor->inventory.AddSlotItem(held, slot, slotType, ranged);
		if (res) {
			applied = true;
			//release it only when fully placed
			if (res == ASI_SUCCESS) {
				game.SetHeldItem(cmd.seat, nullptr);
			}
			//EquipItem (in AddSlotItem) already called RefreshEffects
			actor->ReinitQuickSlots();
		} else if (slot >= 0) {
			//couldn't place item there, try swapping (only if slot is explicit)
			//a seat without the inventory permission only gives: it does not pull the other seat's item out
			if (game.GetCommandQueue().seatOwnership && actor->InParty && game.SeatOf(actor) != cmd.seat &&
			    !game.SeatMay(cmd.seat, SeatPermission::OthersInventory)) {
				Feedback(game, cmd, HCStrings::InventoryFull);
				return ASI_FAILED;
			}
			//swapping won't cure this
			HCStrings msg = actor->inventory.WhyCantEquip(slot, held->Flags & IE_INV_ITEM_TWOHANDED, ranged);
			if (msg != HCStrings::count) {
				Feedback(game, cmd, msg);
				return ASI_FAILED;
			}
			// pst: also check TNO earing/eye silliness: both share the same slot type
			if (slotType == 1 && !CheckEyeEarMatch(held, slot)) {
				Feedback(game, cmd, HCStrings::WrongItemType);
				return ASI_FAILED;
			}
			CREItem* displaced = TryToUnequip(actor, unsigned(slot), 0, true, local);
			if (displaced) {
				//this addslotitem MUST succeed because the slot was
				//just emptied (canuseitemtype already confirmed too)
				actor->inventory.AddSlotItem(held, slot, slotType);
				game.SetHeldItem(cmd.seat, displaced);
				// switched items, not returned by normal AddSlotItem
				res = ASI_SWAPPED;
				applied = true;
				actor->RefreshEffects();
				actor->ReinitQuickSlots();
				core->SetEventFlag(EF_SELECTION);
			} else {
				res = ASI_FAILED;
			}
		} else {
			Feedback(game, cmd, HCStrings::InventoryFull);
		}

		if (applied) PlayItemSound(game, cmd, itemRef, ItemSoundDrop);
		ShowHeldItem(game);
		return res;
	}

	int ApplyContainerItem(Game& game, const Command& cmd, bool& applied)
	{
		if (cmd.actors.empty()) return 0;
		Actor* actor = FindCommandable(game, cmd.actors[0]);
		if (!actor) return 0;
		Container* container;
		if (cmd.target) {
			container = Scriptable::As<Container>(FindScriptable(game, cmd.target));
			if (container && container->GetCurrentArea() != actor->GetCurrentArea()) container = nullptr;
		} else {
			const Map* map = actor->GetCurrentArea();
			container = map ? map->TMap->GetContainer(actor->Pos, IE_CONTAINER_PILE) : nullptr;
		}
		if (!container) return 0;

		int slot = cmd.ints[0];
		CREItem* si;
		int res;
		if (cmd.ints[1]) { //get stuff from container
			if (slot < 0 || slot >= container->inventory.GetSlotCount()) return 0;

			si = container->inventory.GetSlotItem(slot);
			res = core->CanMoveItem(si);
			if (!res) { //cannot move
				Log(MESSAGE, "Command", "Cannot move item, it is undroppable!");
				return 0;
			}
			// check for full inventory up front to prevent unnecessary shuffling of container
			// items; note that shuffling will still occur when picking up stacked items where
			// not the entire stack fits
			if (res == -1 && actor->inventory.FindCandidateSlot(SLOT_INVENTORY, 0, si->ItemResRef) == -1) {
				return 0;
			}
			//this will update the container
			si = container->RemoveItem(slot, 0);
			if (!si) return 0;
			PlayItemSound(game, cmd, si->ItemResRef, ItemSoundDrop);
			if (res != -1) { //it is gold!
				game.PartyGold += res;
				delete si;
			} else if (actor->inventory.AddSlotItem(si, SLOT_ONLYINVENTORY) != ASI_SUCCESS) {
				//putting it back
				container->AddItem(si);
			}
		} else { //put stuff in container, simple!
			if (!ValidGUISlot(slot)) return 0;
			const CREItem* put = actor->inventory.GetSlotItem(core->QuerySlot(slot));
			// a unique item (5eunique.2da) never goes into a container
			if (!put || !Unique5e::MayLeaveInventories(*put)) return 0;
			res = core->CanMoveItem(put);
			if (!res) { //cannot move
				Log(MESSAGE, "Command", "Cannot move item, it is undroppable!");
				return 0;
			}
			si = actor->inventory.RemoveItem(core->QuerySlot(slot));
			if (!si) return 0;
			PlayItemSound(game, cmd, si->ItemResRef, ItemSoundGet);
			actor->ReinitQuickSlots();
			if (res != -1) { //it is gold!
				game.PartyGold += res;
				delete si;
			} else {
				container->AddItem(si);
			}
		}
		applied = true;
		return 1;
	}

	// the store window's buttons per store type (GemRB.GetStore's StoreButtons)
	const StoreButtonList& StoreButtons(StoreType type)
	{
		static const EnumArray<StoreType, StoreButtonList> buttons {
			StoreButtonList { // store
					  StoreActionType::BuySell,
					  StoreActionType::Identify | StoreActionType::Optional,
					  StoreActionType::Steal | StoreActionType::Optional,
					  StoreActionType::Donate | StoreActionType::Optional,
					  StoreActionType::Cure | StoreActionType::Optional,
					  StoreActionType::Drink | StoreActionType::Optional,
					  StoreActionType::RoomRent | StoreActionType::Optional },
			StoreButtonList { // tavern
					  StoreActionType::Drink,
					  StoreActionType::BuySell | StoreActionType::Optional,
					  StoreActionType::Identify | StoreActionType::Optional,
					  StoreActionType::Steal | StoreActionType::Optional,
					  StoreActionType::Donate | StoreActionType::Optional,
					  StoreActionType::Cure | StoreActionType::Optional,
					  StoreActionType::RoomRent | StoreActionType::Optional },
			StoreButtonList { // inn
					  StoreActionType::RoomRent,
					  StoreActionType::BuySell | StoreActionType::Optional,
					  StoreActionType::Drink | StoreActionType::Optional,
					  StoreActionType::Steal | StoreActionType::Optional,
					  StoreActionType::Identify | StoreActionType::Optional,
					  StoreActionType::Donate | StoreActionType::Optional,
					  StoreActionType::Cure | StoreActionType::Optional },
			StoreButtonList { // temple
					  StoreActionType::Cure,
					  StoreActionType::Donate | StoreActionType::Optional,
					  StoreActionType::BuySell | StoreActionType::Optional,
					  StoreActionType::Identify | StoreActionType::Optional,
					  StoreActionType::Steal | StoreActionType::Optional,
					  StoreActionType::Drink | StoreActionType::Optional,
					  StoreActionType::RoomRent | StoreActionType::Optional },
			StoreButtonList { // iwd container
					  StoreActionType::BuySell,
					  StoreActionType::None, StoreActionType::None, StoreActionType::None, StoreActionType::None, StoreActionType::None, StoreActionType::None },
			StoreButtonList { // no need to steal from your own container (original engine had STEAL instead of DRINK)
					  StoreActionType::BuySell,
					  StoreActionType::Identify | StoreActionType::Optional,
					  StoreActionType::Drink | StoreActionType::Optional,
					  StoreActionType::Cure | StoreActionType::Optional,
					  StoreActionType::None, StoreActionType::None, StoreActionType::None },
			StoreButtonList { // gemrb specific store type: (temple 2), added steal, removed identify
					  StoreActionType::BuySell,
					  StoreActionType::Steal | StoreActionType::Optional,
					  StoreActionType::Donate | StoreActionType::Optional,
					  StoreActionType::Cure | StoreActionType::Optional,
					  StoreActionType::None, StoreActionType::None, StoreActionType::None }
		};
		return buttons[std::min(type, StoreType::Bag)];
	}

	StoreActionFlags StoreButtonBit(StoreActionType action)
	{
		// buy/sell, identify, steal, cure, donate, drink, rent
		static const EnumArray<StoreActionType, StoreActionFlags> bits { StoreActionFlags::Buy | StoreActionFlags::Sell, StoreActionFlags::ID, StoreActionFlags::Steal,
										 StoreActionFlags::Cure, StoreActionFlags::Donate, StoreActionFlags::Drink, StoreActionFlags::Rent };
		action &= ~StoreActionType::Optional;
		if (action >= StoreActionType::count) return StoreActionFlags::None;
		return bits[action];
	}

	bool StoreOffers(const Store& store, StoreActionType action)
	{
		for (StoreActionType button : StoreButtons(store.Type)) {
			const bool optional = bool(button & StoreActionType::Optional);
			button &= ~StoreActionType::Optional;
			if (button != action) continue;
			return !optional || bool(store.Flags & StoreButtonBit(button));
		}
		return false;
	}

	StoreActionFlags StoreItemActions(const Store& store, const Store* rhstore, const Actor& actor, int slot, int type)
	{
		ResRef itemRef;
		ieDword flags;
		if (type) {
			const Store* from = type == 2 ? rhstore : &store;
			const STOItem* si = from && slot >= 0 ? from->GetItem(unsigned(slot), true) : nullptr;
			if (!si) return StoreActionFlags::None;
			itemRef = si->ItemResRef;
			flags = si->Flags;
		} else {
			const CREItem* si = ValidGUISlot(slot) ? actor.inventory.GetSlotItem(core->QuerySlot(slot)) : nullptr;
			if (!si) return StoreActionFlags::None;
			itemRef = si->ItemResRef;
			flags = si->Flags;
		}
		const Item* item = gamedata->GetItem(itemRef, true);
		if (!item) return StoreActionFlags::None;

		StoreActionFlags ret = store.AcceptableItemType(item->ItemType, flags, type == 0 || type == 2);
		if (actor.GetBase(IE_PICKPOCKET) <= 0) {
			ret &= ~StoreActionFlags::Steal;
		}
		// no bag into itself
		if (itemRef == store.Name) {
			ret &= ~StoreActionFlags::Sell;
		}
		// reports the selection too
		if (flags & IE_INV_ITEM_SELECTED) {
			ret |= StoreActionFlags::Select;
		}
		// no overstuffed bags
		if (store.Capacity && store.Capacity <= store.GetRealStockSize()) {
			ret = (ret | StoreActionFlags::Capacity) & ~StoreActionFlags::Sell;
		}
		// buying into a bag respects the bag's limits
		if (rhstore && type != 0) {
			StoreActionFlags accept = rhstore->AcceptableItemType(item->ItemType, flags, true);
			if (!(accept & StoreActionFlags::Sell)) {
				ret &= ~StoreActionFlags::Buy;
			}
			if (!(accept & StoreActionFlags::Buy)) {
				ret &= ~StoreActionFlags::Sell;
			}
			if (rhstore->Capacity && rhstore->Capacity <= rhstore->GetRealStockSize()) {
				ret = (ret | StoreActionFlags::Capacity) & ~StoreActionFlags::Buy;
			}
		}
		gamedata->FreeItem(item, itemRef, false);
		return ret;
	}

	static int64_t FloorDiv(int64_t a, int64_t b)
	{
		int64_t q = a / b;
		if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
		return q;
	}

	int StoreItemPrice(const Game& game, const Store& store, const Actor& actor, const Item& item, ieWord usages, bool storeBuys)
	{
		int64_t price = item.Price;
		if (item.MaxStackAmount > 1) {
			price *= usages;
		} else if (!item.extHeaders.empty() && item.extHeaders.back().Charges > 0) {
			price = FloorDiv(price * usages, item.extHeaders.back().Charges);
		}

		// the store's markup, in percent
		int64_t mod;
		const bool mercantile = actor.GetFeat(Feat::MercantileBackground) != 0;
		if (storeBuys) {
			mod = int64_t(store.BuyMarkup) + (mercantile ? 5 : 0);
			// depreciation: each one in stock lowers the offer (not for jewelry), down to 20 %
			unsigned int found = store.FindItem(item.Name, false);
			const STOItem* si = found == unsigned(-1) ? nullptr : store.GetItem(found, true);
			int64_t count = si && si->InfiniteSupply != -1 ? si->AmountInStock : 0;
			if (count) {
				AutoTable types = gamedata->LoadTable("itemtype");
				if (types) {
					for (const char* jewelry : { "GEM", "RING", "AMULET" }) {
						if (types->GetRowIndex(TableMgr::key_t(jewelry)) == item.ItemType) count = 0;
					}
				}
				mod -= count * int64_t(store.DepreciationRate);
				mod = std::max<int64_t>(mod, 20);
			}
		} else {
			mod = int64_t(store.SellMarkup) - (mercantile ? 5 : 0);
			// the charisma of the party's best talker (the first one with the highest)
			int charisma = 0;
			const Actor* talker = &actor;
			for (int i = 1; i <= game.GetPartySize(false); ++i) {
				const Actor* pc = game.FindPC(unsigned(i));
				if (pc && int(pc->GetStat(IE_CHR)) > charisma) {
					charisma = int(pc->GetStat(IE_CHR));
					talker = pc;
				}
			}
			mod += core->GetCharismaBonus(int(talker->GetStat(IE_CHR)) - 1, 0);
			// the reputation (not in iwd2 and pst)
			if (!core->HasFeature(GFFlags::RULES_3ED) && !core->HasFeature(GFFlags::PST_STATE_FLAGS) && !(store.Flags & StoreActionFlags::NoRepAdj)) {
				AutoTable repmod = gamedata->LoadTable("repmodst");
				if (repmod) {
					const int column = int(game.Reputation / 10) - 1;
					mod = FloorDiv(mod * repmod->QueryFieldSigned<int>(0, TableMgr::index_t(column)), 100);
				}
			}
		}

		int64_t effective = FloorDiv(price * mod, 100);
		// even 1 gp items are worth 1 gp
		if (effective == 0 && item.Price > 0) effective = 1;
		return int(std::max<int64_t>(std::min<int64_t>(effective, std::numeric_limits<int>::max()), std::numeric_limits<int>::min()));
	}

	int StoreCurePrice(const Store& store, size_t cure, const Actor& patient)
	{
		const STOCure* entry = cure < store.cures.size() ? store.cures[cure] : nullptr;
		if (!entry) return -1;
		const bool raise = entry->CureResRef == ResRef("sppr504");
		const bool resurrect = entry->CureResRef == ResRef("sppr712");
		if (raise || resurrect) {
			AutoTable prices = gamedata->LoadTable("raisdead");
			if (prices) {
				int raising = prices->QueryFieldSigned<int>(fmt::format("{}", patient.GetStat(IE_CLASSLEVELSUM)), "VALUE");
				return resurrect ? int(FloorDiv(150 * int64_t(raising), 100)) : raising;
			}
		}
		return int(entry->Price);
	}

	// a donation of donation gold: the reputation it buys (reputatio.2da), as GemRB.IncreaseReputation
	static int DonationIncrease(int donation)
	{
		if (donation < 0 || gamedata->GetReputationMod(8) > donation) return 0;
		return gamedata->GetReputationMod(4);
	}

	static bool Pay(Game& game, int64_t price)
	{
		if (price < 0 || price > int64_t(game.PartyGold)) return false;
		game.PartyGold -= ieDword(price);
		return true;
	}

	// the actor's GUI inventory slots (GemRB.GetSlots (pc, SLOT_INVENTORY)) with a selected item
	static std::vector<int> SelectedInventorySlots(const Actor* actor)
	{
		std::vector<int> slots;
		for (int i = 0; i < int(core->SlotTypes); ++i) {
			int id = core->QuerySlot(i);
			if ((core->QuerySlotType(id) & SLOT_INVENTORY) != SLOT_INVENTORY) continue;
			const CREItem* item = actor->inventory.GetSlotItem(id);
			if (item && (item->Flags & IE_INV_ITEM_SELECTED)) slots.push_back(i);
		}
		return slots;
	}

	static int ItemPrice(const Game& game, const Store* store, const Actor* actor, const ResRef& itemRef, ieWord usages, bool storeBuys)
	{
		const Item* item = gamedata->GetItem(itemRef, true);
		if (!item) return 0;
		int price = StoreItemPrice(game, *store, *actor, *item, usages, storeBuys);
		gamedata->FreeItem(item, itemRef, false);
		return price;
	}

	// the thief is thrown out: the store closes (as GUISTORE.StealPressed's CloseStoreWindow did),
	// so its detail tells every client and their store windows close (fork/CLIENT.md §10)
	static void CloseStoreAfterTheft(Game& game)
	{
		const Store* store = core->GetCurrentStore();
		if (!store) return;
		const ResRef name = store->Name;
		core->CloseCurrentStore();
		CommandDetail::CloseBags(game, name);
	}

	// a failed theft: the owner notices (GemRB.StealFailed); store is invalid afterwards
	static int StealFailed(Game& game, const Store* store, Actor* actor)
	{
		Map* map = actor->GetCurrentArea();
		Actor* owner = map ? map->GetActorByGlobalID(store->GetOwnerID()) : nullptr;
		if (!owner) owner = game.GetActorByGlobalID(store->GetOwnerID());
		if (!owner) {
			Log(WARNING, "Command", "No owner found!");
			CloseStoreAfterTheft(game);
			return ASI_FAILED;
		}
		// apply the reputation penalty
		int repmod = gamedata->GetReputationMod(2);
		if (repmod) {
			game.SetReputation(game.Reputation + repmod);
		}
		if (core->HasFeature(GFFlags::STEAL_IS_ATTACK)) {
			owner->AttackedBy(actor);
		}
		owner->AddTrigger(TriggerEntry(trigger_stealfailed, actor->GetGlobalID()));
		CloseStoreAfterTheft(game);
		return ASI_SUCCESS;
	}

	// GUISTORE's buy, sell, identify and steal buttons, priced here
	static int Trade(Game& game, const Command& cmd, Store* store, Store* rhstore, Actor* actor, bool& applied)
	{
		const auto action = static_cast<StoreActionFlags>(cmd.ints[1]);
		switch (action) {
			case StoreActionFlags::Buy:
				{
					if (!StoreOffers(*store, StoreActionType::BuySell)) return ASI_FAILED;
					// the selected store items, the last first (a sold out one is removed)
					std::vector<std::pair<unsigned int, int>> picks;
					int64_t total = 0;
					for (unsigned int i = store->GetRealStockSize(); i-- > 0;) {
						const STOItem* si = store->GetItem(i, true);
						if (!si || !(si->Flags & IE_INV_ITEM_SELECTED) || !si->PurchasedAmount) continue;
						if (!bool(StoreItemActions(*store, rhstore, *actor, int(i), 1) & StoreActionFlags::Buy)) continue;
						int unit = std::max(1, ItemPrice(game, store, actor, si->ItemResRef, si->Usages[0], false));
						total += int64_t(unit) * si->PurchasedAmount;
						picks.emplace_back(i, unit);
					}
					if (picks.empty() || total > int64_t(game.PartyGold)) return ASI_FAILED;
					applied = true;
					int res = ASI_FAILED;
					for (const auto& pick : picks) {
						int moved = 0;
						if (ChangeStoreItem(game, cmd, store, rhstore, int(pick.first), actor, action, &moved) == ASI_SUCCESS) res = ASI_SUCCESS;
						Pay(game, int64_t(pick.second) * moved);
					}
					return res;
				}
			case StoreActionFlags::Sell:
				{
					if (!StoreOffers(*store, StoreActionType::BuySell)) return ASI_FAILED;
					// priced before anything is sold (the stock changes the offers)
					std::vector<std::pair<int, int64_t>> picks;
					if (rhstore) {
						for (unsigned int i = rhstore->GetRealStockSize(); i-- > 0;) {
							const STOItem* si = rhstore->GetItem(i, true);
							if (!si || !(si->Flags & IE_INV_ITEM_SELECTED)) continue;
							StoreActionFlags valid = StoreItemActions(*store, rhstore, *actor, int(i), 2);
							if (!bool(valid & StoreActionFlags::Sell)) continue;
							int unit = bool(valid & StoreActionFlags::ID) ? 1 : ItemPrice(game, store, actor, si->ItemResRef, si->Usages[0], true);
							picks.emplace_back(int(i), unit);
						}
					} else {
						for (int slot : SelectedInventorySlots(actor)) {
							StoreActionFlags valid = StoreItemActions(*store, rhstore, *actor, slot, 0);
							if (!bool(valid & StoreActionFlags::Sell)) continue;
							const CREItem* si = actor->inventory.GetSlotItem(core->QuerySlot(slot));
							int price = bool(valid & StoreActionFlags::ID) ? 1 : ItemPrice(game, store, actor, si->ItemResRef, si->Usages[0], true);
							picks.emplace_back(slot, price);
						}
					}
					applied = !picks.empty();
					int res = ASI_FAILED;
					for (const auto& pick : picks) {
						int moved = 0;
						if (ChangeStoreItem(game, cmd, store, rhstore, pick.first, actor, action, &moved) == ASI_SUCCESS) res = ASI_SUCCESS;
						const int64_t earned = std::max<int64_t>(0, pick.second * moved);
						game.PartyGold = ieDword(std::min<int64_t>(int64_t(game.PartyGold) + earned, std::numeric_limits<ieDword>::max()));
					}
					return res;
				}
			case StoreActionFlags::ID:
				{
					if (!StoreOffers(*store, StoreActionType::Identify)) return ASI_FAILED;
					std::vector<int> picks;
					for (int slot : SelectedInventorySlots(actor)) {
						if (bool(StoreItemActions(*store, nullptr, *actor, slot, 0) & StoreActionFlags::ID)) picks.push_back(slot);
					}
					if (picks.empty() || !Pay(game, int64_t(store->IDPrice) * int64_t(picks.size()))) return ASI_FAILED;
					applied = true;
					for (int slot : picks) {
						ChangeStoreItem(game, cmd, store, nullptr, slot, actor, action);
					}
					return ASI_SUCCESS;
				}
			case StoreActionFlags::Steal:
				{
					if (!StoreOffers(*store, StoreActionType::Steal)) return ASI_FAILED;
					if (!bool(StoreItemActions(*store, rhstore, *actor, cmd.ints[0], 1) & StoreActionFlags::Steal)) return ASI_FAILED;
					// a percentage check: difficulty 0 and skill 50 succeeds half the time
					int difficulty = core->Roll(1, 100, store->StealFailureChance);
					applied = true;
					if (int(actor->GetStat(IE_PICKPOCKET)) > difficulty) {
						return ChangeStoreItem(game, cmd, store, rhstore, cmd.ints[0], actor, action) == ASI_SUCCESS ? ASI_SUCCESS : ASI_PARTIAL;
					}
					StealFailed(game, store, actor);
					return ASI_FAILED;
				}
			default:
				return ASI_FAILED;
		}
	}

	int ApplyStoreItem(Game& game, const Command& cmd, bool& applied)
	{
		if (cmd.ints[3] == 4) { // a donation (GemRB.IncreaseReputation); the party pays it
			if (cmd.ints[0] < 0 || !Pay(game, cmd.ints[0])) return 0;
			const int increase = DonationIncrease(cmd.ints[0]);
			if (increase) game.SetReputation(ieDword(int(game.Reputation) + increase));
			applied = true;
			return increase;
		}
		Store* store = cmd.resref.IsEmpty() ? nullptr : gamedata->GetStore(cmd.resref);
		if (!store) return ASI_FAILED;
		Store* rhstore = cmd.text.empty() ? nullptr : gamedata->GetStore(ResRef(cmd.text.c_str()));
		Actor* actor = cmd.actors.empty() ? nullptr : FindCommandable(game, cmd.actors[0]);

		int res = ASI_FAILED;
		switch (cmd.ints[3]) {
			case 0: // ChangeStoreItem
				{
					if (!actor) return ASI_FAILED;
					auto action = static_cast<StoreActionFlags>(cmd.ints[1]);
					if (bool(action & StoreActionFlags::Select)) {
						res = ChangeSelectedStoreItem(store, rhstore, cmd.ints[0], actor, action ^ StoreActionFlags::Select);
					} else {
						res = ChangeStoreItem(game, cmd, store, rhstore, cmd.ints[0], actor, action);
					}
					break;
				}
			case 1: // SetPurchasedAmount
				{
					const Store* target = cmd.ints[2] ? rhstore : store;
					STOItem* si = target && cmd.ints[0] >= 0 ? target->GetItem(unsigned(cmd.ints[0]), true) : nullptr;
					if (!si || cmd.ints[1] < 0) return ASI_FAILED;
					ieDword amount = ieDword(cmd.ints[1]);
					if (si->InfiniteSupply != -1 && si->AmountInStock < amount) {
						amount = si->AmountInStock;
					}
					si->PurchasedAmount = static_cast<ieWord>(amount);
					if (amount) {
						si->Flags |= IE_INV_ITEM_SELECTED;
					} else {
						si->Flags &= ~IE_INV_ITEM_SELECTED;
					}
					res = ASI_SUCCESS;
					break;
				}
			case 2: // StealFailed
				if (!actor) return ASI_FAILED;
				res = StealFailed(game, store, actor);
				break;
			case 3: // one of the store's cures on actors[0] (GemRB.ApplySpell from the temple window), paid
				{
					if (!actor || cmd.ints[0] < 0 || !StoreOffers(*store, StoreActionType::Cure)) return ASI_FAILED;
					const int price = StoreCurePrice(*store, size_t(cmd.ints[0]), *actor);
					if (price < 0 || !Pay(game, price)) return ASI_FAILED;
					// cast by the store's owner (ints[1] = 1) when there is one, else by the patient
					Scriptable* caster = actor;
					if (cmd.ints[1]) {
						Map* map = actor->GetCurrentArea();
						Actor* owner = map ? map->GetActorByGlobalID(store->GetOwnerID()) : nullptr;
						if (!owner) owner = game.GetActorByGlobalID(store->GetOwnerID());
						if (owner) caster = owner;
					}
					core->ApplySpell(store->cures[size_t(cmd.ints[0])]->CureResRef, actor, caster, 0);
					res = ASI_SUCCESS;
					break;
				}
			case 5: // a trade (StoreActionFlags ints[1]: the selection bought, sold or identified, or store item ints[0] stolen)
				if (!actor) return ASI_FAILED;
				return Trade(game, cmd, store, rhstore, actor, applied);
			case 6: // drink ints[0] for actors[0] (the tavern's rumour window)
				{
					const STODrink* drink = cmd.ints[0] >= 0 && size_t(cmd.ints[0]) < store->drinks.size() ? store->drinks[size_t(cmd.ints[0])] : nullptr;
					if (!actor || !drink || !StoreOffers(*store, StoreActionType::Drink)) return ASI_FAILED;
					const ieDword intoxication = actor->GetBase(IE_INTOXICATION);
					if (intoxication > 80 || !Pay(game, drink->Price)) return ASI_FAILED;
					SetCreatureStat(actor, IE_INTOXICATION, intoxication + drink->Strength, true);
					res = ASI_SUCCESS;
					break;
				}
			case 7: // room ints[0] rented (the inn's window; the rest is a separate command)
				{
					if (cmd.ints[0] < 0 || cmd.ints[0] >= int(store->RoomPrices.size()) || !(store->AvailableRooms & (1u << cmd.ints[0]))) return ASI_FAILED;
					if (!StoreOffers(*store, StoreActionType::RoomRent) || !Pay(game, store->RoomPrices[size_t(cmd.ints[0])])) return ASI_FAILED;
					res = ASI_SUCCESS;
					break;
				}
			default:
				return ASI_FAILED;
		}
		applied = res != ASI_FAILED;
		return res;
	}

	int PredictItemCommand(const Game& game, const Command& cmd)
	{
		const Actor* actor = cmd.actors.empty() ? nullptr : game.GetActorByGlobalID(cmd.actors[0]);
		switch (cmd.verb) {
			case CommandVerb::PickUpItem:
				if (!actor || WillHold(game, cmd.seat)) return 0;
				if (cmd.ints[2]) return 1;
				return ValidGUISlot(cmd.ints[0]) && actor->inventory.GetSlotItem(core->QuerySlot(cmd.ints[0])) ? 1 : 0;
			case CommandVerb::DropItem:
				return actor && WillHold(game, cmd.seat) ? ASI_SUCCESS : ASI_FAILED;
			case CommandVerb::ContainerItem:
				return actor ? 1 : 0;
			case CommandVerb::StoreItem:
				if (cmd.ints[3] == 4) return cmd.ints[0] >= 0 && ieDword(cmd.ints[0]) <= game.PartyGold ? DonationIncrease(cmd.ints[0]) : 0;
				return gamedata->GetStore(cmd.resref) ? ASI_SUCCESS : ASI_FAILED;
			default:
				return 0;
		}
	}

	// --- bags of holding (CommandVerb::Bag) -------------------------------------------------

	static bool Refuse(std::string* reason, const char* why)
	{
		if (reason) *reason = why;
		return false;
	}

	static bool IsBagIn(const Actor* actor, int slot, const ResRef& bag)
	{
		if (!actor || bag.IsEmpty() || !PlainResRef(bag) || slot < 0 || slot >= int(actor->inventory.GetSlotCount())) return false;
		const CREItem* held = actor->inventory.GetSlotItem(ieDword(slot));
		if (!held || held->ItemResRef != bag) return false;
		// GemRB.GetItem's CAN_STUFF: a bag item type with a store of its own
		const Item* item = gamedata->GetItem(bag, true);
		if (!item) return false;
		const bool isBag = core->CheckItemType(item, SLOT_BAG) && gamedata->Exists(bag, IE_STO_CLASS_ID, true);
		gamedata->FreeItem(item, bag, false);
		return isBag;
	}

	bool CheckBag(const Game& game, const Command& cmd, bool host, std::string* reason)
	{
		if (cmd.target) return Refuse(reason, "no target");
		if (cmd.ints[1] == 0) return true; // closing the seat's bag
		if (cmd.ints[1] != 1 || (cmd.ints[2] != 0 && cmd.ints[2] != 1)) return Refuse(reason, "bag operation");
		const Store* current = core->GetCurrentStore();
		if (cmd.actors.empty()) {
			if (!host) return Refuse(reason, "host-only store");
			return cmd.ints[2] == 1 && PlainResRef(cmd.resref);
		}
		const Actor* actor = cmd.actors.size() == 1 ? FindCommandable(game, cmd.actors[0]) : nullptr;
		if (!actor) return Refuse(reason, "no such commandable actor");
		if (!IsBagIn(actor, cmd.ints[0], cmd.resref)) return Refuse(reason, "no bag in that slot");
		if (cmd.ints[2] == 0) {
			// beside the open store (not beside itself)
			if (!current || current->Name == cmd.resref) return Refuse(reason, "no store to trade with");
		} else if (current && current->Name != cmd.resref && !host) {
			return Refuse(reason, "another store is open");
		}
		return true;
	}

	// saves a right-hand bag's store to the cache unless it is still in use
	static void SaveBag(const Game& game, const ResRef& bag)
	{
		const Store* current = core->GetCurrentStore();
		if (current && current->Name == bag) return;
		for (const auto& open : game.GetOpenBags()) {
			if (open.second.store == bag) return;
		}
		gamedata->SaveStore(gamedata->GetStore(bag));
	}

	static void CloseBag(Game& game, uint8_t seat)
	{
		const Game::OpenBag* bag = game.GetOpenBag(seat);
		if (!bag) return;
		const ResRef store = bag->store;
		const bool inventory = bag->inventory;
		game.SetOpenBag(seat, nullptr);
		if (!inventory) SaveBag(game, store);
	}

	bool ApplyBag(Game& game, const Command& cmd)
	{
		const bool host = cmd.seat == game.GetCommandQueue().hostSeat;
		if (!CheckBag(game, cmd, host, nullptr)) return false;
		if (cmd.ints[1] == 0) {
			const Game::OpenBag* bag = game.GetOpenBag(cmd.seat);
			if (!bag || bag->inventory) return false;
			CloseBag(game, cmd.seat);
			return true;
		}
		if (cmd.actors.empty()) { // GemRB.EnterStore of any store (host)
			return core->SetCurrentStore(cmd.resref, 0) != nullptr;
		}
		CloseBag(game, cmd.seat);
		if (cmd.ints[2] == 1) {
			if (!core->SetCurrentStore(cmd.resref, 0)) return false;
		} else if (!gamedata->GetStore(cmd.resref)) {
			return false;
		}
		const Game::OpenBag bag { cmd.actors[0], cmd.resref, cmd.ints[2] == 1 };
		game.SetOpenBag(cmd.seat, &bag);
		return true;
	}

	void CloseBags(Game& game, const ResRef& store)
	{
		// the store window closed: its bag windows, and the bags opened beside it
		std::vector<uint8_t> seats;
		for (const auto& open : game.GetOpenBags()) {
			if (!open.second.inventory || open.second.store == store) seats.push_back(open.first);
		}
		for (uint8_t seat : seats) {
			CloseBag(game, seat);
		}
	}

	bool CheckPeerStoreItem(const Game& game, const Command& cmd, std::string* reason)
	{
		const Store* current = core->GetCurrentStore();
		if (cmd.ints[3] == 4) { // a donation, at a temple's window
			if (!current || !StoreOffers(*current, StoreActionType::Donate)) return Refuse(reason, "no store taking donations");
			if (cmd.ints[0] < 0) return Refuse(reason, "negative donation");
			return true;
		}
		// the store the window shows, and the seat's own bag beside it
		if (!current || cmd.resref != current->Name) return Refuse(reason, "not the open store");
		if (!cmd.text.empty()) {
			const Game::OpenBag* bag = game.GetOpenBag(cmd.seat);
			if (!bag || bag->inventory || !PlainResRef(cmd.text) || ResRef(cmd.text.c_str()) != bag->store) {
				return Refuse(reason, "not the seat's open bag");
			}
		}
		const bool needsActor = cmd.ints[3] == 0 || cmd.ints[3] == 3 || cmd.ints[3] == 5 || cmd.ints[3] == 6;
		if (needsActor && (cmd.actors.size() != 1 || !FindCommandable(game, cmd.actors[0]))) return Refuse(reason, "no such commandable actor");
		const auto action = static_cast<StoreActionFlags>(cmd.ints[1]);
		switch (cmd.ints[3]) {
			case 0:
				// selecting is free; moving items without paying only between the seat's own bag and its owner
				if (bool(action & StoreActionFlags::Select)) {
					const StoreActionFlags what = action & ~StoreActionFlags::Select;
					if (what != StoreActionFlags::Buy && what != StoreActionFlags::Sell && what != StoreActionFlags::ID && what != StoreActionFlags::Steal) {
						return Refuse(reason, "store selection");
					}
					return true;
				}
				if (action == StoreActionFlags::Buy || action == StoreActionFlags::Sell) {
					const Game::OpenBag* bag = game.GetOpenBag(cmd.seat);
					if (bag && bag->inventory && bag->store == current->Name && bag->owner == cmd.actors[0]) return true;
				}
				return Refuse(reason, "unpaid trade (trades are priced by the server)");
			case 1: // the amount selected
			case 3: // a cure, paid
			case 6: // a drink, paid
			case 7: // a room, paid
				return true;
			case 5:
				if (action != StoreActionFlags::Buy && action != StoreActionFlags::Sell && action != StoreActionFlags::ID && action != StoreActionFlags::Steal) {
					return Refuse(reason, "trade action");
				}
				return true;
			case 2:
				return Refuse(reason, "the theft's roll is the server's");
			default:
				return Refuse(reason, "store operation");
		}
	}
}
}
