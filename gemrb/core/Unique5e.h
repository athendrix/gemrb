// SPDX-FileCopyrightText: 2026 The GemRB Team
// SPDX-License-Identifier: GPL-2.0-or-later

// Unique items (5eunique.2da, fork/5e/README.md "Unique items"): an item of which only ever one exists, bound to its
// wielders by name, growing with the wielder's level and never lost (the BG5e mod's Moonblade). Everything is switched
// on by the table: without it, nothing here changes a game.
//
// - Wielders: a name that starts with one of NAMES (any case) or a script name of SCRIPTS. Only they can equip it
//   (Actor::Unusable); with PROFICIENT they are proficient with it.
// - Scaling: TIERS are the wielder's levels of +1, +2, ...: to hit, damage and the enchantment that decides which
//   creatures it can hurt, worked out when attacking from the wielder's level (nothing is stored).
// - Runes: innate abilities a party member who is a wielder has while carrying it, from a level of the wielder.
// - Only one: the item that exists is the row's item carrying the row's mark and the current generation in its charge
//   counters (Usages[1], Usages[2]); the generation is a game global (B5UQ<item>, 0: it never existed). Each tick
//   (Tick) the party, the seats' hands, the game's NPCs, the loaded areas and the loaded stores are looked through:
//   - a copy without the mark (or an alias, another mod's copy) appeared because something created one. On a creature
//     it becomes the one (the generation goes up, so the old one, wherever it is, is out of date) unless a party
//     member who is a wielder holds the one; anywhere else (a container, the ground, a store) it goes once the item
//     exists;
//   - an out-of-date one (an older generation) goes wherever it turns up: an area or store the game had swapped out
//     or kept in the save is looked through when it is loaded, before anyone can see or take what it holds, so
//     nothing has to edit a saved area.
// - Never lost: scripts cannot take, destroy or drop it (Protected); players cannot drop it, put it in a container or
//   a store, or give it to anyone outside the party (MayLeaveInventories, MayGive); it is critical (stores refuse it,
//   nothing destroys it). When its holder leaves the party, is removed from the game, or dies outside the party, or
//   when it lies in a container or on the ground, it comes home: to a wielder in the party, else the protagonist.
// - The start: with START, when the item never existed (generation 0), the first created party member who is a
//   wielder gets it.
//
// Determinism: every decision is a function of the game state, made at fixed points of the simulation (each tick
// after the areas' scripts, LeaveParty, DeleteActor), in a fixed order (party order, seats, NPC order, map order,
// actor order, stores by name); the only state is the items themselves and the generation global, both saved and
// hashed.

#ifndef UNIQUE5E_H
#define UNIQUE5E_H

#include "exports.h"
#include "ie_types.h"

#include "Rules5e.h"

#include <functional>

namespace GemRB {

class Actor;
class CREItem;
class Game;
struct WeaponInfo;

namespace Unique5e {
	/** The 5eunique.2da row of an item or alias, or nullptr (also without the table). */
	GEM_EXPORT const FifthEditionRules::Unique* Find(const ResRef& item);
	/** The row's mark in Usages[1] (a hash of the item's name, never 0). */
	GEM_EXPORT ieWord Mark(const FifthEditionRules::Unique& unique);
	/** The current generation of the row's item (the global B5UQ<item>; 0: it never existed). */
	GEM_EXPORT ieWord Generation(const Game& game, const FifthEditionRules::Unique& unique);
	/** The global that holds the generation. */
	GEM_EXPORT ieVariable GenerationVariable(const FifthEditionRules::Unique& unique);
	/** Whether the item is the one that exists: the row's item, its mark, the current generation. */
	GEM_EXPORT bool IsGenuine(const CREItem& item);
	/** Whether the item is an out-of-date one: the row's item, its mark, an older generation. */
	GEM_EXPORT bool IsStale(const CREItem& item);
	/** Whether the actor is one of the item's wielders: its name starts with a NAMES prefix (any case), or a SCRIPTS name. */
	GEM_EXPORT bool IsWielder(const Actor& actor, const FifthEditionRules::Unique& unique);
	/** Actor::Unusable: true when the item is a unique item and the actor isn't one of its wielders. */
	GEM_EXPORT bool WieldRefused(const Actor& actor, const ResRef& item);
	/** The wielder's bonus with the weapon it attacks with (0 for any other weapon or wielder): TIERS by its level. */
	GEM_EXPORT int AttackBonus(const Actor& wielder, const WeaponInfo& wi);
	/** The enchantment of the weapon for this attack: the item's, or the wielder's bonus when that is higher. */
	GEM_EXPORT ieDword Enchantment(const Actor& wielder, const WeaponInfo& wi, ieDword enchantment);
	/** PROFICIENT: the wielder is proficient with the weapon it attacks with. */
	GEM_EXPORT bool Proficient(const Actor& wielder, const WeaponInfo& wi);

	/** Scripts and effects leave the item alone (Inventory's by-name removals, destroying, dropping): the one item. */
	GEM_EXPORT bool Protected(const CREItem& item);
	/** Whether a player may take the item out of a slot (Inventory::UnEquipItem): the one item may, though undroppable. */
	GEM_EXPORT bool Movable(const CREItem& item);
	/** Whether a player may put the item on the ground, in a container or a store: never the one item. */
	GEM_EXPORT bool MayLeaveInventories(const CREItem& item);
	/** Whether a player may put the item into actor's inventory: the one item only into a party member's. */
	GEM_EXPORT bool MayGive(const CREItem& item, const Actor& actor);

	/** Each tick (Game::UpdateScripts): the copies, the start, the runes. Returns how many copies went. */
	GEM_EXPORT int Tick(Game& game);
	/** Game::LeaveParty, after the actor left: the one item it holds comes home. */
	GEM_EXPORT void LeftParty(Game& game, Actor& actor);
	/** Map::DeleteActor, before an actor that isn't kept is deleted: the one item it holds comes home. */
	GEM_EXPORT void Removed(Game& game, Actor& actor);
	/** Where the item comes home to, leaving from actor (nullptr: anyone): a party wielder, else the protagonist. */
	GEM_EXPORT Actor* Home(const Game& game, const FifthEditionRules::Unique& unique, const Actor* leaving);
	/** Puts item into actor's backpack, making room by putting another (droppable) item at its feet; whether it did
	 * (the item is the caller's again when not). */
	GEM_EXPORT bool Give(Actor& actor, CREItem* item);
	/** Destroys every item named (named) that which accepts wherever the loaded game keeps items: the party, the seats'
	 * hands, the game's NPCs, the loaded areas' creatures, containers and piles, the loaded stores (Tick's places, in
	 * its order). Returns how many went. */
	GEM_EXPORT int DestroyEverywhere(Game& game, const std::function<bool(const ResRef&)>& named, const std::function<bool(const CREItem&)>& which);
}

}

#endif
