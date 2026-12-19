// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "StateHash.h"

#include "EffectQueue.h"
#include "Game.h"
#include "GameData.h"
#include "GlobalTimer.h"
#include "Interface.h"
#include "Inventory.h"
#include "Map.h"
#include "Projectile.h"
#include "ScriptedAnimation.h"
#include "Spellbook.h"
#include "Store.h"
#include "TileMap.h"
#include "VEFObject.h"
#include "WorldMap.h"

#include "GameScript/GameScript.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"
#include "Scriptable/Door.h"
#include "Scriptable/InfoPoint.h"
#include "Scriptable/PCStatStruct.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace GemRB {

constexpr uint64_t StateHasher::OffsetBasis;
constexpr uint64_t StateHasher::Prime;

void StateHasher::AddBytes(const void* data, size_t length) noexcept
{
	const auto* bytes = static_cast<const uint8_t*>(data);
	for (size_t i = 0; i < length; ++i) {
		hash ^= bytes[i];
		hash *= Prime;
	}
}

void StateHasher::Add16(uint16_t value) noexcept
{
	Add8(uint8_t(value));
	Add8(uint8_t(value >> 8));
}

void StateHasher::Add32(uint32_t value) noexcept
{
	Add16(uint16_t(value));
	Add16(uint16_t(value >> 16));
}

void StateHasher::Add64(uint64_t value) noexcept
{
	Add32(uint32_t(value));
	Add32(uint32_t(value >> 32));
}

void StateHasher::AddString(const char* str, size_t length, bool lowercase) noexcept
{
	Add32(uint32_t(length));
	for (size_t i = 0; i < length; ++i) {
		char c = str[i];
		if (lowercase && c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
		Add8(uint8_t(c));
	}
}

namespace {

	template<typename STR>
	void AddName(StateHasher& h, const STR& name)
	{
		// the engine compares these names case-insensitively
		h.AddString(name.c_str(), name.length(), true);
	}

	void AddPoint(StateHasher& h, const Point& p)
	{
		h.AddSigned(p.x);
		h.AddSigned(p.y);
	}

	void AddFloat(StateHasher& h, float value)
	{
		uint32_t bits;
		std::memcpy(&bits, &value, sizeof(bits));
		h.Add32(bits);
	}

	std::string FoldedName(const ieVariable& name)
	{
		std::string folded(name.c_str(), name.length());
		for (char& c : folded) {
			if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
		}
		return folded;
	}

	// the maps are unordered and remember insertion order only for saving, so sort by name
	void AddVariables(StateHasher& h, const ieVarsMap& vars)
	{
		std::vector<std::pair<std::string, ieDword>> sorted;
		sorted.reserve(vars.size());
		for (const auto& entry : vars) {
			sorted.emplace_back(FoldedName(entry.first), entry.second);
		}
		std::sort(sorted.begin(), sorted.end());
		h.Add64(sorted.size());
		for (const auto& entry : sorted) {
			h.AddString(entry.first.c_str(), entry.first.size());
			h.Add32(entry.second);
		}
	}

	void AddAction(StateHasher& h, const Action* action)
	{
		if (!action) {
			h.Add8(0);
			return;
		}
		h.Add8(1);
		h.Add16(action->actionID);
		h.AddSigned(action->int0Parameter);
		h.AddSigned(action->int1Parameter);
		h.AddSigned(action->int2Parameter);
		AddPoint(h, action->pointParameter);
		AddName(h, action->string0Parameter);
		AddName(h, action->string1Parameter);
	}

	void AddStoredObjects(StateHasher& h, const StoredObjects& o)
	{
		h.Add32(o.LastAttacker);
		h.Add32(o.LastCommander);
		h.Add32(o.LastProtector);
		h.Add32(o.LastProtectee);
		h.Add32(o.LastHitter);
		h.Add32(o.LastHelp);
		h.Add32(o.LastTrigger);
		h.Add32(o.LastSeen);
		h.Add32(o.LastTalker);
		h.Add32(o.LastHeard);
		h.Add32(o.LastSummoner);
		h.Add32(o.LastFollowed);
		h.Add32(o.LastMarked);
		h.Add32(o.MyTarget);
		h.Add32(o.LastKilled);
		h.AddSigned(o.LastMarkedSpell);
		h.Add32(o.LastSpellTarget);
		AddPoint(h, o.LastTargetPos);
		h.Add32(o.LastTarget);
		h.Add32(o.LastTargetPersistent);
		h.Add32(o.LastSpellOnMe);
	}

	/**
	 * The runtime scripting state of a scriptable: what no IE save format stores. Global IDs
	 * are assigned at creation, so the ID and every stored object reference are here too.
	 */
	void AddScriptableRuntime(StateHasher& h, const Scriptable& scr)
	{
		h.Add32(scr.GetGlobalID());
		h.Add32(scr.Ticks);
		h.Add32(scr.AdjustedTicks);
		h.Add32(scr.ScriptTicks);
		h.Add32(scr.IdleTicks);
		h.Add32(scr.AuraCooldown);
		h.Add32(scr.TriggerCountdown);
		h.Add32(scr.UnselectableTimer);
		h.Add32(scr.UnselectableType);
		h.Add64(scr.GetWait());
		h.Add32(scr.GetInternalFlag());
		AddAction(h, scr.GetCurrentAction().get());
		h.AddSigned(scr.CurrentActionState);
		h.Add32(scr.CurrentActionTarget);
		h.Add8(scr.CurrentActionInterruptible);
		h.Add32(scr.CurrentActionTicks);
		const auto& queue = scr.GetActionQueue();
		h.Add64(queue.size());
		for (const auto& action : queue) {
			h.Add16(action ? action->actionID : 0xffff);
		}
		h.AddSigned(scr.SpellHeader);
		AddName(h, scr.SpellResRef);
		h.Add8(scr.InterruptCasting);
		// script timers: ID -> expiry game time; std::map, so already in ID order
		const auto& timers = scr.GetScriptTimers();
		h.Add64(timers.size());
		for (const auto& timer : timers) {
			h.Add32(timer.first);
			h.Add32(timer.second);
		}
		// pending triggers, in the order they were raised (the order scripts see them)
		const auto& triggers = scr.GetTriggers();
		h.Add64(triggers.size());
		for (const auto& trigger : triggers) {
			h.Add16(trigger.triggerID);
			h.Add32(trigger.param1);
			h.Add32(trigger.param2);
			h.Add32(trigger.flags);
		}
		AddStoredObjects(h, scr.objects);
	}

	void AddEffect(StateHasher& h, const Effect& fx)
	{
		h.Add32(fx.Opcode);
		h.Add32(fx.Target);
		h.Add32(fx.Power);
		h.Add32(fx.Parameter1);
		h.Add32(fx.Parameter2);
		h.Add32(fx.Parameter3);
		h.Add32(fx.Parameter4);
		h.Add16(fx.TimingMode);
		h.Add32(fx.Resistance);
		h.Add32(fx.Duration);
		h.Add16(fx.ProbabilityRangeMax);
		h.Add16(fx.ProbabilityRangeMin);
		AddName(h, fx.Resource);
		AddName(h, fx.Resource2);
		AddName(h, fx.Resource3);
		h.Add32(fx.DiceThrown);
		h.Add32(fx.DiceSides);
		h.Add32(fx.SavingThrowType);
		h.Add32(fx.SavingThrowBonus);
		h.Add16(fx.IsVariable);
		h.Add16(fx.IsSaveForHalfDamage);
		h.Add32(fx.PrimaryType);
		h.Add32(fx.SecondaryType);
		AddPoint(h, fx.Source);
		AddPoint(h, fx.Pos);
		h.Add32(fx.SourceType);
		AddName(h, fx.SourceRef);
		h.Add32(fx.SourceFlags);
		h.AddSigned(fx.InventorySlot);
		h.Add32(fx.CasterLevel);
		h.Add32(fx.FirstApply);
		h.Add32(fx.CasterID);
		h.Add32(fx.RandomValue);
	}

	void AddInventory(StateHasher& h, const Inventory& inv)
	{
		const int count = inv.GetSlotCount();
		h.AddSigned(count);
		for (int slot = 0; slot < count; ++slot) {
			const CREItem* item = inv.GetSlotItem(ieDword(slot));
			if (!item) {
				h.Add8(0);
				continue;
			}
			h.Add8(1);
			AddName(h, item->ItemResRef);
			h.Add16(item->Expired);
			for (const auto usage : item->Usages) {
				h.Add16(usage);
			}
			h.Add32(item->Flags);
		}
	}

	// per book type and level page: slot counts, known spells and memorised spells (with
	// their depletion flag), in the spellbook's own order
	void AddSpellbook(StateHasher& h, const Spellbook& book)
	{
		const int types = book.GetTypes();
		h.AddSigned(types);
		for (int type = 0; type < types; ++type) {
			const unsigned int pages = book.GetSpellLevelCount(type);
			h.Add32(pages);
			for (unsigned int page = 0; page < pages; ++page) {
				h.AddSigned(book.GetMemorizableSpellsCount(type, page, false));
				h.AddSigned(book.GetMemorizableSpellsCount(type, page, true));
				const unsigned int known = book.GetKnownSpellsCount(type, page);
				h.Add32(known);
				for (unsigned int i = 0; i < known; ++i) {
					const auto spell = book.GetKnownSpell(type, page, i);
					AddName(h, spell->SpellResRef);
					h.Add16(spell->Level);
					h.Add16(spell->Type);
				}
				const unsigned int memorised = book.GetMemorizedSpellsCount(type, page, false);
				h.Add32(memorised);
				for (unsigned int i = 0; i < memorised; ++i) {
					const CREMemorizedSpell* spell = book.GetMemorizedSpell(type, page, i);
					AddName(h, spell->SpellResRef);
					h.Add32(spell->Flags);
				}
			}
		}
	}

	// the rules side of PCStatsStruct; the portrait state icons and the sound set are presentation
	void AddPCStats(StateHasher& h, const PCStatsStruct* stats)
	{
		if (!stats) {
			h.Add8(0);
			return;
		}
		h.Add8(1);
		h.Add32(ieDword(stats->BestKilledName));
		h.Add32(stats->BestKilledXP);
		h.Add32(stats->AwayTime);
		h.Add32(stats->JoinDate);
		h.Add32(stats->unknown10);
		h.Add32(stats->KillsChapterXP);
		h.Add32(stats->KillsChapterCount);
		h.Add32(stats->KillsTotalXP);
		h.Add32(stats->KillsTotalCount);
		for (const auto& fav : stats->FavouriteSpells) {
			AddName(h, fav.first);
			h.Add16(fav.second);
		}
		for (const auto& fav : stats->FavouriteWeapons) {
			AddName(h, fav.first);
			h.Add16(fav.second);
		}
		for (const auto setting : stats->ExtraSettings) {
			h.Add32(setting);
		}
		for (const auto& spell : stats->QuickSpells) {
			AddName(h, spell);
		}
		for (const auto slot : stats->QuickWeaponSlots) {
			h.Add16(slot);
		}
		for (const auto header : stats->QuickWeaponHeaders) {
			h.Add16(header);
		}
		for (const auto slot : stats->QuickItemSlots) {
			h.Add16(slot);
		}
		for (const auto header : stats->QuickItemHeaders) {
			h.Add16(header);
		}
		for (const auto slot : stats->QSlots) {
			h.Add8(slot);
		}
		for (const auto type : stats->QuickSpellBookType) {
			h.Add8(type);
		}
		for (const auto interact : stats->Interact) {
			h.Add32(interact);
		}
		h.AddSigned(stats->Happiness);
	}

	void AddActorCore(StateHasher& h, const Actor& actor)
	{
		AddName(h, actor.GetScriptName());
		const Map* area = actor.GetCurrentArea();
		if (area) {
			AddName(h, area->GetScriptName());
		} else {
			h.Add32(0);
		}
		AddPoint(h, actor.Pos);
		h.Add8(uint8_t(actor.GetOrientation()));
		h.Add8(actor.InParty);
		AddName(h, actor.GetDialog());
		for (const auto stat : actor.BaseStats) {
			h.Add32(stat);
		}
		for (const auto stat : actor.Modified) {
			h.Add32(stat);
		}
		// 5e per-class levels, only when there are any (so other actors hash as before)
		if (!actor.classLevels5e.Empty()) {
			h.Add8(0xC5);
			for (const auto level : actor.classLevels5e.levels) {
				h.Add8(level);
			}
		}
		// 5e combat state, only when there is any (so other actors hash as before)
		if (!actor.combat5e.Empty()) {
			const ActorCombat5e& c = actor.combat5e;
			h.Add8(0xCB);
			h.Add32(c.bonusRound);
			h.Add32(c.reactionRound);
			h.Add32(c.slottedRound);
			h.Add32(c.disengageRound);
			h.Add32(c.attackRound);
			AddName(h, c.concentration);
			AddName(h, c.upcastSpell);
			h.Add8(c.upcastLevels);
			h.Add32(uint32_t(c.reactionSettings.size()));
			for (const auto& setting : c.reactionSettings) {
				AddName(h, setting.first);
				h.Add8(setting.second);
			}
			if (!c.FeaturesEmpty()) {
				h.Add8(0xCF);
				h.Add8(c.metamagic);
				h.Add32(uint32_t(c.poolsUsed.size()));
				for (const auto& pool : c.poolsUsed) {
					AddName(h, pool.first);
					h.Add8(pool.second);
				}
			}
		}
		h.Add64(actor.fxqueue.GetEffectsCount());
		auto fxIter = actor.fxqueue.GetFirstEffect();
		while (const Effect* fx = actor.fxqueue.GetNextEffect(fxIter)) {
			AddEffect(h, *fx);
		}
		AddInventory(h, actor.inventory);
		h.AddSigned(actor.inventory.GetEquipped());
		h.AddSigned(actor.inventory.GetEquippedHeader());
	}

	// a visual effect's simulation state: its timing (start delay, phase and the ticks it has
	// played, explicit duration, fade) and what rules toggle (active, owner, sequence flags)
	void AddScriptedAnimation(StateHasher& h, const ScriptedAnimation& sca)
	{
		AddName(h, sca.ResName);
		h.Add32(sca.SequenceFlags);
		h.Add8(uint8_t(sca.Orientation));
		h.AddSigned(sca.Phase);
		h.Add8(sca.justCreated);
		h.Add32(sca.Delay);
		h.Add32(sca.delayTicks);
		h.Add32(sca.phaseTicks);
		h.Add32(sca.Duration);
		h.Add8(sca.active);
		h.Add8(sca.effect_owned);
		h.Add8(sca.Tint.a);
		h.AddSigned(sca.Fade);
		if (sca.twin) {
			h.Add8(1);
			AddScriptedAnimation(h, *sca.twin);
		} else {
			h.Add8(0);
		}
	}

	void AddVEFObject(StateHasher& h, const VEFObject& vef)
	{
		AddName(h, vef.ResName);
		AddPoint(h, vef.Pos);
		const auto& entries = vef.GetEntries();
		h.Add64(entries.size());
		for (const auto& entry : entries) {
			AddName(h, entry.resourceName);
			h.Add32(entry.start);
			h.Add32(entry.length);
			AddPoint(h, entry.offset);
			h.AddSigned(int(entry.type));
			if (entry.sptr) {
				h.Add8(1);
				AddScriptedAnimation(h, *entry.sptr);
			} else if (entry.vptr) {
				h.Add8(2);
				AddVEFObject(h, *entry.vptr);
			} else {
				h.Add8(0); // not started yet
			}
		}
	}

	void AddActorRuntime(StateHasher& h, const Actor& actor)
	{
		AddPoint(h, actor.Destination);
		h.Add8(actor.GetStance());
		h.Add32(actor.GetStanceTicks());
		h.Add8(uint8_t(actor.GetMovementState()));
		// S4: the sub-pixel remainder of the walk, by its exact bits (floats are deterministic now)
		AddFloat(h, actor.GetStepFractionX());
		AddFloat(h, actor.GetStepFractionY());
		const Path& path = actor.GetPath();
		h.Add64(path.currentStep);
		h.Add64(path.Size());
		for (const auto roll : actor.GetLastSave().savingThrow) {
			h.Add8(roll);
		}
		// visual effects, in the actor's drawing order (by Y offset, then as added)
		h.Add64(actor.vfxQueue.size());
		for (const auto& vvc : actor.vfxQueue) {
			AddScriptedAnimation(h, *vvc);
		}
		AddScriptableRuntime(h, actor);
	}

	void AddHighlightable(StateHasher& h, const Highlightable& hl)
	{
		AddName(h, hl.GetScriptName());
		h.Add16(hl.Trapped);
		h.Add16(hl.TrapDetected);
		h.Add16(hl.TrapDetectionDiff);
		h.Add16(hl.TrapRemovalDiff);
		AddPoint(h, hl.TrapLaunch);
		AddName(h, hl.KeyResRef);
	}

	/** Builds a part hash, adds it to its parent and records it as a named section. */
	class Sections {
	public:
		explicit Sections(std::vector<StateHashSection>* out) noexcept
			: out(out) {}

		template<typename F>
		void Part(StateHasher& parent, const std::string& name, F&& fill)
		{
			StateHasher part;
			fill(part);
			parent.Add64(part.Value());
			if (out) out->push_back({ name, part.Value() });
		}

	private:
		std::vector<StateHashSection>* out;
	};

	void AddActor(StateHasher& h, const Actor& actor, Sections& sec, const std::string& name)
	{
		sec.Part(h, name + "/core", [&](StateHasher& p) { AddActorCore(p, actor); });
		sec.Part(h, name + "/spellbook", [&](StateHasher& p) { AddSpellbook(p, actor.spellbook); });
		sec.Part(h, name + "/pcstats", [&](StateHasher& p) { AddPCStats(p, actor.PCStats.get()); });
		sec.Part(h, name + "/vars", [&](StateHasher& p) { AddVariables(p, actor.locals); });
		sec.Part(h, name + "/runtime", [&](StateHasher& p) { AddActorRuntime(p, actor); });
	}

	void AddMapCore(StateHasher& h, const Map& map)
	{
		AddName(h, map.GetScriptName());
		h.Add32(map.AreaFlags);
		const TileMap* tiles = map.GetTileMap();
		if (!tiles) {
			h.Add8(0);
			return;
		}
		h.Add8(1);
		h.Add64(tiles->GetDoorCount());
		for (size_t i = 0; i < tiles->GetDoorCount(); ++i) {
			const Door* door = tiles->GetDoor(i);
			AddHighlightable(h, *door);
			h.Add32(door->Flags);
			h.AddSigned(door->IsOpen());
		}
		h.Add64(tiles->GetContainerCount());
		for (size_t i = 0; i < tiles->GetContainerCount(); ++i) {
			const Container* container = tiles->GetContainer(i);
			AddHighlightable(h, *container);
			h.Add32(container->Flags);
			AddInventory(h, container->inventory);
		}
		// trigger regions, traps and travel regions: what scripts and traps change
		h.Add64(tiles->GetInfoPointCount());
		for (size_t i = 0; i < tiles->GetInfoPointCount(); ++i) {
			const InfoPoint* ip = tiles->GetInfoPoint(i);
			AddHighlightable(h, *ip);
			h.Add16(uint16_t(ip->Type));
			h.Add32(ip->Flags);
			AddName(h, ip->Destination);
			AddName(h, ip->EntranceName);
		}
	}

	// the map's own scripting runtime, then that of its doors, containers and info points
	void AddMapRuntime(StateHasher& h, const Map& map)
	{
		AddScriptableRuntime(h, map);
		const TileMap* tiles = map.GetTileMap();
		if (!tiles) return;
		for (size_t i = 0; i < tiles->GetDoorCount(); ++i) {
			AddScriptableRuntime(h, *tiles->GetDoor(i));
		}
		for (size_t i = 0; i < tiles->GetContainerCount(); ++i) {
			AddScriptableRuntime(h, *tiles->GetContainer(i));
		}
		for (size_t i = 0; i < tiles->GetInfoPointCount(); ++i) {
			AddScriptableRuntime(h, *tiles->GetInfoPoint(i));
		}
	}

	void AddFog(StateHasher& h, const Map& map)
	{
		const Bitmap& explored = map.ExploredBitmap;
		const Size size = explored.GetSize();
		h.AddSigned(size.w);
		h.AddSigned(size.h);
		h.AddSigned(explored.Bytes());
		h.AddBytes(explored.data(), size_t(explored.Bytes()));
	}

	// identity, position, target and the travel clock (the path itself follows from these)
	void AddProjectiles(StateHasher& h, const Map& map)
	{
		proIterator iter;
		const size_t count = map.GetProjectileCount(iter);
		h.Add64(count);
		while (const Projectile* pro = map.GetNextProjectile(iter)) {
			++iter;
			AddName(h, pro->GetName());
			h.Add16(pro->GetType());
			h.Add32(pro->GetCaster());
			h.Add32(pro->GetTargetID());
			AddPoint(h, pro->GetPos());
			AddPoint(h, pro->GetDestination());
			h.Add32(pro->GetSimTicks());
			h.Add64(pro->GetStepStart());
		}
	}

	void AddMapVisualEffects(StateHasher& h, const Map& map)
	{
		const auto& cells = map.GetVVCCells();
		h.Add64(cells.size());
		for (const auto& cell : cells) {
			AddVEFObject(h, *cell);
		}
	}

	void AddMap(StateHasher& h, const Map& map, Sections& sec, const std::string& mapName)
	{
		sec.Part(h, mapName + "/core", [&](StateHasher& p) { AddMapCore(p, map); });
		sec.Part(h, mapName + "/vars", [&](StateHasher& p) { AddVariables(p, map.locals); });
		sec.Part(h, mapName + "/runtime", [&](StateHasher& p) { AddMapRuntime(p, map); });
		sec.Part(h, mapName + "/fog", [&](StateHasher& p) { AddFog(p, map); });
		sec.Part(h, mapName + "/projectiles", [&](StateHasher& p) { AddProjectiles(p, map); });
		sec.Part(h, mapName + "/vfx", [&](StateHasher& p) { AddMapVisualEffects(p, map); });

		const int actorCount = map.GetActorCount(true);
		h.AddSigned(actorCount);
		for (int i = 0; i < actorCount; ++i) {
			const Actor* actor = map.GetActor(i, true);
			const auto& name = actor->GetScriptName();
			const std::string actorName = mapName + "/actor " + std::to_string(i) + " " + std::string(name.c_str(), name.length());
			sec.Part(h, actorName, [&](StateHasher& p) { AddActor(p, *actor, sec, actorName); });
		}
	}

	void AddGameCore(StateHasher& h, const Game& game)
	{
		h.Add32(game.GameTime);
		h.Add32(game.RealTime);
		h.Add32(game.PartyGold);
		h.Add32(game.Reputation);
		h.Add32(game.CombatCounter);
		h.Add32(game.StateOverrideFlag);
		h.Add32(game.StateOverrideTime);
		h.Add32(game.BanterBlockFlag);
		h.Add32(game.BanterBlockTime);
		h.Add16(game.WhichFormation);
		h.Add16(game.WeatherBits);
		AddName(h, game.CurrentArea);
		// the campaign of campaign.2da (EET), only when there is one, so other games' hashes stay
		if (!game.CurrentCampaign.IsEmpty()) AddName(h, game.CurrentCampaign);
		const int partySize = game.GetPartySize(false);
		h.AddSigned(partySize);
		for (int i = 0; i < partySize; ++i) {
			const Actor* pc = game.GetPC(size_t(i), false);
			AddName(h, pc->GetScriptName());
		}
	}

	// what the game's own runtime adds to the scriptable runtime: pause, cutscene and rest
	// state, and the fade and shake counters that hold the scripts (kept by the Interface)
	void AddGameRuntime(StateHasher& h, const Game& game)
	{
		AddScriptableRuntime(h, game);
		h.Add8(game.IsPaused());
		h.Add8(game.InCutscene());
		h.Add8(game.IsRestingUntilHealed());
		// S3: the items the seats hold (queued commands are not state yet: they apply at
		// their tick)
		h.Add32(uint32_t(game.GetHeldItems().size()));
		for (const auto& held : game.GetHeldItems()) {
			h.Add8(held.first);
			h.AddString(held.second->ItemResRef.c_str(), held.second->ItemResRef.length(), true);
			h.Add16(held.second->Expired);
			for (ieWord usage : held.second->Usages) {
				h.Add16(usage);
			}
			h.Add32(held.second->Flags);
		}
		// the sequencers effects offered (only when there are any: older hashes stay valid)
		if (!game.GetSequencerOffers().empty()) {
			h.Add32(uint32_t(game.GetSequencerOffers().size()));
			for (const auto& offer : game.GetSequencerOffers()) {
				h.Add32(offer.first);
				AddName(h, offer.second.source);
				h.Add32(offer.second.level);
				h.Add32(offer.second.param2);
			}
		}
		// the bags of holding seats have open as stores (likewise only when there are any)
		if (!game.GetOpenBags().empty()) {
			h.Add8(0xBA);
			h.Add32(uint32_t(game.GetOpenBags().size()));
			for (const auto& bag : game.GetOpenBags()) {
				h.Add8(bag.first);
				h.Add32(bag.second.owner);
				AddName(h, bag.second.store);
				h.Add8(bag.second.inventory ? 1 : 0);
			}
		}
		if (!core) {
			h.Add8(0);
			return;
		}
		h.Add8(1);
		const GlobalTimer::SimState timer = core->timer.GetSimState();
		h.Add64(timer.lastFadeDuration);
		h.Add64(timer.fadeToCounter);
		h.Add64(timer.fadeToMax);
		h.Add64(timer.fadeOutFallback);
		h.Add64(timer.fadeFromCounter);
		h.Add64(timer.fadeFromMax);
		h.Add16(timer.fadeToFactor);
		h.Add16(timer.fadeFromFactor);
		h.AddSigned(timer.shakeCounter);
		AddPoint(h, timer.shakeVec);
	}

	void AddRuleOptions(StateHasher& h, const Game::RuleOptions& o)
	{
		h.Add32(o.difficultyLevel);
		h.Add8(o.nightmareMode);
		h.Add8(o.storyMode);
		h.Add32(o.healPartyOnRest);
		h.Add8(o.suppressExtraDifficultyDamage);
		h.Add8(o.preferSneakAttack);
		h.Add8(o.critHitShake);
		h.Add8(o.gore);
		h.Add32(o.detailLevel);
		h.Add32(o.boredTimeout);
		h.Add8(o.weather);
	}

	void AddJournal(StateHasher& h, const Game& game)
	{
		const unsigned int count = game.GetJournalCount();
		h.Add32(count);
		for (unsigned int i = 0; i < count; ++i) {
			const GAMJournalEntry* entry = game.GetJournalEntry(i);
			h.Add32(ieDword(entry->Text));
			h.Add32(entry->GameTime);
			h.Add8(entry->Chapter);
			h.Add8(entry->unknown09);
			h.Add8(entry->Section);
			h.Add8(entry->Group);
		}
		// the open text screen (only while one is open: older hashes stay valid)
		if (game.OpenTextScreen()) {
			h.Add32(0x54585343); // "TXSC"
			h.Add32(game.OpenTextScreen());
		}
		// the player's own notes (only when there are any: older hashes stay valid)
		if (!game.GetPlayerNotes().empty()) {
			h.Add32(uint32_t(game.GetPlayerNotes().size()));
			for (const auto& note : game.GetPlayerNotes()) {
				h.Add32(note.first);
				h.AddString(note.second.c_str(), note.second.size(), false);
			}
		}
	}

	// the area entries of every world map: which areas exist and their status (visited,
	// reachable, visible, ...)
	void AddWorldMaps(StateHasher& h)
	{
		const WorldMapArray* maps = core ? core->GetWorldMapArray() : nullptr;
		if (!maps) {
			h.Add8(0);
			return;
		}
		h.Add8(1);
		h.Add64(maps->GetMapCount());
		for (size_t m = 0; m < maps->GetMapCount(); ++m) {
			const WorldMap* map = maps->GetWorldMap(m);
			const int entries = map->GetEntryCount();
			h.AddSigned(entries);
			for (int i = 0; i < entries; ++i) {
				const WMPAreaEntry* entry = map->GetEntry(unsigned(i));
				AddName(h, entry->AreaName);
				h.Add32(entry->GetAreaStatus());
			}
			h.AddSigned(map->GetLinkCount());
		}
	}

	// the stores in memory, by name (the store table is unordered). A store saved to the cache
	// (every save does that) is no longer in memory and drops out of this part.
	void AddStores(StateHasher& h)
	{
		std::vector<const Store*> stores;
		if (gamedata) stores = gamedata->GetLoadedStores();
		std::sort(stores.begin(), stores.end(), [](const Store* a, const Store* b) {
			return FoldedName(a->Name) < FoldedName(b->Name);
		});
		h.Add64(stores.size());
		for (const Store* store : stores) {
			AddName(h, store->Name);
			h.Add32(uint32_t(store->Flags));
			h.Add32(store->SellMarkup);
			h.Add32(store->BuyMarkup);
			h.Add32(store->DepreciationRate);
			h.Add16(store->StealFailureChance);
			h.Add16(store->Capacity);
			h.Add32(store->Lore);
			h.Add32(store->IDPrice);
			h.Add32(store->AvailableRooms);
			h.Add64(store->items.size());
			for (const STOItem* item : store->items) {
				AddName(h, item->ItemResRef);
				h.Add16(item->PurchasedAmount);
				for (const auto usage : item->Usages) {
					h.Add16(usage);
				}
				h.Add32(item->Flags);
				h.Add32(item->AmountInStock);
				h.AddSigned(item->InfiniteSupply);
			}
			h.Add64(store->purchased_categories.size());
			for (const auto category : store->purchased_categories) {
				h.Add32(category);
			}
		}
	}
}

uint64_t ComputeStateHash(const Game& game, std::vector<StateHashSection>* sections)
{
	StateHasher total;
	Sections sec(sections);

	sec.Part(total, "game", [&](StateHasher& g) {
		sec.Part(g, "game/core", [&](StateHasher& p) { AddGameCore(p, game); });
		sec.Part(g, "game/rng", [&](StateHasher& p) {
			for (const uint64_t word : game.GetSimRNG().GetState()) {
				p.Add64(word);
			}
		});
		sec.Part(g, "game/vars", [&](StateHasher& p) {
			AddVariables(p, game.locals);
			AddVariables(p, game.kaputz);
		});
		sec.Part(g, "game/options", [&](StateHasher& p) { AddRuleOptions(p, game.ruleOptions); });
		sec.Part(g, "game/runtime", [&](StateHasher& p) { AddGameRuntime(p, game); });
		sec.Part(g, "game/journal", [&](StateHasher& p) { AddJournal(p, game); });
		sec.Part(g, "game/worldmap", [&](StateHasher& p) { AddWorldMaps(p); });
		sec.Part(g, "game/stores", [&](StateHasher& p) { AddStores(p); });
		// the 5e host options and open reaction questions (only in games with 5erules.2da: others hash as before)
		if (game.rules5e.loaded || !game.reactionPrompts5e.empty()) {
			sec.Part(g, "game/5e", [&](StateHasher& p) {
				for (const std::string& name : FifthEditionRules::HostOptions::Names()) {
					int value = 0;
					game.options5e.Get(name, value);
					// options added later count only when set (older hashes stay valid)
					if (name == "TURN_TIMEOUT" && !value) continue;
					p.AddSigned(value);
				}
				p.Add32(game.nextReactionPrompt5e);
				p.Add32(uint32_t(game.reactionPrompts5e.size()));
				for (const ReactionPrompt5e& prompt : game.reactionPrompts5e) {
					p.Add32(prompt.id);
					p.Add32(prompt.actor);
					AddName(p, prompt.reaction);
					p.Add32(prompt.source);
					p.Add32(prompt.tick);
				}
			});
		}
		// a 5e turn-based fight (only while one is on: real-time games hash as before)
		if (game.turnBased5e.active) {
			sec.Part(g, "game/turnbased", [&](StateHasher& p) {
				const TurnBasedState5e& tb = game.turnBased5e;
				p.Add8(tb.suspended);
				for (uint32_t value : { tb.round, tb.roundBase, tb.current, tb.turnSerial, tb.turnStart, tb.turnTicks, tb.idleTicks,
							tb.moved, tb.moveBudget, uint32_t(tb.flags), tb.worldTicks, tb.actionClock }) {
					p.Add32(value);
				}
				p.Add32(uint32_t(tb.order.size()));
				for (const TurnCombatant5e& c : tb.order) {
					p.Add32(c.id);
					p.AddSigned(c.initiative);
					p.Add8(c.dex);
				}
			});
		}
		// which seat commands which party member (only when any is not the host's: single
		// player and older hashes stay valid)
		if (!game.GetSeatAssignments().empty()) {
			sec.Part(g, "game/seats", [&](StateHasher& p) {
				p.Add32(uint32_t(game.GetSeatAssignments().size()));
				for (const auto& entry : game.GetSeatAssignments()) {
					p.Add32(entry.first);
					p.Add8(entry.second);
				}
			});
		}
		// what the seats may do (only when the host changed a seat's defaults: older hashes stay valid)
		if (!game.GetSeatPermissions().empty()) {
			sec.Part(g, "game/permissions", [&](StateHasher& p) {
				p.Add32(uint32_t(game.GetSeatPermissions().size()));
				for (const auto& entry : game.GetSeatPermissions()) {
					p.Add8(entry.first);
					p.Add8(entry.second);
				}
			});
		}
	});

	const size_t mapCount = game.GetLoadedMapCount();
	total.Add64(mapCount);
	for (size_t i = 0; i < mapCount; ++i) {
		const Map* map = game.GetMap(unsigned(i));
		const auto& name = map->GetScriptName();
		const std::string mapName = "map " + std::string(name.c_str(), name.length());
		sec.Part(total, mapName, [&](StateHasher& m) { AddMap(m, *map, sec, mapName); });
	}

	return total.Value();
}

}
