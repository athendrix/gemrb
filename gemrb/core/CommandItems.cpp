// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Inventory, container and store commands (fork/ARCHITECTURE.md, S3). This is the logic of the
// GemRB.DragItem/DropDraggedItem/ChangeContainerItem/ChangeStoreItem/... functions, moved out
// of GUIScript so it runs as a command. The item between picking up and dropping is held by the
// seat (Game::GetHeldItem); the GUI's dragged item only shows the local seat's. Feedback strings
// and sounds are presentation: only the issuing machine shows them.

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

#include "Audio/Playback.h"
#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"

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

		int SellBetweenStores(STOItem* si, StoreActionFlags action, Store* store)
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

		int ChangeStoreItem(const Game& game, const Command& cmd, Store* store, Store* rhstore, int slot, Actor* actor, StoreActionFlags action)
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
						if (!rhstore) {
							//the amount of items is stored in si->PurchasedAmount
							//it will adjust AmountInStock/PurchasedAmount
							actor->inventory.AddStoreItem(si, action == StoreActionFlags::Steal ? StoreActionType::Steal : StoreActionType::BuySell);
						} else {
							SellBetweenStores(si, action, rhstore);
						}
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
							int res = SellBetweenStores(si, action, store);
							//if no item remained, remove it
							if (si->AmountInStock) {
								si->Flags &= ~IE_INV_ITEM_SELECTED;
							} else {
								rhstore->RemoveItem(si);
								delete si;
							}
							return res;
						}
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
			res = core->CanMoveItem(actor->inventory.GetSlotItem(core->QuerySlot(slot)));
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

	// a temple donation: the reputation it buys (reputatio.2da), as GemRB.IncreaseReputation
	// (the gold is a separate PartyGold command, as the GUI pays)
	static int DonationIncrease(int donation)
	{
		if (donation < 0 || gamedata->GetReputationMod(8) > donation) return 0;
		return gamedata->GetReputationMod(4);
	}

	int ApplyStoreItem(Game& game, const Command& cmd, bool& applied)
	{
		if (cmd.ints[3] == 4) { // a donation (GemRB.IncreaseReputation)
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
				{
					if (!actor) return ASI_FAILED;
					Map* map = actor->GetCurrentArea();
					Actor* owner = map ? map->GetActorByGlobalID(store->GetOwnerID()) : nullptr;
					if (!owner) owner = game.GetActorByGlobalID(store->GetOwnerID());
					if (!owner) {
						Log(WARNING, "Command", "No owner found!");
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
					res = ASI_SUCCESS;
					break;
				}
			case 3: // one of the store's cures on actors[0] (GemRB.ApplySpell from the temple window)
				{
					if (!actor || cmd.ints[0] < 0 || size_t(cmd.ints[0]) >= store->cures.size() || !store->cures[size_t(cmd.ints[0])]) {
						return ASI_FAILED;
					}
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
				if (cmd.ints[3] == 4) return DonationIncrease(cmd.ints[0]);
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
		if (cmd.ints[3] == 4) return true; // a donation needs no store
		// the store the window shows, and the seat's own bag beside it
		const Store* current = core->GetCurrentStore();
		if (!current || cmd.resref != current->Name) return Refuse(reason, "not the open store");
		if (!cmd.text.empty()) {
			const Game::OpenBag* bag = game.GetOpenBag(cmd.seat);
			if (!bag || bag->inventory || !PlainResRef(cmd.text) || ResRef(cmd.text.c_str()) != bag->store) {
				return Refuse(reason, "not the seat's open bag");
			}
		}
		if (cmd.ints[3] < 0 || cmd.ints[3] > 4) return Refuse(reason, "store operation");
		return true;
	}
}
}
