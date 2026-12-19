// SPDX-FileCopyrightText: 2026 The GemRB Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Features5e.h"

#include "ie_stats.h"

#include "Combat5e.h"
#include "DisplayMessage.h"
#include "EffectQueue.h"
#include "Game.h"
#include "GameData.h"
#include "Interface.h"
#include "Inventory.h"
#include "Item.h"
#include "Map.h"
#include "Projectile.h"
#include "SessionRules.h"
#include "Spell.h"
#include "Spellbook.h"
#include "TableMgr.h"
#include "TileMap.h"
#include "Unique5e.h"

#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"

#include <algorithm>
#include <cctype>

namespace GemRB {

namespace Features5e {
	const ResRef DeflectAttacks("*DEFLECT");
	const ResRef UncannyDodgeKey("*UNCANNY");

	namespace {
		const FifthEditionRules& Rules()
		{
			return FifthEditionRules::Active();
		}

		// the BG2 class IDs (CLASS.IDS) of the ISCLASS indices
		constexpr ieDword ClassIDs[ISCLASSES] = { 2, 1, 4, 0, 5, 3, 11, 20, 6, 12, 19, 21, 0 };

		// the actor's kit's kitlist.2da row name, upper case; "" without a kit
		std::string KitRowName(const Actor& actor)
		{
			const auto index = actor.ClassKitIndex();
			if (index == TableMgr::npos || index == 0) return "";
			AutoTable kitlist = gamedata->LoadTable("kitlist", true);
			if (!kitlist || index >= kitlist->GetRowCount()) return "";
			const auto column = kitlist->GetColumnIndex("ROWNAME");
			if (column == TableMgr::npos) return "";
			std::string name = kitlist->QueryField(index, column);
			std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(toupper(c)); });
			return name;
		}

		// a KIT column: "" any kit, NAME or NAME|NAME only those, !NAME or !NAME|NAME any kit but those
		bool KitSpecMatches(const std::string& spec, const std::string& kit)
		{
			if (spec.empty()) return true;
			const bool negate = spec[0] == '!';
			bool listed = false;
			for (const std::string& name : Explode<std::string, std::string>(negate ? spec.substr(1) : spec, '|')) {
				if (name == kit) listed = true;
			}
			return negate ? !listed : listed;
		}

		const FifthEditionRules::PoolRules* FindPool(const ResRef& pool)
		{
			for (const auto& rules : Rules().pools) {
				if (rules.name == pool) return &rules;
			}
			return nullptr;
		}

		int SpellLevel(const ResRef& spell)
		{
			const Spell* spl = gamedata->GetSpell(spell, true);
			if (!spl) return 0;
			const int level = int(spl->SpellLevel);
			gamedata->FreeSpell(spl, spell, false);
			return level;
		}

		bool SlottedSpell(const ResRef& spell)
		{
			return Combat5e::IsSlotted(spell);
		}

		constexpr int WizardBook = IE_SPELL_TYPE_WIZARD;
		constexpr int PriestBook = IE_SPELL_TYPE_PRIEST;

		// innate abilities that pay a pool come back when there is enough of it again
		void RechargePoolInnates(Actor& actor)
		{
			const FifthEditionRules& rules = Rules();
			Spellbook& book = actor.spellbook;
			for (unsigned int level = 0; level < book.GetSpellLevelCount(IE_SPELL_TYPE_INNATE); ++level) {
				for (unsigned int i = 0; i < book.GetMemorizedSpellsCount(IE_SPELL_TYPE_INNATE, level, false); ++i) {
					CREMemorizedSpell* ms = book.GetMemorizedSpell(IE_SPELL_TYPE_INNATE, level, i);
					if (!ms || ms->Flags) continue;
					const auto* spellRules = rules.GetSpell(ms->SpellResRef);
					if (!spellRules || (spellRules->costPool.IsEmpty() && !spellRules->costSlot && !spellRules->costPriestSlot)) continue;
					if (CanPay(actor, ms->SpellResRef)) book.ChargeSpell(ms);
				}
			}
		}

		// a 5e ability modifier of a stat
		int Modifier(const Actor& actor, ieDword stat)
		{
			return FifthEditionRules::AbilityModifier(int(actor.GetStat(stat)));
		}
	}

	const FifthEditionRules::KitRules* Kit(const Actor& actor)
	{
		const FifthEditionRules& rules = Rules();
		if (rules.kits.empty()) return nullptr;
		const auto index = actor.ClassKitIndex();
		if (index == TableMgr::npos) return nullptr;
		return rules.GetKit(ieDword(index));
	}

	int ClassLevel(const Actor& actor, ieDword classID)
	{
		for (ieDword isClass = 0; isClass < ISCLASSES; ++isClass) {
			if (ClassIDs[isClass] == classID && classID) return int(actor.GetClassLevel(isClass));
		}
		return 0;
	}

	// --- pools ---

	static int PoolMax(const Actor& actor, const FifthEditionRules::PoolRules& pool)
	{
		const int level = ClassLevel(actor, pool.classID);
		if (level < pool.fromLevel) return 0;
		if (!pool.kit.empty() && !KitSpecMatches(pool.kit, KitRowName(actor))) return 0;
		if (!pool.needs.IsEmpty() && !actor.fxqueue.HasSource(pool.needs)) return 0;
		if (!pool.byLevel.empty()) return pool.byLevel[size_t(std::min<int>(level, int(pool.byLevel.size())) - 1)];
		if (pool.abilityStat) return std::max(1, Modifier(actor, pool.abilityStat));
		return pool.perLevel ? level * pool.perLevelTimes : pool.fixed;
	}

	int PoolMax(const Actor& actor, const ResRef& pool)
	{
		const auto* rules = FindPool(pool);
		return rules ? PoolMax(actor, *rules) : 0;
	}

	int PoolLeft(const Actor& actor, const ResRef& pool)
	{
		const int max = PoolMax(actor, pool);
		const auto it = actor.combat5e.poolsUsed.find(pool);
		const int used = it == actor.combat5e.poolsUsed.end() ? 0 : it->second;
		return std::max(0, max - used);
	}

	void ChangePool(Actor& actor, const ResRef& pool, int amount)
	{
		const int max = PoolMax(actor, pool);
		auto& used = actor.combat5e.poolsUsed;
		const auto it = used.find(pool);
		const int now = it == used.end() ? 0 : it->second;
		const int next = Clamp(now + amount, 0, std::min(max, 255));
		if (next == 0) {
			if (it != used.end()) used.erase(it);
		} else {
			used[pool] = uint8_t(next);
		}
	}

	// --- spell costs ---

	// --- the Transmuter's Stone (5estone.2da) ---

	const FifthEditionRules::Stone* StoneOf(const Actor& actor)
	{
		const FifthEditionRules& rules = Rules();
		for (const auto& stone : rules.stones) {
			const auto* form = rules.GetChoice(stone.form);
			const auto* benefit = rules.GetChoice(stone.benefit);
			if (form && benefit && HasFeature(actor, *form) && HasFeature(actor, *benefit)) return &stone;
		}
		return nullptr;
	}

	uint32_t StoneMaker(const Actor& actor)
	{
		// FNV-1a over the scripting name (the key the simulation sidecar names actors by), for a character without
		// one (a created player character) over its short name: a function of the character alone, the same on every
		// machine and after a save and a load
		uint32_t hash = 2166136261u;
		auto add = [&hash](uint32_t unit) {
			for (int i = 0; i < 4; ++i) {
				hash = (hash ^ ((unit >> (8 * i)) & 0xff)) * 16777619u;
			}
		};
		const auto& name = actor.GetScriptName();
		// "None" is the games' placeholder for no scripting name (created characters can carry it), so two
		// such wizards would share a tag: treat it like an empty name
		const bool placeholder = name.length() == 4 && std::tolower(uint8_t(name.c_str()[0])) == 'n' && std::tolower(uint8_t(name.c_str()[1])) == 'o' &&
			std::tolower(uint8_t(name.c_str()[2])) == 'n' && std::tolower(uint8_t(name.c_str()[3])) == 'e';
		if (name.length() && !placeholder) {
			for (size_t i = 0; i < name.length(); ++i) add(uint32_t(uint8_t(name.c_str()[i])));
		} else {
			for (char16_t unit : actor.GetShortName()) add(uint32_t(unit));
		}
		return hash ? hash : 1;
	}

	uint32_t StoneTag(const CREItem& item)
	{
		return uint32_t(item.Usages[1]) | (uint32_t(item.Usages[2]) << 16);
	}

	bool StoneIsMakers(const CREItem& item, uint32_t maker)
	{
		const uint32_t tag = StoneTag(item);
		// a stone from before the tags (a saved game's) is anyone's
		return tag == 0 || tag == StoneTagNow(maker);
	}

	ieVariable StoneGenerationVariable(uint32_t maker)
	{
		return ieVariable(fmt::format("B5ST{:08X}", maker));
	}

	ieDword StoneGeneration(uint32_t maker)
	{
		const Game* game = core->GetGame();
		return game ? game->GetGlobal(StoneGenerationVariable(maker), 0) : 0;
	}

	uint32_t StoneTagFor(uint32_t maker, ieDword generation)
	{
		// the first generation (and a stone made before generations) carries the maker's hash itself
		if (generation <= 1) return maker;
		uint32_t hash = maker ^ 2166136261u;
		for (int i = 0; i < 4; ++i) {
			hash = (hash ^ ((generation >> (8 * i)) & 0xff)) * 16777619u;
		}
		return hash && hash != maker ? hash : maker ^ 0x5a5a5a5au;
	}

	uint32_t StoneTagNow(uint32_t maker)
	{
		return StoneTagFor(maker, StoneGeneration(maker));
	}

	bool StoneIsMakersAny(const CREItem& item, uint32_t maker)
	{
		const uint32_t tag = StoneTag(item);
		if (tag == 0 || tag == maker) return true;
		const ieDword generation = StoneGeneration(maker);
		for (ieDword g = 2; g <= generation; ++g) {
			if (tag == StoneTagFor(maker, g)) return true;
		}
		return false;
	}

	int SettleStones(Game& game, bool now)
	{
		const FifthEditionRules& rules = Rules();
		if (rules.stones.empty()) return 0;
		// once a round is enough: an out-of-date stone taken meanwhile goes from the inventory it went to
		if (!now && game.GameTime % std::max(1u, core->Time.round_size) != 0) return 0;
		// the out-of-date tags of the makers in the game (the party, the NPCs) whose stone was made anew
		std::vector<uint32_t> stale;
		auto add = [&stale](const Actor* actor) {
			if (!actor) return;
			const uint32_t maker = StoneMaker(*actor);
			const ieDword generation = StoneGeneration(maker);
			if (generation < 2) return;
			// (the last 256 generations: a stone that old is long gone, and the list stays small)
			for (ieDword g = generation > 257 ? generation - 256 : 1; g < generation; ++g) {
				stale.push_back(StoneTagFor(maker, g));
			}
		};
		for (int i = 0; i < game.GetPartySize(false); ++i) {
			add(game.GetPC(size_t(i), false));
		}
		for (int i = 0; i < game.GetNPCCount(); ++i) {
			add(game.GetNPC(unsigned(i)));
		}
		if (stale.empty()) return 0;
		std::sort(stale.begin(), stale.end());
		stale.erase(std::unique(stale.begin(), stale.end()), stale.end());
		const auto named = [&rules](const ResRef& item) { return rules.IsStoneItem(item); };
		const auto old = [&stale](const CREItem& item) {
			const uint32_t tag = StoneTag(item);
			return tag != 0 && std::binary_search(stale.begin(), stale.end(), tag);
		};
		return Unique5e::DestroyEverywhere(game, named, old);
	}

	namespace {
		// the inventories that can hold the actor's stone: party members (and the actor itself), the seats' hands
		bool PartyCarries(const Actor& actor, const ResRef& item)
		{
			const uint32_t maker = StoneMaker(actor);
			auto mine = [maker](const CREItem& stone) { return StoneIsMakers(stone, maker); };
			if (actor.inventory.HasItemWhere(item, mine)) return true;
			const Game* game = core->GetGame();
			if (!game) return false;
			for (int i = 0; i < game->GetPartySize(false); ++i) {
				const Actor* pc = game->GetPC(size_t(i), false);
				if (pc && pc->inventory.HasItemWhere(item, mine)) return true;
			}
			for (const auto& held : game->GetHeldItems()) {
				if (held.second && held.second->ItemResRef == item && mine(*held.second)) return true;
			}
			return false;
		}
	}

	bool StoneCarried(const Actor& actor)
	{
		const auto* stone = StoneOf(actor);
		return stone && PartyCarries(actor, stone->item);
	}

	int DestroyItems(const Actor& owner, const ResRef& item)
	{
		int destroyed = 0;
		Game* game = core->GetGame();
		// only the owner's stones (also out-of-date ones): another wizard's of the same form and benefit stays
		const uint32_t maker = StoneMaker(owner);
		const auto mine = [maker](const CREItem& stone) { return StoneIsMakersAny(stone, maker); };
		auto fromInventory = [&destroyed, &item, &mine](Inventory& inventory) {
			destroyed += int(inventory.DestroyItem(item, 0, ieDword(~0u), mine));
		};
		if (game) {
			for (int i = 0; i < game->GetPartySize(false); ++i) {
				Actor* pc = game->GetPC(size_t(i), false);
				if (pc) fromInventory(pc->inventory);
			}
			// whatever a seat holds in its hand
			std::vector<uint8_t> hands;
			for (const auto& held : game->GetHeldItems()) {
				if (held.second && held.second->ItemResRef == item && mine(*held.second)) hands.push_back(held.first);
			}
			for (uint8_t seat : hands) {
				delete game->GetHeldItem(seat);
				game->SetHeldItem(seat, nullptr);
				++destroyed;
			}
			// the loaded areas: their creatures, piles and containers
			for (size_t m = 0; m < game->GetLoadedMapCount(); ++m) {
				Map* map = game->GetMap(unsigned(m));
				if (!map) continue;
				for (Actor* actor : map->GetAllActors()) {
					if (!actor->InParty) fromInventory(actor->inventory);
				}
				const TileMap* tiles = map->GetTileMap();
				for (size_t c = 0; tiles && c < tiles->GetContainerCount(); ++c) {
					Container* container = tiles->GetContainer(c);
					if (container) fromInventory(container->inventory);
				}
			}
		} else {
			fromInventory(const_cast<Actor&>(owner).inventory);
		}
		return destroyed;
	}

	void ForgetStone(Actor& actor)
	{
		const auto* stone = StoneOf(actor);
		if (stone) DestroyItems(actor, stone->item);
		// every form and benefit option the actor has is taken back: they are chosen again (the level-up screen's
		// feature choice), and with both the new stone is made
		const FifthEditionRules& rules = Rules();
		for (const auto& each : rules.stones) {
			for (const ResRef& option : { each.form, each.benefit }) {
				if (actor.fxqueue.HasSource(option)) actor.fxqueue.RemoveAllEffects(option);
			}
		}
	}

	bool MakeStone(Actor& actor)
	{
		const auto* stone = StoneOf(actor);
		if (!stone || PartyCarries(actor, stone->item)) return false;
		// the maker's tag in the charge counters (kept through saves, equipping and giving), of a new generation: an
		// older stone of the maker, wherever it lies (an area or store not loaded), is out of date and goes when it
		// turns up (SettleStones)
		const uint32_t maker = StoneMaker(actor);
		uint32_t tag = maker;
		if (Game* game = core->GetGame()) {
			const ieDword generation = std::max<ieDword>(StoneGeneration(maker), 1) + 1;
			game->locals[StoneGenerationVariable(maker)] = generation;
			tag = StoneTagFor(maker, generation);
		}
		actor.inventory.AddSlotItemRes(stone->item, SLOT_ONLYINVENTORY, 0, int(tag & 0xffff), int(tag >> 16));
		return true;
	}

	bool CanPay(const Actor& actor, const ResRef& spell)
	{
		const auto* spellRules = Rules().GetSpell(spell);
		if (!spellRules) return true;
		// a cost in a pool the installed tables don't have (5espells.2da without component 90's 5epools.2da) is no cost
		if (!spellRules->costPool.IsEmpty() && FindPool(spellRules->costPool) &&
		    PoolLeft(actor, spellRules->costPool) < std::max(spellRules->cost, spellRules->poolHeal ? 1 : 0)) {
			return false;
		}
		const int costBook = spellRules->costPriestSlot ? PriestBook : WizardBook;
		if (spellRules->costSlot > 0 && actor.spellbook.ReadyCharges(costBook, unsigned(spellRules->costSlot - 1)) <= 0) return false;
		// Font of Magic: a slot is only created where one is spent
		if (spellRules->gainSlot > 0) {
			const Spellbook& book = actor.spellbook;
			const unsigned int level = unsigned(spellRules->gainSlot - 1);
			if (level >= book.GetSpellLevelCount(WizardBook)) return false;
			const unsigned int total = book.GetMemorizedSpellsCount(WizardBook, level, false);
			if (!total || book.ReadyCharges(WizardBook, level) >= book.GetMemorizableSpellsCount(WizardBook, level, true)) return false;
		}
		if (spellRules->metamagic && actor.combat5e.metamagic) return false; // one metamagic per spell
		// Master Transmuter: only with the caster's stone at hand (the party carries it)
		if (spellRules->stone == FifthEditionRules::SpellRules::StoneUse::Use && !StoneCarried(actor)) return false;
		return true;
	}

	void SpellReleased(Actor& caster, const ResRef& spell)
	{
		const FifthEditionRules& rules = Rules();
		// a pending metamagic option is spent by the next slotted spell
		if (caster.combat5e.metamagic && SlottedSpell(spell)) caster.combat5e.metamagic = 0;
		const auto* spellRules = rules.GetSpell(spell);
		if (!spellRules) return;
		if (!spellRules->costPool.IsEmpty() && spellRules->cost) ChangePool(caster, spellRules->costPool, spellRules->cost);
		if (spellRules->costSlot > 0 && spellRules->costPriestSlot) {
			caster.spellbook.DepleteLevelCharge(PriestBook, unsigned(spellRules->costSlot - 1));
		} else if (spellRules->costSlot > 0) {
			// Pact Magic: a cast of every pact level goes (the shared set)
			const int pactLevels = PactLevels(caster);
			for (unsigned int level = 0; level < caster.spellbook.GetSpellLevelCount(WizardBook); ++level) {
				if (int(level) < pactLevels || int(level) == spellRules->costSlot - 1) caster.spellbook.DepleteLevelCharge(WizardBook, level);
			}
		}
		if (!spellRules->gainPool.IsEmpty() && spellRules->gain) ChangePool(caster, spellRules->gainPool, -spellRules->gain);
		if (spellRules->gainSlot > 0) caster.spellbook.ChargeLevelOnce(WizardBook, unsigned(spellRules->gainSlot - 1));
		if (spellRules->disengage) Combat5e::Disengage(caster);
		if (spellRules->metamagic) caster.combat5e.metamagic = spellRules->metamagic;
		if (!spellRules->costPool.IsEmpty() || !spellRules->gainPool.IsEmpty() || spellRules->costSlot || spellRules->costPriestSlot || spellRules->gainSlot) {
			RechargePoolInnates(caster);
		}
		// at will: ready again
		if (spellRules->atWill) caster.spellbook.ChargeSpell(spell, IE_SPELL_TYPE_INNATE);
		// the Transmuter's Stone: made anew (the old one goes, its form and benefit are chosen again) or used up
		if (spellRules->stone == FifthEditionRules::SpellRules::StoneUse::Make) {
			ForgetStone(caster);
		} else if (spellRules->stone == FifthEditionRules::SpellRules::StoneUse::Use) {
			const auto* stone = StoneOf(caster);
			if (stone) DestroyItems(caster, stone->item);
		}
	}

	// --- Pact Magic ---

	bool IsPact(const Actor& actor)
	{
		const auto* kit = Kit(actor);
		return kit && kit->pact;
	}

	int PactLevels(const Actor& actor)
	{
		const auto* kit = Kit(actor);
		return kit && kit->pact ? kit->pactLevels : 0;
	}

	int HighestSlotLevel(const Actor& actor)
	{
		const Spellbook& book = actor.spellbook;
		const int pactLevels = PactLevels(actor);
		const int top = pactLevels ? std::min<int>(pactLevels, int(book.GetSpellLevelCount(WizardBook))) : int(book.GetSpellLevelCount(WizardBook));
		for (int level = top - 1; level >= 0; --level) {
			if (book.GetMemorizableSpellsCount(WizardBook, unsigned(level), true) > 0) return level + 1;
		}
		return 0;
	}

	void PactCast(Actor& caster, const ResRef& spell)
	{
		if (!IsPact(caster) || !SlottedSpell(spell)) return;
		const int spellLevel = SpellLevel(spell);
		// Mystic Arcanum: the levels above Pact Magic's are their own, once per long rest
		const int pactLevels = PactLevels(caster);
		if (spellLevel < 1 || spellLevel > pactLevels) return;
		Spellbook& book = caster.spellbook;
		for (unsigned int level = 0; level < book.GetSpellLevelCount(WizardBook) && int(level) < pactLevels; ++level) {
			if (int(level) + 1 == spellLevel) continue;
			book.DepleteLevelCharge(WizardBook, level);
		}
		const int highest = HighestSlotLevel(caster);
		if (highest > spellLevel && Rules().upcasting) Combat5e::SetUpcast(caster, spell, highest - spellLevel);
	}

	// --- rests ---

	// Arcane Recovery, Natural Recovery: spent slots of the book come back, the highest first (none above 5th level),
	// up to budget slot levels in all; whether any came back
	static bool RecoverSlots(Actor& actor, int book, int budget)
	{
		Spellbook& spellbook = actor.spellbook;
		bool any = false;
		const int top = std::min<int>(5, int(spellbook.GetSpellLevelCount(book)));
		for (int level = top - 1; level >= 0; --level) {
			while (budget >= level + 1 && spellbook.ReadyCharges(book, unsigned(level)) < spellbook.SlotTotal(book, unsigned(level))) {
				if (!spellbook.ChargeLevelOnce(book, unsigned(level))) break;
				budget -= level + 1;
				any = true;
			}
		}
		return any;
	}

	void ShortRest(Actor& actor)
	{
		const FifthEditionRules& rules = Rules();
		for (const auto& pool : rules.pools) {
			if (pool.ShortRestAt(ClassLevel(actor, pool.classID))) {
				actor.combat5e.poolsUsed.erase(pool.name);
			} else if (pool.shortOne) {
				ChangePool(actor, pool.name, -1);
			}
		}
		// Pact Magic's slots (not Mystic Arcanum's)
		if (IsPact(actor)) {
			for (int level = 0; level < PactLevels(actor); ++level) {
				while (actor.spellbook.ChargeLevelOnce(WizardBook, unsigned(level))) {}
			}
		}
		// Arcane Recovery, Natural Recovery (5epools.2da RECOVER): once per long rest, slot levels up to half the class level
		for (const auto& pool : rules.pools) {
			if (pool.recoverBook < 0 || PoolLeft(actor, pool.name) <= 0) continue;
			const int book = pool.recoverBook == 1 ? WizardBook : PriestBook;
			if (RecoverSlots(actor, book, (ClassLevel(actor, pool.classID) + 1) / 2)) ChangePool(actor, pool.name, 1);
		}
		// Signature Spells and Spell Mastery (simplified): 3rd-level slots twice, a 1st- and 2nd-level slot
		if (rules.HasNamedState(actor, "SIGNATURE_SPELLS")) {
			actor.spellbook.ChargeLevelOnce(WizardBook, 2);
			actor.spellbook.ChargeLevelOnce(WizardBook, 2);
		}
		if (rules.HasNamedState(actor, "SPELL_MASTERY")) {
			actor.spellbook.ChargeLevelOnce(WizardBook, 0);
			actor.spellbook.ChargeLevelOnce(WizardBook, 1);
		}
		RechargePoolInnates(actor);
	}

	void LongRest(Actor& actor)
	{
		if (Rules().pools.empty()) return;
		actor.combat5e.poolsUsed.clear();
		actor.combat5e.metamagic = 0;
	}

	void SpellApplied(Actor& actor, const ResRef& spell)
	{
		const auto* spellRules = Rules().GetSpell(spell);
		if (spellRules && spellRules->shortRest) ShortRest(actor);
	}

	// --- metamagic ---

	bool Quickened(const Actor& actor, const ResRef& spell)
	{
		return (actor.combat5e.metamagic & FifthEditionRules::Quickened) && SlottedSpell(spell);
	}

	static int SpellSchool(const ResRef& spell, int& level);

	ieDword TwinTarget(const Actor& caster, const ResRef& spell, ieDword target)
	{
		if (!target || !SlottedSpell(spell)) return 0;
		// Split Enchantment (School of Enchantment, level 10): an enchantment spell is twinned without metamagic
		constexpr int enchantment = 4;
		int level = 0;
		const bool split = Rules().HasNamedState(caster, "SPLIT_ENCHANTMENT") && SpellSchool(spell, level) == enchantment;
		if (!(caster.combat5e.metamagic & FifthEditionRules::Twinned) && !split) return 0;
		const Map* area = caster.GetCurrentArea();
		const Actor* first = area ? area->GetActorByGlobalID(target) : nullptr;
		if (!first || first == &caster) return 0;
		// the nearest other creature on the first one's side, within 30 feet of it
		const unsigned int range = 30 * 16 / 5; // feet to map units, as the engine's personal distances
		const Actor* best = nullptr;
		unsigned int bestDistance = range + 1;
		for (const Actor* other : area->GetAllActorsInRadius(first->Pos, GA_NO_DEAD | GA_NO_UNSCHEDULED | GA_NO_HIDDEN, range)) {
			if (other == first || other == &caster || other->GetStat(IE_EA) == EA_INANIMATE) continue;
			const bool sameSide = (other->GetStat(IE_EA) >= EA_EVILCUTOFF) == (first->GetStat(IE_EA) >= EA_EVILCUTOFF);
			if (!sameSide) continue;
			const unsigned int distance = PersonalDistance(first, other);
			if (distance < bestDistance || (distance == bestDistance && best && other->GetGlobalID() < best->GetGlobalID())) {
				best = other;
				bestDistance = distance;
			}
		}
		return best ? best->GetGlobalID() : 0;
	}

	static EffectRef fx_damage_ref = { "Damage", -1 };
	static EffectRef fx_wing_buffet_ref = { "WingBuffet", -1 };

	void ModifySpellEffects(Actor& caster, const ResRef& spell, Projectile& projectile, EffectQueue& effects, ieDword target, bool hit)
	{
		const FifthEditionRules& rules = Rules();
		const auto* spellRules = rules.GetSpell(spell);
		const uint8_t metamagic = SlottedSpell(spell) ? caster.combat5e.metamagic : 0;
		EffectQueue::ResolveEffect(fx_damage_ref);
		const ieDword castingStat = rules.CastingAbility(caster);
		const int castingModifier = castingStat ? Modifier(caster, castingStat) : 0;
		const bool agonizing = spellRules && spellRules->addModState >= 0 && caster.HasSpellState(ieDword(spellRules->addModState));
		Effect* firstDamage = nullptr;
		auto it = effects.GetFirstEffect();
		while (Effect* fx = effects.GetNextEffect(it)) {
			if (fx->Opcode != ieDword(fx_damage_ref.opcode)) continue;
			if (!firstDamage) firstDamage = fx;
			// Agonizing Blast: the casting modifier on each beam's damage
			if (agonizing && castingModifier > 0) fx->Parameter1 += ieDword(castingModifier);
			// Empowered Spell: reroll up to CHA modifier dice, keeping the better; about a quarter die each
			if ((metamagic & FifthEditionRules::Empowered) && fx->DiceThrown && fx->DiceSides >= 4) {
				const int rerolled = std::min<int>(int(fx->DiceThrown), std::max(1, Modifier(caster, IE_CHR)));
				fx->Parameter1 += ieDword(rerolled * int(fx->DiceSides) / 4);
			}
		}
		if (!hit || !target) {
			// Careful Spell: the caster's allies are left out of an area spell
			if ((metamagic & FifthEditionRules::Careful) && projectile.Extension) {
				auto extension = MakeHolder<ProjectileExtension>(*projectile.Extension);
				extension->AFlags = (extension->AFlags & ~PAF_TARGET) | PAF_ENEMY;
				extension->APFlags &= ~APF_INVERT_TARGET;
				projectile.Extension = extension;
			}
			return;
		}
		const Map* area = caster.GetCurrentArea();
		const Actor* victim = area ? area->GetActorByGlobalID(target) : nullptr;
		// Lay on Hands: what the creature is missing, as far as the pool goes
		if (spellRules && spellRules->poolHeal && victim) {
			static EffectRef fx_heal_ref = { "CurrentHPModifier", -1 };
			EffectQueue::ResolveEffect(fx_heal_ref);
			const int missing = std::max(0, int(victim->GetStat(IE_MAXHITPOINTS)) - int(victim->GetBase(IE_HITPOINTS)));
			const int amount = std::min(missing, PoolLeft(caster, spellRules->costPool));
			auto healIt = effects.GetFirstEffect();
			while (Effect* fx = effects.GetNextEffect(healIt)) {
				if (fx->Opcode != ieDword(fx_heal_ref.opcode)) continue;
				fx->Parameter1 = ieDword(amount);
				fx->DiceThrown = 0;
				fx->DiceSides = 0;
			}
			ChangePool(caster, spellRules->costPool, std::max(1, amount));
		}
		// Hex: the mark's damage on a hit
		if (victim && firstDamage) {
			const int mark = MarkDamage(caster, *victim);
			if (mark > 0) firstDamage->Parameter1 += ieDword(mark);
		}
		// Repelling Blast: pushed away
		if (spellRules && spellRules->pushState >= 0 && caster.HasSpellState(ieDword(spellRules->pushState))) {
			auto push = EffectQueue::CreateEffect(fx_wing_buffet_ref, 4, 2, FX_DURATION_INSTANT_LIMITED);
			if (push) {
				push->Duration = 1;
				push->Source = caster.Pos;
				push->SourceRef = spell;
				effects.AddEffect(std::move(push));
			}
		}
	}

	int Beams(const Actor& caster, const FifthEditionRules::SpellRules& spellRules)
	{
		if (spellRules.beamLevels.empty()) return 1;
		const int level = int(caster.GetXPLevel(true));
		int beams = 1;
		for (const int from : spellRules.beamLevels) {
			if (level >= from) ++beams;
		}
		return beams;
	}

	// --- Hex, Deflect Attacks ---

	int MarkDamage(const Actor& attacker, const Actor& target)
	{
		const FifthEditionRules& rules = Rules();
		if (rules.spells.empty()) return 0;
		const ieDword id = attacker.GetGlobalID();
		auto it = target.fxqueue.GetFirstEffect();
		while (const Effect* fx = target.fxqueue.GetNextEffect(it)) {
			if (fx->CasterID != id || fx->TimingMode == FX_DURATION_JUST_EXPIRED) continue;
			const auto* spellRules = rules.GetSpell(fx->SourceRef);
			if (spellRules && spellRules->markDice > 0 && spellRules->markSides > 0) {
				// Foe Slayer: the mark's die is a d10
				const int sides = rules.HasNamedState(attacker, "FOE_SLAYER") ? std::max(10, spellRules->markSides) : spellRules->markSides;
				return core->Roll(spellRules->markDice, sides, 0);
			}
		}
		return 0;
	}

	int Deflect(Actor& target, const Actor& attacker, int damage)
	{
		if (damage <= 0 || !Combat5e::Enabled() || !Combat5e::HasReaction(target) || Combat5e::Incapacitated(target)) return 0;
		const FifthEditionRules& rules = Rules();
		int level = 0;
		for (const auto& entry : rules.classes) {
			if (entry.second.deflectLevel <= 0) continue;
			const int classLevel = ClassLevel(target, entry.first);
			if (classLevel >= entry.second.deflectLevel) level = std::max(level, classLevel);
		}
		if (!level) return 0;
		if (Combat5e::GetSetting(target, DeflectAttacks) == ActorCombat5e::Setting::Never) return 0;
		(void) attacker;
		Combat5e::UseReaction(target);
		const int reduced = std::min(damage, core->Roll(1, 10, 0) + Modifier(target, IE_DEX) + level);
		if (core->HasFeedback(FT_COMBAT)) {
			displaymsg->DisplayStringName(fmt::format(u"Deflect Attacks: {} damage less", reduced), GUIColors::WHITE, &target);
		}
		return std::max(0, reduced);
	}

	int WeaponHit(Actor& attacker, Actor& target, int damage)
	{
		damage += MarkDamage(attacker, target);
		damage -= Deflect(target, attacker, damage);
		damage -= UncannyDodge(target, damage);
		return std::max(0, damage);
	}

	// --- the 2024 classes in combat ---

	// the highest class level of the actor's classes that have a feature (a 5eclass.2da level column) from that level
	static int FeatureLevel(const Actor& actor, int FifthEditionRules::ClassRules::*from)
	{
		int best = 0;
		for (const auto& entry : Rules().classes) {
			const int level = entry.second.*from;
			if (level <= 0) continue;
			const int classLevel = ClassLevel(actor, entry.first);
			if (classLevel >= level) best = std::max(best, classLevel);
		}
		return best;
	}

	static EffectRef fx_set_state_ref = { "State:Set", -1 };

	// once a round (a feature's "once per turn"): false when the named state is on the actor; else it is set for a round.
	// Without the 5erules.2da row, the round's first attack counts instead.
	static bool OncePerRound(Actor& actor, const char* name, uint8_t context)
	{
		const auto it = Rules().namedStates.find(name);
		if (it == Rules().namedStates.end()) return context & FirstAttackOfRound;
		if (actor.HasSpellState(ieDword(it->second))) return false;
		auto fx = EffectQueue::CreateEffect(fx_set_state_ref, 0, ieDword(it->second), FX_DURATION_INSTANT_LIMITED);
		if (!fx) return false;
		fx->IsVariable = 1; // a SPLSTATE.IDS value
		fx->Duration = core->Time.round_sec;
		core->ApplyEffect(std::move(fx), &actor, &actor);
		return true;
	}

	int RageDamage(const Actor& actor)
	{
		if (!Rules().HasNamedState(actor, "RAGE")) return 0;
		const int level = FeatureLevel(actor, &FifthEditionRules::ClassRules::rageLevel);
		if (!level) return 0;
		if (level >= 16) return 4;
		return level >= 9 ? 3 : 2;
	}

	int SneakAttackDice(const Actor& actor)
	{
		const int level = FeatureLevel(actor, &FifthEditionRules::ClassRules::sneakLevel);
		return level > 0 ? (level + 1) / 2 : 0;
	}

	// an ally of the attacker (not incapacitated) within 5 feet of the target
	static bool AllyNextTo(const Actor& attacker, const Actor& target)
	{
		const Map* area = target.GetCurrentArea();
		if (!area) return false;
		const bool attackerEvil = attacker.GetStat(IE_EA) >= EA_EVILCUTOFF;
		for (const Actor* other : area->GetAllActorsInRadius(target.Pos, GA_NO_DEAD | GA_NO_UNSCHEDULED | GA_NO_HIDDEN, 5 * 16 / 5 + 16)) {
			if (other == &attacker || other == &target || other->GetStat(IE_EA) == EA_INANIMATE) continue;
			if ((other->GetStat(IE_EA) >= EA_EVILCUTOFF) != attackerEvil || other->GetStat(IE_EA) == EA_NEUTRAL) continue;
			if (Combat5e::Incapacitated(*other)) continue;
			if (PersonalDistance(other, &target) <= 5 * 16 / 5) return true;
		}
		return false;
	}

	// no creature but the target within 5 feet of the attacker (Rakish Audacity)
	static bool AloneWith(const Actor& attacker, const Actor& target)
	{
		const Map* area = attacker.GetCurrentArea();
		if (!area || PersonalDistance(&attacker, &target) > 5 * 16 / 5) return false;
		for (const Actor* other : area->GetAllActorsInRadius(attacker.Pos, GA_NO_DEAD | GA_NO_UNSCHEDULED | GA_NO_HIDDEN | GA_NO_SELF, 5 * 16 / 5 + 16, &attacker)) {
			if (other == &target || other->GetStat(IE_EA) == EA_INANIMATE) continue;
			if (PersonalDistance(other, &attacker) <= 5 * 16 / 5) return false;
		}
		return true;
	}

	// the dice of a spell's NEXTHIT on the attacker (Divine Smite), its effects gone with the hit
	static int NextHitDamage(Actor& attacker, bool critical)
	{
		const FifthEditionRules& rules = Rules();
		auto it = attacker.fxqueue.GetFirstEffect();
		while (const Effect* fx = attacker.fxqueue.GetNextEffect(it)) {
			if (fx->TimingMode == FX_DURATION_JUST_EXPIRED) continue;
			const auto* spellRules = rules.GetSpell(fx->SourceRef);
			if (!spellRules || spellRules->nextHitDice <= 0 || spellRules->nextHitSides <= 0) continue;
			const ResRef spell = fx->SourceRef;
			const int damage = core->Roll(spellRules->nextHitDice * (critical ? 2 : 1), spellRules->nextHitSides, 0);
			attacker.fxqueue.RemoveAllEffects(spell);
			return damage;
		}
		return 0;
	}

	int ClassHit(Actor& attacker, Actor& target, const WeaponInfo& wi, int damage, uint8_t context, int advantage, bool critical)
	{
		const FifthEditionRules& rules = Rules();
		if (!rules.loaded || damage <= 0) return damage;
		const bool melee = wi.wflags & WEAPON_MELEE;
		const int crit = critical ? 2 : 1;
		int extra = 0;
		// Rage: melee weapon damage
		const int rage = melee ? RageDamage(attacker) : 0;
		extra += rage;
		const bool reckless = rules.HasNamedState(attacker, "RECKLESS");
		// Frenzy (Berserker): raging and reckless, the round's first hit deals the rage bonus in d6
		if (rage && reckless && rules.HasNamedState(attacker, "FRENZY") && OncePerRound(attacker, "FRENZY_USED", context)) {
			extra += core->Roll(rage * crit, 6, 0);
		}
		// Brutal Strike: reckless, the round's first hit deals 1d10 more (2d10 from level 17)
		if (reckless && melee && rules.HasNamedState(attacker, "BRUTAL_STRIKE") && OncePerRound(attacker, "BRUTAL_USED", context)) {
			extra += core->Roll((rules.HasNamedState(attacker, "BRUTAL_STRIKE2") ? 2 : 1) * crit, 10, 0);
		}
		// Sneak Attack: a finesse or ranged weapon, with advantage or an ally next to the target, once a round
		const int sneak = SneakAttackDice(attacker);
		if (sneak && advantage >= 0 && (wi.wflags & (WEAPON_FINESSE | WEAPON_RANGED))) {
			const bool rakish = rules.HasNamedState(attacker, "RAKISH") && AloneWith(attacker, target);
			if ((advantage > 0 || rakish || AllyNextTo(attacker, target)) && OncePerRound(attacker, "SNEAK_USED", context)) {
				const int dice = core->Roll(sneak * crit, 6, 0);
				extra += dice;
				if (core->HasFeedback(FT_COMBAT)) {
					displaymsg->DisplayStringName(fmt::format(u"Sneak Attack: {} damage", dice), GUIColors::WHITE, &attacker);
				}
			}
		}
		// Divine Strike (Blessed Strikes): the round's first hit, 1d8 (2d8 from level 14)
		if (rules.HasNamedState(attacker, "DIVINE_STRIKE") && OncePerRound(attacker, "DIVINE_USED", context)) {
			extra += core->Roll((rules.HasNamedState(attacker, "DIVINE_STRIKE2") ? 2 : 1) * crit, 8, 0);
		}
		// Radiant Strikes (paladin 11): every melee hit 1d8
		if (melee && rules.HasNamedState(attacker, "RADIANT_STRIKES")) extra += core->Roll(crit, 8, 0);
		// Colossus Slayer (Hunter): once a round, 1d8 against a creature below its hit point maximum
		if (rules.HasNamedState(attacker, "COLOSSUS_SLAYER") && target.GetBase(IE_HITPOINTS) < target.GetStat(IE_MAXHITPOINTS) &&
		    OncePerRound(attacker, "COLOSSUS_USED", context)) {
			extra += core->Roll(crit, 8, 0);
		}
		// Divine Smite and the like: the next hit
		extra += NextHitDamage(attacker, critical);
		// Fancy Footwork (Swashbuckler): the creature attacked in melee makes no opportunity attack on the attacker
		if (melee && rules.HasNamedState(attacker, "FANCY_FOOTWORK")) Combat5e::Disengage(attacker);
		return damage + extra;
	}

	int UncannyDodge(Actor& target, int damage)
	{
		if (damage <= 0 || !Combat5e::Enabled() || !Combat5e::HasReaction(target) || Combat5e::Incapacitated(target)) return 0;
		if (!FeatureLevel(target, &FifthEditionRules::ClassRules::uncannyLevel)) return 0;
		if (Combat5e::GetSetting(target, UncannyDodgeKey) == ActorCombat5e::Setting::Never) return 0;
		Combat5e::UseReaction(target);
		const int reduced = damage / 2;
		if (core->HasFeedback(FT_COMBAT)) {
			displaymsg->DisplayStringName(fmt::format(u"Uncanny Dodge: {} damage less", reduced), GUIColors::WHITE, &target);
		}
		return reduced;
	}

	int EvasionDamage(const Actor& actor, ieDword saveTypes, bool saved, int damage)
	{
		constexpr ieDword dexSave = 2; // breath
		if (!(saveTypes & dexSave) || !FeatureLevel(actor, &FifthEditionRules::ClassRules::evasionLevel)) return -1;
		if (Combat5e::Incapacitated(actor)) return -1;
		return saved ? 0 : damage / 2;
	}

	bool RerollSave(Actor& actor, int& bonus)
	{
		for (const auto& entry : Rules().classes) {
			const ResRef& pool = entry.second.rerollPool;
			if (pool.IsEmpty() || PoolLeft(actor, pool) <= 0) continue;
			ChangePool(actor, pool, 1);
			bonus = ClassLevel(actor, entry.first);
			if (core->HasFeedback(FT_COMBAT)) displaymsg->DisplayStringName(u"Indomitable: rerolls the save", GUIColors::WHITE, &actor);
			return true;
		}
		return false;
	}

	int InspirationDie(Actor& actor, bool use)
	{
		const FifthEditionRules& rules = Rules();
		const auto it = rules.namedStates.find("INSPIRED");
		if (it == rules.namedStates.end() || !actor.HasSpellState(ieDword(it->second))) return 0;
		// the die of the bard who gave it (d6, d8 at 5, d10 at 10, d12 at 15)
		EffectQueue::ResolveEffect(fx_set_state_ref);
		const Effect* given = nullptr;
		auto fxIt = actor.fxqueue.GetFirstEffect();
		while (const Effect* fx = actor.fxqueue.GetNextEffect(fxIt)) {
			if (fx->Opcode == ieDword(fx_set_state_ref.opcode) && fx->Parameter2 == ieDword(it->second) &&
			    fx->TimingMode != FX_DURATION_JUST_EXPIRED) {
				given = fx;
				break;
			}
		}
		if (!given) return 0;
		const Game* game = core->GetGame();
		const Actor* bard = game ? game->GetActorByGlobalID(given->CasterID) : nullptr;
		const int level = bard ? FeatureLevel(*bard, &FifthEditionRules::ClassRules::inspireLevel) : 0;
		int sides = 6;
		for (const int from : { 5, 10, 15 }) {
			if (level >= from) sides += 2;
		}
		if (!use) return sides;
		const ResRef spell = given->SourceRef;
		const int roll = core->Roll(1, sides, 0);
		actor.fxqueue.RemoveAllEffects(spell);
		if (core->HasFeedback(FT_COMBAT)) {
			displaymsg->DisplayStringName(fmt::format(u"Bardic Inspiration: +{}", roll), GUIColors::WHITE, &actor);
		}
		return roll;
	}

	int SaveBonus(const Actor& actor)
	{
		const FifthEditionRules& rules = Rules();
		const auto it = rules.namedStates.find("AURA_PROTECTION");
		const Map* area = actor.GetCurrentArea();
		if (it == rules.namedStates.end() || !area) return 0;
		// Aura of Protection: the best CHA modifier (at least 1) of an ally paladin within 10 feet, the actor included
		int best = 0;
		const bool evil = actor.GetStat(IE_EA) >= EA_EVILCUTOFF;
		for (const Actor* other : area->GetAllActorsInRadius(actor.Pos, GA_NO_DEAD | GA_NO_UNSCHEDULED, 10 * 16 / 5 + 16)) {
			if (!other->HasSpellState(ieDword(it->second)) || (other->GetStat(IE_EA) >= EA_EVILCUTOFF) != evil) continue;
			if (other != &actor && (PersonalDistance(other, &actor) > 10 * 16 / 5 || Combat5e::Incapacitated(*other))) continue;
			best = std::max(best, std::max(1, Modifier(*other, IE_CHR)));
		}
		return best;
	}

	int AttackAdvantage(const Actor& attacker, const Actor& target)
	{
		// Assassinate (simplified): advantage against a creature that has not picked a target yet
		if (Rules().HasNamedState(attacker, "ASSASSINATE") && !target.objects.LastTarget && !target.InParty) return 1;
		return 0;
	}

	static int SpellSchool(const ResRef& spell, int& level)
	{
		const Spell* spl = gamedata->GetSpell(spell, true);
		if (!spl) return 0;
		const int school = int(spl->PrimaryType);
		level = int(spl->SpellLevel);
		gamedata->FreeSpell(spl, spell, false);
		return school;
	}

	void ModifyAnySpell(Actor& caster, const ResRef& spell, Projectile& projectile, EffectQueue& effects)
	{
		const FifthEditionRules& rules = Rules();
		if (!rules.loaded || !SlottedSpell(spell)) return;
		const bool life = rules.HasNamedState(caster, "DISCIPLE_OF_LIFE");
		const bool sculpt = rules.HasNamedState(caster, "SCULPT_SPELLS");
		const bool empowered = rules.HasNamedState(caster, "EMPOWERED_EVOCATION");
		if (!life && !sculpt && !empowered) return;
		int level = 0;
		constexpr int evocation = 6; // BG2's invocation school
		const int school = SpellSchool(spell, level);
		static EffectRef fx_heal_ref = { "CurrentHPModifier", -1 };
		EffectQueue::ResolveEffect(fx_damage_ref);
		EffectQueue::ResolveEffect(fx_heal_ref);
		bool damaged = false;
		auto it = effects.GetFirstEffect();
		while (Effect* fx = effects.GetNextEffect(it)) {
			// Disciple of Life: healing spells heal 2 + the spell's level more
			if (life && fx->Opcode == ieDword(fx_heal_ref.opcode) && !(fx->Parameter2 & 0xff)) fx->Parameter1 += ieDword(2 + level);
			// Empowered Evocation: INT on one damage roll of an evocation
			if (empowered && school == evocation && !damaged && fx->Opcode == ieDword(fx_damage_ref.opcode)) {
				fx->Parameter1 += ieDword(std::max(0, Modifier(caster, IE_INT)));
				damaged = true;
			}
		}
		// Sculpt Spells: an evocation's area spares the caster's allies
		if (sculpt && school == evocation && projectile.Extension) {
			auto extension = MakeHolder<ProjectileExtension>(*projectile.Extension);
			extension->AFlags = (extension->AFlags & ~PAF_TARGET) | PAF_ENEMY;
			extension->APFlags &= ~APF_INVERT_TARGET;
			projectile.Extension = extension;
		}
	}

	// --- Unarmored Defense, Martial Arts ---

	int UnarmoredBonus(const Actor& actor)
	{
		const FifthEditionRules& rules = Rules();
		if (rules.classes.empty()) return 0;
		ieDword stat = 0;
		const auto* kit = Kit(actor);
		// a kit's Unarmored Defense from its level (5ekit.2da UNARMOREDLV: a subclass's at 3, the Barbarian's at 1)
		if (kit && kit->unarmoredStat && int(actor.GetXPLevel(true)) >= kit->unarmoredLevel) stat = kit->unarmoredStat;
		if (!stat) {
			for (const auto& entry : rules.classes) {
				if (entry.second.unarmoredStat && ClassLevel(actor, entry.first) > 0) {
					stat = entry.second.unarmoredStat;
					break;
				}
			}
		}
		if (!stat) return 0;
		const Inventory& inventory = actor.inventory;
		// body armour (robes are no armour), and for the monk's (WIS) any shield
		const int armorSlot = Inventory::GetArmorSlot();
		const CREItem* worn = inventory.GetSlotItem(ieDword(armorSlot));
		if (worn) {
			const Item* itm = gamedata->GetItem(worn->ItemResRef, true);
			if (itm) {
				const bool armour = itm->AnimationType.c_str()[1] == 'A';
				gamedata->FreeItem(itm, worn->ItemResRef, false);
				if (armour) return 0;
			}
		}
		if (stat == IE_WIS && inventory.GetShieldItemType() == 12 /* shield */) return 0;
		return std::max(0, Modifier(actor, stat));
	}

	bool BonusUnarmedStrike(const Actor& actor)
	{
		const FifthEditionRules& rules = Rules();
		if (rules.classes.empty() || !Combat5e::Enabled()) return false;
		bool martial = false;
		for (const auto& entry : rules.classes) {
			if (entry.second.martialArtsLevel > 0 && ClassLevel(actor, entry.first) >= entry.second.martialArtsLevel) martial = true;
		}
		if (!martial) return false;
		return actor.inventory.GetEquippedSlot() == Inventory::GetFistSlot();
	}

	// --- Dark One's Blessing ---

	void Killed(Actor& killer, const Actor& victim)
	{
		const auto* kit = Kit(killer);
		std::vector<ResRef> spells;
		if (kit && !kit->onKill.IsEmpty()) spells.push_back(kit->onKill);
		for (const auto& option : Rules().choiceOptions) {
			if (!option.onKill.IsEmpty() && HasFeature(killer, option)) spells.push_back(option.onKill);
		}
		if (spells.empty()) return;
		// only creatures hostile to the killer's side count
		if (killer.InParty && victim.GetStat(IE_EA) < EA_EVILCUTOFF) return;
		if (killer.GetXPLevel(true) < 3) return;
		for (const ResRef& spell : spells) {
			core->ApplySpell(spell, &killer, &killer, int(killer.GetXPLevel(true)));
		}
	}

	// --- the 2014 wizard schools (rules-spec 7e) ---

	void SpellKill(Actor& caster, const Actor& victim, const ResRef& spell)
	{
		const FifthEditionRules& rules = Rules();
		if (!rules.loaded || &caster == &victim || !rules.HasNamedState(caster, "GRIM_HARVEST")) return;
		// not constructs and undead
		if (victim.GetStat(IE_GENERAL) == GEN_UNDEAD || victim.GetStat(IE_EA) == EA_INANIMATE) return;
		if (!SlottedSpell(spell) || caster.GetStat(IE_STATE_ID) & STATE_DEAD) return;
		// once per turn: the first kill of a round (a fireball's victims heal once)
		if (!OncePerRound(caster, "GRIM_USED", 0)) return;
		int level = 0;
		constexpr int necromancy = 7;
		const int school = SpellSchool(spell, level);
		const int healed = std::max(1, level) * (school == necromancy ? 3 : 2);
		caster.NewBase(IE_HITPOINTS, ieDword(healed), MOD_ADDITIVE); // as a healing effect: up to the maximum
		if (core->HasFeedback(FT_COMBAT)) {
			displaymsg->DisplayStringName(fmt::format(u"Grim Harvest: {} hit points", healed), GUIColors::WHITE, &caster);
		}
	}

	static int ProficiencyOf(const Actor& actor);

	void Summoned(const Actor& summoner, Actor& creature)
	{
		const FifthEditionRules& rules = Rules();
		if (!rules.loaded) return;
		int extraHP = 0;
		// Durable Summons (School of Conjuration, level 14): 30 more hit points
		if (rules.HasNamedState(summoner, "DURABLE_SUMMONS")) extraHP += 30;
		// Undead Thralls (School of Necromancy, level 6): undead gain the wizard's level in hit points and its
		// proficiency bonus on their damage
		if (rules.HasNamedState(summoner, "UNDEAD_THRALLS") && creature.GetStat(IE_GENERAL) == GEN_UNDEAD) {
			constexpr ieDword mage = 1;
			extraHP += std::max(1, ClassLevel(summoner, mage));
			creature.SetBase(IE_DAMAGEBONUS, creature.GetBase(IE_DAMAGEBONUS) + ieDword(ProficiencyOf(summoner)));
		}
		if (!extraHP) return;
		creature.SetBase(IE_MAXHITPOINTS, creature.GetBase(IE_MAXHITPOINTS) + ieDword(extraHP));
		creature.SetBase(IE_HITPOINTS, creature.GetBase(IE_HITPOINTS) + ieDword(extraHP));
	}

	bool ConcentrationKept(const Actor& actor)
	{
		const FifthEditionRules& rules = Rules();
		// Focused Conjuration (School of Conjuration, level 10): damage doesn't break concentration on a conjuration
		if (actor.combat5e.concentration.IsEmpty() || !rules.HasNamedState(actor, "FOCUSED_CONJURATION")) return false;
		int level = 0;
		constexpr int conjuration = 2;
		return SpellSchool(actor.combat5e.concentration, level) == conjuration;
	}

	// --- feats and weapon mastery ---

	static int ProficiencyOf(const Actor& actor)
	{
		return FifthEditionRules::ProficiencyBonus(Rules().ProficiencyLevel(actor));
	}

	static int CharacterLevel(const Actor& actor);

	int ExtraHitPoints(const Actor& actor)
	{
		if (!Rules().HasNamedState(actor, "TOUGH")) return 0;
		return 2 * std::max(1, CharacterLevel(actor));
	}

	int WeaponDamageDice(const Actor& attacker, const WeaponInfo& wi, int dice, int sides, int bonus, uint8_t context, const std::function<int(int, int, int)>& roll)
	{
		const FifthEditionRules& rules = Rules();
		const bool fist = wi.slot == Inventory::GetFistSlot();
		// Tavern Brawler: unarmed strikes deal 1d4, and a 1 is rolled again
		const bool brawler = fist && rules.HasNamedState(attacker, "TAVERN_BRAWLER");
		if (brawler && dice == 1 && sides < 4) sides = 4;
		auto once = [&]() {
			int damage = roll(dice, sides, bonus);
			if (brawler && damage - bonus == 1) damage = roll(dice, sides, bonus);
			return damage;
		};
		int damage = once();
		// Savage Attacker: once a turn (the round's first attack), the damage dice twice, the better roll kept
		if (context & FirstAttackOfRound && rules.HasNamedState(attacker, "SAVAGE_ATTACKER")) {
			damage = std::max(damage, once());
		}
		return damage;
	}

	std::string MasteryOf(const Actor& actor, int proficiency)
	{
		for (const auto& mastery : Rules().masteries) {
			if (mastery.proficiency != proficiency) continue;
			const auto* choice = Rules().GetChoice(mastery.option);
			if (choice ? HasFeature(actor, *choice) : actor.fxqueue.HasSource(mastery.option) != nullptr) return mastery.property;
		}
		return "";
	}

	// body armour of the heavy kinds (chain, splint, plate: the item's animation 3A or 4A)
	static bool HeavyArmour(const Actor& actor)
	{
		const CREItem* worn = actor.inventory.GetSlotItem(ieDword(Inventory::GetArmorSlot()));
		if (!worn) return false;
		const Item* itm = gamedata->GetItem(worn->ItemResRef, true);
		if (!itm) return false;
		const char* anim = itm->AnimationType.c_str();
		const bool heavy = anim[1] == 'A' && (anim[0] == '3' || anim[0] == '4');
		gamedata->FreeItem(itm, worn->ItemResRef, false);
		return heavy;
	}

	// the ability modifier of a weapon attack: DEX for ranged weapons, else STR (finesse picks the better)
	static int AttackAbilityModifier(const Actor& attacker, const WeaponInfo& wi)
	{
		const int str = FifthEditionRules::AbilityModifier(int(attacker.GetStat(IE_STR)));
		const int dex = FifthEditionRules::AbilityModifier(int(attacker.GetStat(IE_DEX)));
		if (wi.wflags & WEAPON_RANGED) return dex;
		if (wi.wflags & WEAPON_FINESSE) return std::max(str, dex);
		return str;
	}

	static void ApplyPropertySpell(Actor& attacker, Actor& target, const FifthEditionRules::MasteryProperty& prop)
	{
		if (prop.spell.IsEmpty()) return;
		Actor& on = prop.self ? attacker : target;
		core->ApplySpell(prop.spell, &on, &attacker, int(attacker.GetXPLevel(true)));
	}

	static void Mastery(Actor& attacker, Actor& target, const WeaponInfo& wi, int damageType, uint8_t context)
	{
		const std::string property = MasteryOf(attacker, wi.prof);
		if (property.empty()) return;
		const FifthEditionRules& rules = Rules();
		const auto propIt = rules.masteryProperties.find(property);
		if (property == "PUSH") {
			// 10 feet away from the attacker, unless the target is large
			if (target.GetStat(IE_MC_FLAGS) & MC_LARGE_CREATURE) return;
			static EffectRef fx_wing_buffet_ref = { "WingBuffet", -1 };
			auto push = EffectQueue::CreateEffect(fx_wing_buffet_ref, 4, 2, FX_DURATION_INSTANT_LIMITED);
			if (!push) return;
			push->Duration = 1;
			push->Source = attacker.Pos;
			core->ApplyEffect(std::move(push), &target, &attacker);
		} else if (property == "CLEAVE") {
			// once a turn: the weapon's dice (no modifier) to the nearest other enemy within reach
			if (!(context & FirstAttackOfRound) || !(wi.wflags & WEAPON_MELEE) || !wi.extHeader || !attacker.GetCurrentArea()) return;
			const Map* area = attacker.GetCurrentArea();
			std::vector<Actor*> near = area->GetAllActorsInRadius(attacker.Pos, GA_NO_DEAD | GA_NO_NEUTRAL | GA_NO_ALLY | GA_NO_SELF | GA_NO_UNSCHEDULED | GA_NO_HIDDEN,
									      wi.range ? wi.range : 1, &attacker);
			Actor* second = nullptr;
			for (Actor* other : near) {
				if (other == &target || other->GetStat(IE_STATE_ID) & STATE_DEAD) continue;
				if (!second || Distance(attacker.Pos, other->Pos) < Distance(attacker.Pos, second->Pos)) second = other;
			}
			if (!second) return;
			const int damage = core->Roll(wi.extHeader->DiceThrown, wi.extHeader->DiceSides, 0);
			if (damage > 0) second->Damage(damage, damageType, &attacker);
		} else if (propIt != rules.masteryProperties.end()) {
			const FifthEditionRules::MasteryProperty& prop = propIt->second;
			if (prop.save) {
				// a CON save (the engine's death save) against 8 + proficiency + the attack's ability modifier
				constexpr ieDword conSave = 2;
				const int dc = 8 + ProficiencyOf(attacker) + AttackAbilityModifier(attacker, wi);
				int roll = RAND(1, 20);
				const int advantage = rules.SaveAdvantage(target, conSave);
				if (advantage) {
					const int other = RAND(1, 20);
					roll = advantage > 0 ? std::max(roll, other) : std::min(roll, other);
				}
				const int modifier = rules.saves ? rules.SaveModifier(target, conSave) : FifthEditionRules::AbilityModifier(int(target.GetStat(IE_CON)));
				if (roll + modifier >= dc) return;
			}
			ApplyPropertySpell(attacker, target, prop);
		}
	}

	int FeatHit(Actor& attacker, Actor& target, const WeaponInfo& wi, int damage, int damageType, uint8_t context)
	{
		const FifthEditionRules& rules = Rules();
		if (!rules.loaded) return damage;
		// Great Weapon Master: a heavy (two-handed melee) weapon's hit deals the proficiency bonus more
		if (wi.wflags & WEAPON_MELEE && wi.itemflags & IE_INV_ITEM_TWOHANDED && rules.HasNamedState(attacker, "GREAT_WEAPON_MASTER")) {
			damage += ProficiencyOf(attacker);
		}
		// Heavy Armor Master: bludgeoning, piercing and slashing damage less by the proficiency bonus in heavy armour
		if (rules.HasNamedState(target, "HEAVY_ARMOR_MASTER") && HeavyArmour(target)) {
			damage = std::max(0, damage - ProficiencyOf(target));
		}
		Mastery(attacker, target, wi, damageType, context);
		// Sentinel: a creature hit by its opportunity attack stops
		if (context & OpportunityAttack && rules.HasNamedState(attacker, "SENTINEL")) {
			const auto it = rules.masteryProperties.find("SENTINEL");
			if (it != rules.masteryProperties.end()) ApplyPropertySpell(attacker, target, it->second);
		}
		return damage;
	}

	void WeaponMiss(Actor& attacker, Actor& target, const WeaponInfo& wi, int damageType)
	{
		if (!Rules().loaded || MasteryOf(attacker, wi.prof) != "GRAZE") return;
		const int damage = AttackAbilityModifier(attacker, wi);
		if (damage > 0) target.Damage(damage, damageType, &attacker);
	}

	bool NickOffhand(const Actor& actor)
	{
		if (!Rules().loaded) return false;
		const WeaponInfo& offhand = actor.weaponInfo[1];
		return offhand.extHeader && MasteryOf(actor, offhand.prof) == "NICK";
	}

	// --- features given at a class level (5egrant.2da) ---

	static bool GrantApplies(const Actor& actor, const FifthEditionRules::Grant& grant)
	{
		if (ClassLevel(actor, grant.classID) < grant.level) return false;
		if (!grant.kit.empty() && !KitSpecMatches(grant.kit, KitRowName(actor))) return false;
		return grant.needs.IsEmpty() || actor.fxqueue.HasSource(grant.needs);
	}

	bool GrantDue(const Actor& actor, const ResRef& spell)
	{
		for (const auto& grant : Rules().grants) {
			if (grant.spell == spell && GrantApplies(actor, grant)) return true;
		}
		return false;
	}

	int LearnPriestList(Actor& actor)
	{
		if (!actor.InParty || !actor.spellbook.FreePrepared(IE_SPELL_TYPE_PRIEST)) return 0;
		// the class flag of its priest lists (Spellbook.GetClassFlag): cleric spells, druid spells, or both
		SessionRules::Table clskills("clskills");
		if (!clskills) return 0;
		std::vector<std::string> rows;
		if (!actor.classLevels5e.Empty()) {
			for (const auto& taken : actor.CurrentClassLevels5e().Taken()) {
				rows.push_back(SessionRules::ClassRowName(long(taken.first)));
			}
		} else {
			rows.push_back(SessionRules::ClassRowName(long(actor.GetBase(IE_CLASS))));
		}
		bool cleric = false;
		bool druid = false;
		long mask = 0;
		for (const std::string& row : rows) {
			if (row.empty()) continue;
			const std::string clericTable = clskills.Get(row, "CLERICSPELL");
			const std::string druidTable = clskills.Get(row, "DRUIDSPELL");
			if (!SessionRules::IsStar(clericTable)) {
				cleric = true;
				mask = SessionRules::ClassFlag(clericTable);
			} else if (!SessionRules::IsStar(druidTable)) {
				druid = true;
				mask = SessionRules::ClassFlag(druidTable);
			}
		}
		if (!cleric && !druid) return 0;
		if (cleric && druid) mask = 0;
		Spellbook& book = actor.spellbook;
		int highest = -1;
		for (unsigned int level = 0; level < book.GetSpellLevelCount(IE_SPELL_TYPE_PRIEST) && level < 7; ++level) {
			if (book.GetMemorizableSpellsCount(IE_SPELL_TYPE_PRIEST, level, false) > 0) highest = int(level);
		}
		const long alignment = long(actor.GetStat(IE_ALIGNMENT));
		int learnt = 0;
		for (int level = 0; level <= highest; ++level) {
			for (const ResRef& spell : SessionRules::PriestSpells(mask, alignment, level + 1)) {
				// the spells the 5e lists removed stay out of the book: never prepared, never offered
				if (book.KnowSpell(spell, IE_SPELL_TYPE_PRIEST, level) || FifthEditionRules::Active().SpellRemoved(spell)) continue;
				if (actor.LearnSpell(spell, 0) == LSR_OK) ++learnt;
			}
		}
		return learnt;
	}

	int GrantFeatures(Actor& actor)
	{
		const FifthEditionRules& rules = Rules();
		int given = 0;
		// a grant may meet another's NEEDS (a kit's subclass, then the subclass's features), so go round until none is new
		for (int pass = 0; pass < 4; ++pass) {
			bool more = false;
			for (const auto& grant : rules.grants) {
				if (actor.fxqueue.HasSource(grant.spell) || !GrantApplies(actor, grant)) continue;
				core->ApplySpell(grant.spell, &actor, &actor, int(actor.GetXPLevel(true)));
				// a grant whose spell leaves nothing on the character would come back every time: never again this pass
				if (!actor.fxqueue.HasSource(grant.spell)) {
					Log(WARNING, "Features5e", "Grant {} leaves no effect on {}", grant.spell, fmt::WideToChar { actor.GetName() });
					continue;
				}
				++given;
				more = true;
			}
			if (!more) break;
		}
		// a companion's own choices (5ecomp.2da): Divine Order and Primal Order, when it has made none
		for (const auto& entry : rules.companionOptions) {
			// CanChooseFeature: an option of the table, the class level, and a pick left (none once it has one)
			if (entry.first != actor.GetScriptName() || !CanChooseFeature(actor, entry.second)) continue;
			if (ChooseFeature(actor, entry.second)) ++given;
		}
		return given;
	}

	// --- class features chosen on the level-up screen ---

	static const FifthEditionRules::Feat* FeatOf(const FifthEditionRules::ChoiceOption& option)
	{
		return Rules().GetFeat(option.option);
	}

	// how many times the actor has the option: a repeatable feat (an Ability Score Improvement) once per
	// FEAT_MARKER effect it left, anything else once or not at all
	static int OptionCount(const Actor& actor, const FifthEditionRules::ChoiceOption& option)
	{
		// an option the character's kit gives at this level (5egrant.2da: a BG2 kit's subclass) counts before the engine applies it
		if (GrantDue(actor, option.option)) return 1;
		if (option.innate) return actor.spellbook.KnowSpell(option.option) ? 1 : 0;
		const auto* feat = FeatOf(option);
		const int marker = Rules().featMarkerState;
		if (feat && feat->repeatable && marker >= 0) {
			static EffectRef fx_set_state_ref = { "State:Set", -1 };
			return int(actor.fxqueue.CountEffects(fx_set_state_ref, 0xffffffff, ieDword(marker), ResRef(), option.option));
		}
		return actor.fxqueue.HasSource(option.option) != nullptr ? 1 : 0;
	}

	bool HasFeature(const Actor& actor, const FifthEditionRules::ChoiceOption& option)
	{
		return OptionCount(actor, option) > 0;
	}

	static int CharacterLevel(const Actor& actor);

	static int ClassLevelOfGroup(const Actor& actor, const FifthEditionRules::ChoiceGroup& group)
	{
		if (group.raceID) return actor.GetBase(IE_RACE) == group.raceID ? CharacterLevel(actor) : 0;
		if (!group.kit.empty() && !KitSpecMatches(group.kit, KitRowName(actor))) return 0;
		if (!group.needs.IsEmpty()) {
			const auto* needs = Rules().GetChoice(group.needs);
			if (!needs || !HasFeature(actor, *needs)) return 0;
		}
		return ClassLevel(actor, group.classID);
	}

	int FeaturePicks(const Actor& actor, const FifthEditionRules::ChoiceGroup& group)
	{
		const int level = ClassLevelOfGroup(actor, group);
		if (level <= 0 || group.picks.empty()) return 0;
		return group.picks[size_t(std::min<int>(level, int(group.picks.size())) - 1)];
	}

	// a family's picks (the sum of its groups') and its highest class level among them
	static void FamilyPicks(const Actor& actor, const std::string& family, int& picks, int& level)
	{
		picks = 0;
		level = 0;
		for (const auto& group : Rules().choiceGroups) {
			if (group.Family() != family) continue;
			picks += FeaturePicks(actor, group);
			level = std::max(level, ClassLevelOfGroup(actor, group));
		}
	}

	// the character level a feat's LEVEL is compared with
	static int CharacterLevel(const Actor& actor)
	{
		const int level5e = Rules().CharacterLevel(actor);
		if (level5e > 0) return level5e;
		if (!actor.classLevels5e.Empty()) return actor.classLevels5e.Total();
		return int(actor.GetXPLevel(false));
	}

	// whether a feat may be taken now (besides having picks left): its level, prerequisites, repeats and the cap
	static bool FeatAllowed(const Actor& actor, const FifthEditionRules::ChoiceOption& option, std::string* reason)
	{
		auto refuse = [reason](std::string why) {
			if (reason) *reason = std::move(why);
			return false;
		};
		const auto* feat = FeatOf(option);
		if (!feat) return true;
		if (OptionCount(actor, option) > 0 && !feat->repeatable) return refuse("already chosen");
		if (CharacterLevel(actor) < feat->level) return refuse("character level too low");
		static const std::array<unsigned int, 6> stats { IE_STR, IE_DEX, IE_CON, IE_INT, IE_WIS, IE_CHR };
		if (!feat->prerequisites.empty()) {
			bool met = false;
			for (const auto& alternative : feat->prerequisites) {
				met = met || std::all_of(alternative.begin(), alternative.end(), [&actor](const FifthEditionRules::AbilityMinimum& minimum) {
					      return int(actor.GetBase(minimum.stat)) >= minimum.score;
				      });
			}
			if (!met) return refuse("prerequisites not met");
		}
		for (const auto& increase : feat->increases) {
			if (int(actor.GetBase(stats[size_t(increase.first)])) + increase.second > Rules().abilityCap) return refuse("an ability would go above its cap");
		}
		return true;
	}

	// the family's options the actor has (repeats counted), and those it could take at its class level
	static void CountOptions(const Actor& actor, const std::string& family, int level, int& known, std::vector<ResRef>* open)
	{
		known = 0;
		for (const auto& option : Rules().choiceOptions) {
			if (option.group != family) continue;
			const int count = OptionCount(actor, option);
			known += count;
			const auto* feat = FeatOf(option);
			if (count > 0 && !(feat && feat->repeatable)) continue;
			if (open && level >= option.level && FeatAllowed(actor, option, nullptr)) {
				open->push_back(option.option);
			}
		}
		// the origin feat of the character's background was not a pick
		const auto* background = Rules().BackgroundOf(actor);
		if (background && !background->feat.IsEmpty()) {
			const auto* choice = Rules().GetChoice(background->feat);
			if (choice && choice->group == family && OptionCount(actor, *choice) > 0) --known;
		}
	}

	std::vector<FeatureChoice> FeatureChoices(const Actor& actor)
	{
		std::vector<FeatureChoice> result;
		std::vector<std::string> families;
		for (const auto& group : Rules().choiceGroups) {
			if (std::find(families.begin(), families.end(), group.Family()) == families.end()) families.push_back(group.Family());
		}
		for (const std::string& family : families) {
			int picks = 0;
			int level = 0;
			FamilyPicks(actor, family, picks, level);
			if (picks <= 0) continue;
			FeatureChoice choice;
			int known = 0;
			CountOptions(actor, family, level, known, &choice.options);
			choice.group = family;
			choice.pending = std::min(picks - known, int(choice.options.size()));
			if (choice.pending > 0) result.push_back(std::move(choice));
		}
		return result;
	}

	bool CanChooseFeature(const Actor& actor, const ResRef& option, std::string* reason)
	{
		auto refuse = [reason](const char* why) {
			if (reason) *reason = why;
			return false;
		};
		const auto* choice = Rules().GetChoice(option);
		if (!choice) return refuse("not a feature option");
		int picks = 0;
		int level = 0;
		FamilyPicks(actor, choice->group, picks, level);
		const auto* feat = FeatOf(*choice);
		if (HasFeature(actor, *choice) && !(feat && feat->repeatable)) return refuse("already chosen");
		if (level < choice->level) return refuse("class level too low");
		if (!FeatAllowed(actor, *choice, reason)) return false;
		int known = 0;
		CountOptions(actor, choice->group, level, known, nullptr);
		if (known >= picks) return refuse("no choice left");
		return true;
	}

	bool ChooseFeature(Actor& actor, const ResRef& option)
	{
		if (!CanChooseFeature(actor, option)) return false;
		const auto* choice = Rules().GetChoice(option);
		if (choice->innate) {
			return actor.LearnSpell(option, LS_MEMO) == LSR_OK;
		}
		const bool had = actor.fxqueue.HasSource(option) != nullptr;
		const int before = OptionCount(actor, *choice);
		core->ApplySpell(option, &actor, &actor, 0);
		const bool taken = OptionCount(actor, *choice) > before || (!had && actor.fxqueue.HasSource(option));
		// the subclass's features of the levels the character already has
		if (taken) GrantFeatures(actor);
		// a Transmuter's Stone's form and benefit: with both, the stone is made
		if (taken) MakeStone(actor);
		return taken;
	}
}

}
