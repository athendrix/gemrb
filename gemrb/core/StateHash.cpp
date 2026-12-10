// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "StateHash.h"

#include "EffectQueue.h"
#include "Game.h"
#include "Inventory.h"
#include "Map.h"
#include "TileMap.h"

#include "GameScript/GameScript.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"
#include "Scriptable/Door.h"

#include <algorithm>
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

	void AddScriptable(StateHasher& h, const Scriptable& scr)
	{
		h.Add32(scr.Ticks);
		h.Add32(scr.AdjustedTicks);
		h.Add32(scr.ScriptTicks);
		h.Add32(scr.IdleTicks);
		h.Add64(scr.GetWait());
		h.Add32(scr.GetInternalFlag());
		AddAction(h, scr.GetCurrentAction().get());
		h.AddSigned(scr.CurrentActionState);
		h.Add32(scr.CurrentActionTarget);
		h.Add32(scr.CurrentActionTicks);
		const auto& queue = scr.GetActionQueue();
		h.Add64(queue.size());
		for (const auto& action : queue) {
			h.Add16(action ? action->actionID : 0xffff);
		}
		AddVariables(h, scr.locals);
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

	void AddActor(StateHasher& h, const Actor& actor)
	{
		h.Add32(actor.GetGlobalID());
		AddName(h, actor.GetScriptName());
		const Map* area = actor.GetCurrentArea();
		if (area) {
			AddName(h, area->GetScriptName());
		} else {
			h.Add32(0);
		}
		AddPoint(h, actor.Pos);
		AddPoint(h, actor.Destination);
		h.Add8(uint8_t(actor.GetOrientation()));
		h.Add8(actor.GetStance());
		h.Add8(uint8_t(actor.GetMovementState()));
		const Path& path = actor.GetPath();
		h.Add64(path.currentStep);
		h.Add64(path.Size());
		h.Add8(actor.InParty);
		for (const auto stat : actor.BaseStats) {
			h.Add32(stat);
		}
		for (const auto stat : actor.Modified) {
			h.Add32(stat);
		}
		h.Add64(actor.fxqueue.GetEffectsCount());
		auto fxIter = actor.fxqueue.GetFirstEffect();
		while (const Effect* fx = actor.fxqueue.GetNextEffect(fxIter)) {
			AddEffect(h, *fx);
		}
		AddInventory(h, actor.inventory);
		h.AddSigned(actor.inventory.GetEquipped());
		h.AddSigned(actor.inventory.GetEquippedHeader());
		AddScriptable(h, actor);
	}

	void AddMap(StateHasher& h, const Map& map, std::vector<StateHashSection>* sections, const std::string& mapName)
	{
		AddName(h, map.GetScriptName());
		AddScriptable(h, map);

		const TileMap* tiles = map.GetTileMap();
		if (tiles) {
			h.Add64(tiles->GetDoorCount());
			for (size_t i = 0; i < tiles->GetDoorCount(); ++i) {
				const Door* door = tiles->GetDoor(i);
				AddName(h, door->GetScriptName());
				h.Add32(door->Flags);
				h.AddSigned(door->IsOpen());
				h.Add16(door->Trapped);
				h.Add16(door->TrapDetected);
			}
			h.Add64(tiles->GetContainerCount());
			for (size_t i = 0; i < tiles->GetContainerCount(); ++i) {
				const Container* container = tiles->GetContainer(i);
				AddName(h, container->GetScriptName());
				h.Add32(container->Flags);
				h.Add16(container->Trapped);
				h.Add16(container->TrapDetected);
				AddInventory(h, container->inventory);
			}
		}

		const int actorCount = map.GetActorCount(true);
		h.AddSigned(actorCount);
		for (int i = 0; i < actorCount; ++i) {
			const Actor* actor = map.GetActor(i, true);
			if (!sections) {
				AddActor(h, *actor);
				continue;
			}
			StateHasher part;
			AddActor(part, *actor);
			h.Add64(part.Value());
			const auto& name = actor->GetScriptName();
			sections->push_back({ mapName + "/actor " + std::to_string(i) + " " + std::string(name.c_str(), name.length()), part.Value() });
		}
	}

}

uint64_t ComputeStateHash(const Game& game, std::vector<StateHashSection>* sections)
{
	StateHasher total;

	StateHasher h;
	h.Add32(game.GameTime);
	h.Add32(game.Ticks);
	for (const uint64_t word : game.GetSimRNG().GetState()) {
		h.Add64(word);
	}
	h.Add32(game.PartyGold);
	h.Add32(game.Reputation);
	h.Add32(game.CombatCounter);
	h.Add16(game.WhichFormation);
	AddName(h, game.CurrentArea);
	const int partySize = game.GetPartySize(false);
	h.AddSigned(partySize);
	for (int i = 0; i < partySize; ++i) {
		const Actor* pc = game.GetPC(size_t(i), false);
		AddName(h, pc->GetScriptName());
	}
	AddScriptable(h, game);
	AddVariables(h, game.kaputz);
	total.Add64(h.Value());
	if (sections) sections->push_back({ "game", h.Value() });

	const size_t mapCount = game.GetLoadedMapCount();
	total.Add64(mapCount);
	for (size_t i = 0; i < mapCount; ++i) {
		const Map* map = game.GetMap(unsigned(i));
		const auto& name = map->GetScriptName();
		const std::string mapName = "map " + std::string(name.c_str(), name.length());
		StateHasher m;
		AddMap(m, *map, sections, mapName);
		total.Add64(m.Value());
		if (sections) sections->push_back({ mapName, m.Value() });
	}

	return total.Value();
}

}
