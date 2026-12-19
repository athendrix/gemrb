// SPDX-FileCopyrightText: 2026 The GemRB Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Unique5e.h"

#include "ie_stats.h"
#include "strrefs.h"

#include "DisplayMessage.h"
#include "Features5e.h"
#include "Game.h"
#include "GameData.h"
#include "Interface.h"
#include "Inventory.h"
#include "Item.h"
#include "Map.h"
#include "Spell.h"
#include "Spellbook.h"
#include "Store.h"
#include "TileMap.h"

#include "GameScript/GSUtils.h"
#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"
#include "Strings/StringConversion.h"

#include <algorithm>
#include <cctype>

namespace GemRB {

namespace Unique5e {

	namespace {
		const FifthEditionRules& Rules()
		{
			return FifthEditionRules::Active();
		}

		// the row whose own item this is (not an alias)
		const FifthEditionRules::Unique* RowOf(const ResRef& item)
		{
			const auto* unique = Find(item);
			return unique && unique->item == item ? unique : nullptr;
		}

		bool Marked(const CREItem& item, const FifthEditionRules::Unique& unique)
		{
			return item.ItemResRef == unique.item && item.Usages[1] == Mark(unique) && item.Usages[2] != 0;
		}

		bool StartsWith(const String& name, const std::string& prefix)
		{
			if (prefix.empty() || name.size() < prefix.size()) return false;
			for (size_t i = 0; i < prefix.size(); ++i) {
				char16_t unit = name[i];
				if (unit >= u'a' && unit <= u'z') unit = char16_t(unit - u'a' + u'A');
				if (unit != char16_t(uint8_t(prefix[i]))) return false;
			}
			return true;
		}

		bool Dead(const Actor& actor)
		{
			return actor.GetStat(IE_STATE_ID) & STATE_DEAD;
		}

		void SetGeneration(Game& game, const FifthEditionRules::Unique& unique, ieWord generation)
		{
			game.locals[GenerationVariable(unique)] = generation;
		}

		// a new item: the row's item with its mark and the generation
		CREItem* Create(const FifthEditionRules::Unique& unique, ieWord generation)
		{
			auto* item = new CREItem();
			if (!CreateItemCore(item, unique.item, 0, Mark(unique), generation)) {
				delete item;
				return nullptr;
			}
			item->Flags |= IE_INV_ITEM_IDENTIFIED;
			return item;
		}

		// where an item is, for taking it out again
		struct Found {
			enum class Kind : uint8_t { Party,
						    Hand,
						    Creature,
						    Container,
						    Store };
			Kind kind = Kind::Party;
			Actor* actor = nullptr;
			Container* container = nullptr;
			Store* store = nullptr;
			STOItem* stored = nullptr;
			uint8_t seat = 0;
			CREItem* item = nullptr; // nullptr for a store's
			CREItem copy; // what it is (a store's item as a CREItem)
			int slot = -1;
		};

		// every item that wanted accepts, everywhere the loaded game keeps items, in a fixed order: the party, the
		// seats' hands, the game's NPCs, the loaded areas (their other creatures, then their containers and piles), the
		// loaded stores by name
		template<typename Wanted>
		std::vector<Found> Collect(Game& game, const Wanted& wanted)
		{
			std::vector<Found> found;
			auto fromInventory = [&found, &wanted](Inventory& inventory, Found::Kind kind, Actor* actor, Container* container) {
				for (int slot = 0; slot < inventory.GetSlotCount(); ++slot) {
					CREItem* item = inventory.GetSlotItem(ieDword(slot));
					if (!item || !wanted(item->ItemResRef)) continue;
					Found where;
					where.kind = kind;
					where.actor = actor;
					where.container = container;
					where.item = item;
					where.copy = *item;
					where.slot = slot;
					found.push_back(where);
				}
			};
			for (int i = 0; i < game.GetPartySize(false); ++i) {
				Actor* pc = game.GetPC(size_t(i), false);
				if (pc) fromInventory(pc->inventory, Found::Kind::Party, pc, nullptr);
			}
			for (const auto& held : game.GetHeldItems()) {
				if (!held.second || !wanted(held.second->ItemResRef)) continue;
				Found where;
				where.kind = Found::Kind::Hand;
				where.seat = held.first;
				where.item = held.second;
				where.copy = *held.second;
				found.push_back(where);
			}
			for (int i = 0; i < game.GetNPCCount(); ++i) {
				Actor* npc = game.GetNPC(unsigned(i));
				if (npc && !npc->InParty) fromInventory(npc->inventory, Found::Kind::Creature, npc, nullptr);
			}
			for (size_t m = 0; m < game.GetLoadedMapCount(); ++m) {
				Map* map = game.GetMap(unsigned(m));
				if (!map) continue;
				for (Actor* actor : map->GetAllActors()) {
					if (actor->InParty || game.InStore(actor) >= 0) continue;
					fromInventory(actor->inventory, Found::Kind::Creature, actor, nullptr);
				}
				const TileMap* tiles = map->GetTileMap();
				for (size_t c = 0; tiles && c < tiles->GetContainerCount(); ++c) {
					Container* container = tiles->GetContainer(c);
					if (container) fromInventory(container->inventory, Found::Kind::Container, nullptr, container);
				}
			}
			std::vector<const Store*> stores = gamedata->GetLoadedStores();
			std::sort(stores.begin(), stores.end(), [](const Store* a, const Store* b) { return a->Name < b->Name; });
			for (const Store* constStore : stores) {
				// the loaded stores are the game data's own (GetStore hands them out for changing)
				Store* store = gamedata->GetStore(constStore->Name);
				if (!store) continue;
				for (STOItem* stored : store->items) {
					if (!stored || !wanted(stored->ItemResRef)) continue;
					Found where;
					where.kind = Found::Kind::Store;
					where.store = store;
					where.stored = stored;
					where.copy = CREItem(stored);
					found.push_back(where);
				}
			}
			return found;
		}

		// takes the item out of where it is (the caller owns it then; nullptr: it wasn't there any more)
		CREItem* Take(Game& game, const Found& where)
		{
			switch (where.kind) {
				case Found::Kind::Party:
				case Found::Kind::Creature:
					if (where.actor->inventory.GetSlotItem(ieDword(where.slot)) != where.item) return nullptr;
					return where.actor->inventory.RemoveItem(unsigned(where.slot));
				case Found::Kind::Hand:
					if (game.GetHeldItem(where.seat) != where.item) return nullptr;
					game.SetHeldItem(where.seat, nullptr);
					return where.item;
				case Found::Kind::Container:
					for (int slot = 0; slot < where.container->inventory.GetSlotCount(); ++slot) {
						if (where.container->inventory.GetSlotItem(ieDword(slot)) == where.item) {
							return where.container->RemoveItem(unsigned(slot), 0);
						}
					}
					return nullptr;
				case Found::Kind::Store:
					{
						const auto& items = where.store->items;
						if (std::find(items.begin(), items.end(), where.stored) == items.end()) return nullptr;
						auto* item = new CREItem(where.stored);
						where.store->RemoveItem(where.stored);
						delete where.stored;
						return item;
					}
			}
			return nullptr;
		}

		void Destroy(Game& game, const Found& where)
		{
			delete Take(game, where);
		}

		// the one item comes home from where it is: it stays when there is no home for it
		bool ComeHome(Game& game, const FifthEditionRules::Unique& unique, const Found& where)
		{
			Actor* home = Home(game, unique, where.actor);
			if (!home) return false;
			CREItem* item = Take(game, where);
			if (!item) return false;
			if (Give(*home, item)) {
				Log(MESSAGE, "Unique5e", "{} came home to {}", unique.item, fmt::WideToChar { home->GetShortName() });
				if (core->GetGame() == &game) displaymsg->DisplayMsgCentered(HCStrings::GotItem, FT_ANY, GUIColors::XPCHANGE);
				return true;
			}
			// put back where it was (an inventory slot it just left, a container, a hand)
			switch (where.kind) {
				case Found::Kind::Party:
				case Found::Kind::Creature:
					if (where.actor->inventory.AddSlotItem(item, where.slot) == ASI_SUCCESS) return false;
					break;
				case Found::Kind::Hand:
					game.SetHeldItem(where.seat, item);
					return false;
				case Found::Kind::Container:
					where.container->AddItem(item);
					return false;
				case Found::Kind::Store:
					break;
			}
			Map* map = where.actor ? where.actor->GetCurrentArea() : nullptr;
			if (map) {
				map->AddItemToLocation(where.actor->Pos, item);
			} else if (!Give(*home, item)) {
				// nowhere at all: the protagonist's feet
				Map* homeMap = home->GetCurrentArea();
				if (homeMap) {
					homeMap->AddItemToLocation(home->Pos, item);
				} else {
					Log(ERROR, "Unique5e", "{} has nowhere to go", unique.item);
					delete item;
				}
			}
			return false;
		}

		// the copy (on a creature) becomes the one item, in the same slot
		bool Convert(Game& game, const FifthEditionRules::Unique& unique, const Found& where, ieWord generation)
		{
			Inventory& inventory = where.actor->inventory;
			const bool equipped = inventory.GetEquippedSlot() == where.slot;
			const int code = inventory.GetEquipped();
			const int header = inventory.GetEquippedHeader();
			CREItem* item = Create(unique, generation);
			if (!item) return false;
			delete Take(game, where);
			if (inventory.AddSlotItem(item, where.slot) != ASI_SUCCESS && !Give(*where.actor, item)) {
				Map* map = where.actor->GetCurrentArea();
				if (map) {
					map->AddItemToLocation(where.actor->Pos, item);
				} else {
					delete item;
					return false;
				}
			}
			if (equipped && inventory.GetSlotItem(ieDword(where.slot)) == item) {
				inventory.SetEquippedSlot(ieWordSigned(code), ieWord(header));
			}
			SetGeneration(game, unique, generation);
			return true;
		}

		bool IsInnate(const ResRef& spell)
		{
			const Spell* loaded = gamedata->GetSpell(spell, true);
			if (!loaded) return false;
			const bool innate = loaded->SpellType == IE_SPL_INNATE;
			gamedata->FreeSpell(loaded, spell, false);
			return innate;
		}

		Holder<CREKnownSpell> KnownInnate(const Spellbook& book, const ResRef& spell)
		{
			for (unsigned int level = 0; level < book.GetSpellLevelCount(IE_SPELL_TYPE_INNATE); ++level) {
				for (unsigned int i = 0; i < book.GetKnownSpellsCount(IE_SPELL_TYPE_INNATE, level); ++i) {
					Holder<CREKnownSpell> known = book.GetKnownSpell(IE_SPELL_TYPE_INNATE, level, i);
					if (known && known->SpellResRef == spell) return known;
				}
			}
			return nullptr;
		}

		// the runes of a party member: known (memorised uses times) while it wants them, gone otherwise
		void SetRunes(Actor& pc, const FifthEditionRules::Unique& unique, bool bearer)
		{
			const int level = Rules().ProficiencyLevel(pc);
			for (const auto& rune : unique.runes) {
				Spellbook& book = pc.spellbook;
				const bool want = bearer && level >= rune.level;
				const bool known = book.KnowSpell(rune.spell, IE_SPELL_TYPE_INNATE);
				if (!want) {
					if (known) book.RemoveSpell(rune.spell);
					continue;
				}
				// (only innate spells: anything else would go into another book, again and again)
				if (!known && !IsInnate(rune.spell)) continue;
				// (LearnSpell reports a level 0 ability as invalid although it learnt it: ask the book)
				if (!known) pc.LearnSpell(rune.spell, LS_MEMO);
				if (!book.KnowSpell(rune.spell, IE_SPELL_TYPE_INNATE)) continue;
				// the further uses: more memorisations of the known ability
				int have = int(book.GetMemorizedSpellsCount(rune.spell, IE_SPELL_TYPE_INNATE, false));
				Holder<CREKnownSpell> ability = KnownInnate(book, rune.spell);
				while (ability && have < rune.uses && book.MemorizeSpell(ability, true)) {
					++have;
				}
			}
		}

		int Settle(Game& game, const FifthEditionRules::Unique& unique)
		{
			int gone = 0;
			ieWord generation = Generation(game, unique);
			std::vector<Found> found = Collect(game, [&unique](const ResRef& item) { return unique.Matches(item); });

			// the one item (the first, should there be more), out-of-date ones, new copies
			const Found* genuine = nullptr;
			std::vector<const Found*> copies;
			for (const Found& where : found) {
				const bool marked = Marked(where.copy, unique);
				if (marked && where.copy.Usages[2] == generation) {
					if (!genuine) {
						genuine = &where;
					} else {
						Destroy(game, where);
						++gone;
					}
				} else if (marked && where.copy.Usages[2] < generation) {
					Destroy(game, where);
					++gone;
				} else {
					copies.push_back(&where);
				}
			}

			// a copy on a creature: the one item moves to it, unless a party wielder (or this creature) holds it
			for (const Found* where : copies) {
				if (where->kind != Found::Kind::Party && where->kind != Found::Kind::Creature) continue;
				const bool kept = genuine && genuine->actor &&
					(genuine->actor == where->actor || (genuine->kind == Found::Kind::Party && IsWielder(*genuine->actor, unique)));
				if (kept || generation == 0xffff) {
					Destroy(game, *where);
					++gone;
					continue;
				}
				if (genuine) {
					Destroy(game, *genuine);
					++gone;
				}
				if (!Convert(game, unique, *where, ieWord(generation + 1))) continue;
				++generation;
				Log(MESSAGE, "Unique5e", "{} now with {} (generation {})", unique.item, fmt::WideToChar { where->actor->GetShortName() }, generation);
				genuine = where;
			}
			// a copy anywhere else goes once the item exists (before, it is just an item lying somewhere)
			for (const Found* where : copies) {
				if (where->kind == Found::Kind::Party || where->kind == Found::Kind::Creature || where->kind == Found::Kind::Hand) continue;
				if (generation == 0) continue;
				Destroy(game, *where);
				++gone;
			}

			// lying in a container or on the ground, a store, or with someone dead outside the party: it comes home
			if (genuine && genuine->item) {
				const bool away = genuine->kind == Found::Kind::Container || genuine->kind == Found::Kind::Store ||
					(genuine->kind == Found::Kind::Creature && Dead(*genuine->actor));
				if (away && ComeHome(game, unique, *genuine)) genuine = nullptr;
			}

			// the start: a created party member who is a wielder gets it when it never existed
			if (unique.start && generation == 0 && !genuine) {
				for (int i = 0; i < game.GetPartySize(false); ++i) {
					Actor* pc = game.GetPC(size_t(i), false);
					if (!pc || !(pc->GetBase(IE_MC_FLAGS) & MC_EXPORTABLE) || !IsWielder(*pc, unique)) continue;
					CREItem* item = Create(unique, 1);
					if (!item) break;
					if (Give(*pc, item)) {
						SetGeneration(game, unique, 1);
						generation = 1;
						Log(MESSAGE, "Unique5e", "{} starts with {}", fmt::WideToChar { pc->GetShortName() }, unique.item);
					} else {
						delete item;
					}
					break;
				}
			}

			// the runes: every wielder in the party, while the party has it (an inventory, a seat's hand)
			if (!unique.runes.empty()) {
				bool partyHas = false;
				for (int i = 0; i < game.GetPartySize(false) && !partyHas; ++i) {
					const Actor* pc = game.GetPC(size_t(i), false);
					partyHas = pc && pc->inventory.HasItemWhere(unique.item, [](const CREItem& item) { return IsGenuine(item); });
				}
				for (const auto& held : game.GetHeldItems()) {
					if (held.second && IsGenuine(*held.second)) partyHas = true;
				}
				for (int i = 0; i < game.GetPartySize(false); ++i) {
					Actor* pc = game.GetPC(size_t(i), false);
					if (pc) SetRunes(*pc, unique, partyHas && IsWielder(*pc, unique));
				}
			}
			return gone;
		}

		// the one items the actor holds come home (when there is a home)
		void ComeHomeFrom(Game& game, Actor& actor, bool dropElse)
		{
			for (const auto& unique : Rules().uniques) {
				for (int slot = 0; slot < actor.inventory.GetSlotCount(); ++slot) {
					CREItem* item = actor.inventory.GetSlotItem(ieDword(slot));
					if (!item || item->ItemResRef != unique.item || !IsGenuine(*item)) continue;
					Found where;
					where.kind = Found::Kind::Creature;
					where.actor = &actor;
					where.item = item;
					where.copy = *item;
					where.slot = slot;
					if (ComeHome(game, unique, where) || !dropElse) continue;
					// the actor goes for good and there is no home: at its feet, to come home later
					Map* map = actor.GetCurrentArea();
					CREItem* left = map ? Take(game, where) : nullptr;
					if (left) map->AddItemToLocation(actor.Pos, left);
				}
			}
		}
	}

	const FifthEditionRules::Unique* Find(const ResRef& item)
	{
		return Rules().GetUnique(item);
	}

	ieWord Mark(const FifthEditionRules::Unique& unique)
	{
		// FNV-1a over the upper-case name, folded to 16 bits
		uint32_t hash = 2166136261u;
		for (const char* c = unique.item.c_str(); *c; ++c) {
			hash = (hash ^ uint8_t(std::toupper(uint8_t(*c)))) * 16777619u;
		}
		const auto mark = ieWord((hash >> 16) ^ (hash & 0xffff));
		return mark ? mark : 1;
	}

	ieVariable GenerationVariable(const FifthEditionRules::Unique& unique)
	{
		return ieVariable(fmt::format("B5UQ{}", unique.item));
	}

	ieWord Generation(const Game& game, const FifthEditionRules::Unique& unique)
	{
		return ieWord(std::min<ieDword>(game.GetGlobal(GenerationVariable(unique), 0), 0xffff));
	}

	bool IsGenuine(const CREItem& item)
	{
		const auto* unique = RowOf(item.ItemResRef);
		const Game* game = core->GetGame();
		return unique && game && Marked(item, *unique) && item.Usages[2] == Generation(*game, *unique);
	}

	bool IsStale(const CREItem& item)
	{
		const auto* unique = RowOf(item.ItemResRef);
		const Game* game = core->GetGame();
		return unique && game && Marked(item, *unique) && item.Usages[2] < Generation(*game, *unique);
	}

	bool IsWielder(const Actor& actor, const FifthEditionRules::Unique& unique)
	{
		for (const auto& prefix : unique.names) {
			if (StartsWith(actor.GetShortName(), prefix) || StartsWith(actor.GetLongName(), prefix)) return true;
		}
		if (unique.scripts.empty()) return false;
		std::string script = actor.GetScriptName().c_str();
		std::transform(script.begin(), script.end(), script.begin(), [](unsigned char c) { return char(std::toupper(c)); });
		return std::find(unique.scripts.begin(), unique.scripts.end(), script) != unique.scripts.end();
	}

	bool WieldRefused(const Actor& actor, const ResRef& item)
	{
		const auto* unique = Find(item);
		return unique && !IsWielder(actor, *unique);
	}

	int AttackBonus(const Actor& wielder, const WeaponInfo& wi)
	{
		if (!wi.item) return 0;
		const auto* unique = RowOf(wi.item->Name);
		if (!unique || unique->tiers.empty()) return 0;
		const CREItem* item = wielder.inventory.GetSlotItem(ieDword(wi.slot));
		if (!item || !IsGenuine(*item) || !IsWielder(wielder, *unique)) return 0;
		return unique->TierAt(Rules().ProficiencyLevel(wielder));
	}

	ieDword Enchantment(const Actor& wielder, const WeaponInfo& wi, ieDword enchantment)
	{
		const int bonus = AttackBonus(wielder, wi);
		return bonus > 0 ? std::max(enchantment, ieDword(bonus)) : enchantment;
	}

	bool Proficient(const Actor& wielder, const WeaponInfo& wi)
	{
		if (!wi.item) return false;
		const auto* unique = RowOf(wi.item->Name);
		if (!unique || !unique->proficient) return false;
		const CREItem* item = wielder.inventory.GetSlotItem(ieDword(wi.slot));
		return item && IsGenuine(*item) && IsWielder(wielder, *unique);
	}

	bool Protected(const CREItem& item)
	{
		return IsGenuine(item);
	}

	bool Movable(const CREItem& item)
	{
		return IsGenuine(item);
	}

	bool MayLeaveInventories(const CREItem& item)
	{
		return !IsGenuine(item);
	}

	bool MayGive(const CREItem& item, const Actor& actor)
	{
		return !IsGenuine(item) || actor.InParty;
	}

	int Tick(Game& game)
	{
		const FifthEditionRules& rules = Rules();
		int gone = Features5e::SettleStones(game);
		for (const auto& unique : rules.uniques) {
			gone += Settle(game, unique);
		}
		return gone;
	}

	void LeftParty(Game& game, Actor& actor)
	{
		if (Rules().uniques.empty()) return;
		ComeHomeFrom(game, actor, false);
	}

	void Removed(Game& game, Actor& actor)
	{
		if (Rules().uniques.empty()) return;
		ComeHomeFrom(game, actor, true);
	}

	Actor* Home(const Game& game, const FifthEditionRules::Unique& unique, const Actor* leaving)
	{
		for (int i = 0; i < game.GetPartySize(false); ++i) {
			Actor* pc = game.GetPC(size_t(i), false);
			if (pc && pc != leaving && !Dead(*pc) && IsWielder(*pc, unique)) return pc;
		}
		for (int i = 0; i < game.GetPartySize(false); ++i) {
			Actor* pc = game.GetPC(size_t(i), false);
			if (pc && pc != leaving) return pc;
		}
		return nullptr;
	}

	int DestroyEverywhere(Game& game, const std::function<bool(const ResRef&)>& named, const std::function<bool(const CREItem&)>& which)
	{
		int gone = 0;
		for (const Found& where : Collect(game, named)) {
			if (!which(where.copy)) continue;
			Destroy(game, where);
			++gone;
		}
		return gone;
	}

	bool Give(Actor& actor, CREItem* item)
	{
		if (!item) return false;
		if (actor.inventory.AddSlotItem(item, SLOT_ONLYINVENTORY) == ASI_SUCCESS) return true;
		Map* map = actor.GetCurrentArea();
		if (!map) return false;
		// room: the last backpack item that may be dropped goes to the actor's feet
		for (int slot = actor.inventory.GetSlotCount() - 1; slot >= 0; --slot) {
			if (!(core->QuerySlotType(unsigned(slot)) & SLOT_INVENTORY)) continue;
			const CREItem* other = actor.inventory.GetSlotItem(ieDword(slot));
			if (!other || (other->Flags & (IE_INV_ITEM_UNDROPPABLE | IE_INV_ITEM_CRITICAL)) || Find(other->ItemResRef)) continue;
			CREItem* out = actor.inventory.RemoveItem(unsigned(slot));
			if (!out) continue;
			map->AddItemToLocation(actor.Pos, out);
			return actor.inventory.AddSlotItem(item, slot) == ASI_SUCCESS;
		}
		return false;
	}
}

}
