// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ClientPresenter.h"

#include "ie_stats.h"

#include "ActorMgr.h"
#include "CharAnimations.h"
#include "DialogHandler.h"
#include "DisplayMessage.h"
#include "Game.h"
#include "Interface.h"
#include "Map.h"
#include "PluginMgr.h"
#include "Projectile.h"
#include "ProjectileServer.h"
#include "ScriptEngine.h"
#include "ScriptedAnimation.h"
#include "Store.h"
#include "StoreMgr.h"
#include "TileMap.h"
#include "VEFObject.h"

#include "Audio/Playback.h"
#include "GUI/GameControl.h"
#include "GUI/TextArea.h"
#include "GameScript/GSUtils.h"
#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"
#include "Scriptable/Door.h"
#include "Streams/MemoryStream.h"
#include "Strings/StringConversion.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace GemRB {

using Valhalla::ActorFlag;
using Valhalla::ViewActor;
using Valhalla::ViewArea;

ClientPresenter::ClientPresenter()
{
	Scriptable::ReserveLocalIDs(LocalIDBase);
}

ClientPresenter::~ClientPresenter()
{
	// the game owns the mirror actors; the store is ours
	if (store && core && core->GetCurrentStore() == store.get()) core->PresentStore(nullptr);
	if (bag && core && core->GetPresentedRighthandStore() == bag.get()) core->PresentRighthandStore(nullptr);
}

Actor* ClientPresenter::Mirror(uint32_t id) const
{
	const auto it = mirrors.find(id);
	return it == mirrors.end() ? nullptr : it->second;
}

// the GUI's event handlers are its scripts (a client without them only draws)
static void RaiseGUIEvent(int flag)
{
	if (core->GetGUIScriptEngine()) core->SetEventFlag(flag);
}

static AnimRef Ref(const char (&ref)[2])
{
	return AnimRef(ref, strnlen(ref, 2));
}

// a colour stat holds the gradient of the body in its lowest byte and those of the weapon, the
// shield and the helmet in the next three (CharAnimations::SetupColors); the view carries the
// body's, which the creature loader also gives the gear (CREImporter), so the gear does not fall
// back to gradient 0
static ieDword AllParts(uint8_t gradient)
{
	ieDword value = gradient;
	value |= value << 8;
	value |= value << 16;
	return value;
}

Actor* ClientPresenter::Create(const ViewActor& record, Map& area) const
{
	Actor* actor = new Actor();
	actor->AssignGlobalID(record.id);
	// an empty inventory of the game's shape (the GUI asks for equipped slots)
	actor->inventory.SetSlotCount(core->GetInventorySize() + 1);
	// equipping effects are the server's (the modified stats come with the records and details):
	// entering the area must not apply them (Actor::SetMap), which would equip a fist the mirror
	// does not have ("Invalid item equipped" for every mirror) or, with one, recompute its stats
	// before it has its hit points and kill it
	actor->SetInternalFlag(IF_GOTAREA, BitOp::OR);
	actor->SetName(ieStrRef(record.name), 0);
	actor->BaseStats[IE_ARMOR_TYPE] = record.armourLevel;
	actor->Modified[IE_ARMOR_TYPE] = record.armourLevel;
	for (int i = 0; i < 7; ++i) {
		actor->BaseStats[IE_COLORS + i] = AllParts(record.colors[i]);
		actor->Modified[IE_COLORS + i] = AllParts(record.colors[i]);
	}
	actor->WeaponRef = Ref(record.weaponRef);
	actor->ShieldRef = Ref(record.offhandRef);
	actor->HelmetRef = Ref(record.helmetRef);
	actor->BaseStats[IE_ANIMATION_ID] = record.animation;
	actor->Modified[IE_ANIMATION_ID] = record.animation;
	actor->SetAnimationID(record.animation);
	actor->SetPos(Point(record.x, record.y));
	actor->SetOrientation(orient_t(record.orientation & 15), false);
	actor->SetStanceDirect(record.stance);
	area.AddActor(actor, true);
	return actor;
}

void ClientPresenter::Update(Actor& actor, const ViewActor& record) const
{
	if (actor.GetStance() != record.stance) actor.SetStanceDirect(record.stance);
	actor.SetStanceTicks(record.stanceTicks);
	actor.SetOrientation(orient_t(record.orientation & 15), false);
	actor.BaseStats[IE_HITPOINTS] = ieDword(record.hp);
	actor.Modified[IE_HITPOINTS] = ieDword(record.hp);
	actor.BaseStats[IE_MAXHITPOINTS] = ieDword(record.maxHp);
	actor.Modified[IE_MAXHITPOINTS] = ieDword(record.maxHp);
	actor.BaseStats[IE_STATE_ID] = record.state;
	actor.Modified[IE_STATE_ID] = record.state;
	actor.BaseStats[IE_EA] = record.ea;
	actor.Modified[IE_EA] = record.ea;
	actor.Modified[IE_TRANSLUCENT] = record.translucency;

	// appearance: a new animation, armour or equipment remakes the animations
	const AnimRef weapon = Ref(record.weaponRef);
	const AnimRef offhand = Ref(record.offhandRef);
	const AnimRef helmet = Ref(record.helmetRef);
	bool colors = false;
	for (int i = 0; i < 7; ++i) {
		const ieDword gradient = AllParts(record.colors[i]);
		colors = colors || actor.BaseStats[IE_COLORS + i] != gradient;
		actor.BaseStats[IE_COLORS + i] = gradient;
		actor.Modified[IE_COLORS + i] = gradient;
	}
	if (actor.BaseStats[IE_ANIMATION_ID] != record.animation || actor.BaseStats[IE_ARMOR_TYPE] != record.armourLevel) {
		actor.BaseStats[IE_ARMOR_TYPE] = record.armourLevel;
		actor.Modified[IE_ARMOR_TYPE] = record.armourLevel;
		actor.BaseStats[IE_ANIMATION_ID] = record.animation;
		actor.Modified[IE_ANIMATION_ID] = record.animation;
		actor.WeaponRef = weapon;
		actor.ShieldRef = offhand;
		actor.HelmetRef = helmet;
		actor.SetAnimationID(record.animation);
		return;
	}
	CharAnimations* anims = actor.GetAnims();
	if (!anims) return;
	if (actor.WeaponRef != weapon) {
		actor.WeaponRef = weapon;
		anims->SetWeaponRef(weapon);
	}
	if (actor.ShieldRef != offhand) {
		actor.ShieldRef = offhand;
		anims->SetOffhandRef(offhand);
	}
	if (actor.HelmetRef != helmet) {
		actor.HelmetRef = helmet;
		anims->SetHelmetRef(helmet);
	}
	if (colors) anims->SetColors(&actor.BaseStats[IE_COLORS]);
}

void ClientPresenter::Remove(Game& game, uint32_t id)
{
	const auto it = mirrors.find(id);
	if (it == mirrors.end()) return;
	Actor* actor = it->second;
	mirrors.erase(it);
	imported.erase(id);
	ForgetEffectsOf(id); // they go with the actor
	game.SelectActor(actor, false, SELECT_QUIET);
	const int slot = game.InParty(actor);
	if (slot >= 0) game.DelPC(unsigned(slot), false);
	if (Map* area = actor->GetCurrentArea()) area->RemoveActor(actor);
	delete actor;
}

Map* ClientPresenter::PrepareMap(Game& game, const std::string& name, bool camera)
{
	// the area as the data has it (the camera's becomes the game's current area)
	Map* area = game.GetMap(ResRef(name), camera);
	if (!area) {
		Log(ERROR, "Client", "Cannot load the server's area {}", name);
		return nullptr;
	}
	if (std::find(prepared.begin(), prepared.end(), area) != prepared.end()) return area;
	prepared.push_back(area);
	// its own actors are the server's business (they come in views)
	std::vector<Actor*> local;
	for (Actor* actor : area->GetAllActors()) {
		if (!actor->Persistent() && Mirror(actor->GetGlobalID()) != actor) local.push_back(actor);
	}
	for (Actor* actor : local) {
		area->RemoveActor(actor);
		delete actor;
	}
	return area;
}

void ClientPresenter::SyncParty(Game& game, const Valhalla::ViewData& view, const ClientWorld& world)
{
	// the local game's own party (what the GUI's new game made) gives way to the server's
	if (!localPartyGone) {
		localPartyGone = true;
		while (game.GetPartySize(false) > 0) {
			Actor* pc = game.GetPC(0, false);
			game.DelPC(0, false);
			if (Map* where = pc->GetCurrentArea()) where->RemoveActor(pc);
			delete pc;
		}
	}

	// party members in slot order; the seat's own are selected when they join
	std::vector<const ViewActor*> party;
	for (const ViewArea& area : view.areas) {
		for (const ViewActor& record : area.actors) {
			if (record.flags & uint8_t(ActorFlag::InParty)) party.push_back(&record);
		}
	}
	std::stable_sort(party.begin(), party.end(), [](const ViewActor* a, const ViewActor* b) { return a->partySlot < b->partySlot; });
	for (const ViewActor* record : party) {
		Actor* actor = Mirror(record->id);
		if (!actor || game.InParty(actor) >= 0 || Mirror(record->id) != actor) continue;
		game.JoinParty(actor, 0);
		if (const Valhalla::DetailBlob* blob = world.Detail(record->id)) {
			ImportMember(game, record->id, *blob);
			actor = Mirror(record->id);
		}
		if (!(record->flags & uint8_t(ActorFlag::Owned))) continue;
		// the camera starts on the seat's first own party member
		if (game.selected.empty()) {
			if (GameControl* gc = core->GetGameControl()) gc->MoveViewportTo(actor->Pos, true);
		}
		game.SelectActor(actor, true, SELECT_QUIET);
	}
}

bool ClientPresenter::ImportMember(Game& game, uint32_t id, const Valhalla::DetailBlob& blob)
{
	Actor* mirror = Mirror(id);
	if (!mirror || game.InParty(mirror) < 0 || !mirror->GetCurrentArea()) return false;
	const auto done = imported.find(id);
	if (done != imported.end() && done->second == blob.version) return true;

	// untrusted bytes: the detail decoder checks the frame, the CRE importer reads through a
	// bounded memory stream (reads past its end fail) and the result is checked again below
	Valhalla::ActorDetail detail;
	if (!Valhalla::DecodeActorDetail(blob.bytes, detail) || detail.chr.empty() || detail.modified.size() > MAX_STATS) return false;
	auto am = GetImporter<ActorMgr>(IE_CRE_CLASS_ID);
	if (!am) return false;
	void* buffer = malloc(detail.chr.size());
	if (!buffer) return false;
	memcpy(buffer, detail.chr.data(), detail.chr.size());
	if (!am->Open(new MemoryStream("detail", buffer, strpos_t(detail.chr.size())))) return false;
	Actor* fresh = am->GetActor(mirror->InParty);
	if (!fresh) return false;
	if (!fresh->GetAnims()) {
		// no animation for it here: keep the plain mirror
		delete fresh;
		return false;
	}

	fresh->AssignGlobalID(id);
	for (size_t i = 0; i < detail.modified.size(); ++i) {
		fresh->Modified[i] = detail.modified[i];
	}
	// the 5e reaction settings (GemRB.GetReactions5e reads them from the mirror)
	fresh->combat5e.metamagic = detail.metamagic;
	for (const auto& pool : detail.poolsUsed) {
		fresh->combat5e.poolsUsed[ResRef(pool.first)] = pool.second;
	}
	for (const auto& setting : detail.reactionSettings) {
		fresh->combat5e.reactionSettings[ResRef(setting.first)] = setting.second;
	}
	fresh->SetPos(mirror->Pos);
	fresh->SetOrientation(mirror->GetOrientation(), false);
	fresh->SetStanceDirect(mirror->GetStance());
	fresh->SetStanceTicks(mirror->GetStanceTicks());
	Map* where = mirror->GetCurrentArea();
	ForgetEffectsOf(id); // drawn on the old object: made again from the next view
	where->RemoveActor(mirror);
	where->AddActor(fresh, true);
	game.ReplacePC(mirror, fresh);
	mirrors[id] = fresh;
	imported[id] = blob.version;
	delete mirror;
	RaiseGUIEvent(EF_COMMANDS); // the open windows show the new sheet
	return true;
}

void ClientPresenter::ApplyDetails(const ClientWorld& world, Game& game, const std::vector<uint32_t>& subjects)
{
	for (uint32_t subject : subjects) {
		const Valhalla::DetailBlob* blob = world.Detail(subject);
		if (!blob) continue;
		if (blob->kind == uint8_t(Valhalla::DetailKind::PartyMember)) {
			ImportMember(game, subject, *blob);
		} else if (blob->kind == uint8_t(Valhalla::DetailKind::Container) && (subject & 0xFFFF0000) == Valhalla::ContainerSubjectBase) {
			ApplyContainer(*blob);
		} else if (blob->kind == uint8_t(Valhalla::DetailKind::Store) && (subject & 0xFFFF0000) == Valhalla::StoreSubjectBase) {
			ApplyStore(*blob);
		} else if (blob->kind == uint8_t(Valhalla::DetailKind::Store) && (subject & 0xFFFF0000) == Valhalla::BagSubjectBase) {
			ApplyBag(*blob);
		} else if (blob->kind == uint8_t(Valhalla::DetailKind::Game) && subject == 0) {
			Valhalla::GameDetail detail;
			if (!Valhalla::DecodeGameDetail(blob->bytes, detail)) continue;
			game.Reputation = ieDword(std::max(0, detail.reputation));
			game.WhichFormation = detail.formation <= 4 ? detail.formation : 0;
			std::vector<std::unique_ptr<GAMJournalEntry>> journal;
			journal.reserve(detail.journal.size());
			for (const Valhalla::JournalDetail& entry : detail.journal) {
				auto copy = std::make_unique<GAMJournalEntry>();
				copy->Text = ieStrRef(entry.strref);
				copy->GameTime = entry.gameTime;
				copy->Chapter = entry.chapter;
				copy->unknown09 = 0;
				copy->Section = entry.section;
				copy->Group = entry.group;
				journal.push_back(std::move(copy));
			}
			game.SetJournal(std::move(journal));
			game.SetPlayerNotes(std::map<ieDword, std::string>(detail.notes.begin(), detail.notes.end()));
			// the 5e reaction questions (GemRB.GetReactionPrompts5e: Reactions5e.py asks the seat
			// that commands the actor, the others see whom the game waits for)
			std::vector<ReactionPrompt5e> prompts;
			for (const auto& prompt : detail.reactionPrompts) {
				ReactionPrompt5e copy;
				copy.id = prompt.id;
				copy.actor = prompt.actor;
				copy.source = prompt.source;
				copy.tick = prompt.tick;
				copy.reaction = ResRef(prompt.reaction);
				prompts.push_back(copy);
			}
			game.reactionPrompts5e = std::move(prompts);
			// the 5e turn-based fight (GemRB.GetTurnBased5e: the initiative strip, End Turn)
			TurnBasedState5e tb;
			if (detail.turnBased.active) {
				tb.active = true;
				tb.suspended = detail.turnBased.suspended;
				tb.round = detail.turnBased.round;
				tb.roundBase = detail.turnBased.roundBase;
				tb.turnSerial = detail.turnBased.turnSerial;
				tb.turnStart = detail.turnBased.turnStart;
				tb.flags = detail.turnBased.flags;
				tb.moved = detail.turnBased.moved;
				tb.moveBudget = detail.turnBased.moveBudget;
				tb.current = detail.turnBased.current;
				for (const auto& c : detail.turnBased.order) {
					TurnCombatant5e copy;
					copy.id = c.id;
					copy.initiative = int16_t(c.initiative);
					copy.dex = c.dex;
					tb.order.push_back(copy);
				}
			}
			game.turnBased5e = std::move(tb);
		}
	}
}

void ClientPresenter::Apply(const ClientWorld& world, Game& game)
{
	if (!world.HasView() || world.Views() == appliedViews) return;
	appliedViews = world.Views();
	const Valhalla::ViewData& view = world.Latest();
	if (view.areas.empty()) return;
	const ViewArea& camera = view.areas[0]; // the seat's camera area, then the party's others

	if (!map || game.GetCurrentArea() != map || map->GetScriptRef() != ResRef(camera.name)) {
		map = PrepareMap(game, camera.name, true);
		if (!map) return;
	}

	// actors in every area: update the known (moving them between maps), make the new, drop the gone
	std::unordered_map<uint32_t, bool> seen;
	for (size_t a = 0; a < view.areas.size(); ++a) {
		const ViewArea& area = view.areas[a];
		Map* where = a == 0 ? map : PrepareMap(game, area.name, false);
		if (!where) continue;
		for (const ViewActor& record : area.actors) {
			if (!seen.emplace(record.id, true).second) continue; // listed twice: the first wins
			Actor* actor = Mirror(record.id);
			if (!actor) {
				actor = Create(record, *where);
				mirrors[record.id] = actor;
			} else if (actor->GetCurrentArea() != where) {
				if (Map* was = actor->GetCurrentArea()) was->RemoveActor(actor);
				where->AddActor(actor, true);
			}
			actor->SetPos(Point(record.x, record.y));
			Update(*actor, record);
		}
	}
	std::vector<uint32_t> gone;
	for (const auto& entry : mirrors) {
		if (!seen.count(entry.first)) gone.push_back(entry.first);
	}
	for (uint32_t id : gone) {
		Remove(game, id);
	}
	SyncParty(game, view, world);

	// what else the areas show: doors, containers, area animations, projectiles, visual effects
	for (auto& entry : projectiles) {
		entry.second.seen = false;
	}
	for (auto& entry : effects) {
		entry.second.seen = false;
	}
	for (size_t a = 0; a < view.areas.size(); ++a) {
		Map* where = a == 0 ? map : PrepareMap(game, view.areas[a].name, false);
		if (!where) continue;
		SyncDoors(*where, view.areas[a]);
		SyncContainers(*where, view, view.areas[a]);
		SyncAnimations(*where, view.areas[a]);
		SyncProjectiles(*where, view.areas[a]);
		SyncVisualEffects(*where, view.areas[a]);
	}
	for (auto it = projectiles.begin(); it != projectiles.end();) {
		if (it->second.seen) {
			++it;
			continue;
		}
		it->second.map->RemovePresentedProjectile(it->second.pro);
		it = projectiles.erase(it);
	}
	for (auto it = effects.begin(); it != effects.end();) {
		if (it->second.seen) {
			++it;
			continue;
		}
		if (it->second.areaCell) {
			it->second.map->RemoveVVCell(it->second.areaCell);
		} else if (Actor* owner = Mirror(it->second.owner)) {
			owner->RemoveVVCell(it->second.cell);
		}
		it = effects.erase(it);
	}
	map->QueueForPresentation(); // what the tick did on the server

	// what the party sees
	if ((view.sections & Valhalla::ViewSectionFog) && view.fog.width == unsigned(map->ExploredBitmap.GetSize().w) &&
	    view.fog.height == unsigned(map->ExploredBitmap.GetSize().h) && view.fog.explored.size() == size_t(map->ExploredBitmap.Bytes()) &&
	    view.fog.visible.size() == size_t(map->VisibleBitmap.Bytes())) {
		std::copy(view.fog.explored.begin(), view.fog.explored.end(), map->ExploredBitmap.begin());
		std::copy(view.fog.visible.begin(), view.fog.visible.end(), map->VisibleBitmap.begin());
	}

	game.SetPaused(view.flags & uint8_t(Valhalla::ViewFlag::Paused));
	game.GameTime = view.gameTime;
	// the party's gold (the inventory, the stores and the record screen show it)
	game.PartyGold = view.partyGold;
	SyncSeats(game, view);
}

void ClientPresenter::SyncSeats(Game& game, const Valhalla::ViewData& view) const
{
	// who commands whom (the server's assignment) and who is in the session: the portraits
	// show it, the host's party control changes it (fork/CLIENT.md §10a)
	std::map<ieDword, uint8_t> seats;
	for (const Valhalla::ViewPartyMember& pc : view.party) {
		if (pc.owner != Game::HostSeat && pc.owner < Game::MaxSeats) seats[pc.id] = pc.owner;
	}
	CommandQueue& queue = game.GetCommandQueue();
	// a server older than the seat mask: every seat it has
	const uint16_t active = view.activeSeats ? view.activeSeats : uint16_t((1u << std::min<unsigned>(view.seats, 16)) - 1);
	if (seats == game.GetSeatAssignments() && queue.sessionSeats == active && queue.sessionSeat == view.seat) return;
	const bool first = queue.sessionSeats == 0;
	std::vector<std::pair<Actor*, bool>> changed; // party members this seat gained or lost
	for (const Valhalla::ViewPartyMember& pc : view.party) {
		Actor* actor = Mirror(pc.id);
		if (!actor || game.InParty(actor) < 0) continue;
		const bool had = game.SeatOf(actor) == queue.sessionSeat;
		const bool has = pc.owner == view.seat;
		if (!first && had != has) changed.emplace_back(actor, has);
	}
	game.SetSeatAssignments(std::move(seats));
	queue.sessionSeats = active;
	queue.sessionSeat = view.seat;
	// what the seat now commands is selected, what it lost is not
	for (const auto& change : changed) {
		game.SelectActor(change.first, change.second, SELECT_QUIET);
	}
	core->SetEventFlag(EF_PORTRAIT);
}

void ClientPresenter::SyncDoors(Map& area, const ViewArea& record) const
{
	// doors open and close as the server's do (their sounds come as events); they take the
	// server's IDs, so commands made from them name the server's doors
	TileMap* tiles = area.GetTileMap();
	if (!tiles) return;
	for (const Valhalla::ViewDoor& door : record.doors) {
		Door* mirror = tiles->GetDoor(size_t(door.index));
		if (!mirror) continue;
		mirror->AssignGlobalID(door.id);
		if (bool(mirror->IsOpen()) == door.open) continue;
		mirror->ToggleTiles(door.open, false);
		mirror->UpdateDoor();
	}
}

void ClientPresenter::SyncAnimations(Map& area, const ViewArea& record) const
{
	// the area animations' states (scripts switch them on and off); frames advance by the clock
	auto iter = area.GetFirstAnimation();
	size_t i = 0;
	while (AreaAnimation* anim = area.GetNextAnimation(iter)) {
		if (i >= record.animations.size()) break;
		const uint32_t local = uint32_t(UnderType(anim->flags));
		anim->flags = AreaAnimation::Flags((local & ~0xFFFFu) | record.animations[i]);
		++i;
	}
}

void ClientPresenter::SyncProjectiles(Map& area, const ViewArea& record)
{
	std::unordered_map<std::string, int> alike;
	for (const Valhalla::ViewProjectile& pro : record.projectiles) {
		if (!PlainResRef(pro.name)) continue;
		std::string key = fmt::format("{}/{}/{}/{}", record.name, pro.name, pro.caster, pro.target);
		key += fmt::format("#{}", alike[key]++);
		const Point at(pro.x, pro.y);
		auto it = projectiles.find(key);
		if (it == projectiles.end()) {
			std::unique_ptr<Projectile> made = core->GetProjectileServer()->GetProjectileByName(ResRef(pro.name));
			if (!made) continue;
			ShownProjectile shown;
			shown.map = &area;
			shown.from = at;
			shown.pro = area.PresentProjectile(std::move(made));
			it = projectiles.emplace(key, shown).first;
		} else {
			it->second.from = it->second.to;
		}
		ShownProjectile& shown = it->second;
		shown.to = at;
		shown.seen = true;
		shown.last = pro;
		shown.state = pro.phase <= uint8_t(ProjectileState::EXPIRED) ? ProjectileState(pro.phase) : ProjectileState::EXPIRED;
		shown.pro->Present(&area, at, pro.z, Point(pro.destX, pro.destY), orient_t(pro.orientation & 15), shown.state, pro.travelTicks);
	}
}

void ClientPresenter::SyncVisualEffects(Map& area, const ViewArea& record)
{
	std::unordered_map<std::string, int> alike;
	for (const Valhalla::ViewVfx& vfx : record.vfx) {
		if (!PlainResRef(vfx.resource)) continue;
		Actor* owner = vfx.owner ? Mirror(vfx.owner) : nullptr;
		if (vfx.owner && (!owner || owner->GetCurrentArea() != &area)) continue;
		std::string key = fmt::format("{}/{}/{}", record.name, vfx.owner, vfx.resource);
		key += fmt::format("#{}", alike[key]++);
		auto it = effects.find(key);
		if (it == effects.end()) {
			ShownEffect shown;
			shown.map = &area;
			shown.owner = vfx.owner;
			if (vfx.flags & uint8_t(Valhalla::VfxFlag::Composite)) {
				if (owner) continue; // actors carry single cells
				std::unique_ptr<VEFObject> vef = gamedata->GetVEFObject(ResRef(vfx.resource), false);
				if (!vef) continue;
				vef->Pos = Point(vfx.x, vfx.y);
				shown.areaCell = vef.get();
				area.AddVVCell(std::move(vef));
			} else {
				std::unique_ptr<ScriptedAnimation> sca = gamedata->GetScriptedAnimation(ResRef(vfx.resource), false);
				if (!sca) continue;
				shown.cell = sca.get();
				if (owner) {
					owner->AddVVCell(std::move(sca));
				} else {
					sca->SetPos(Point(vfx.x, vfx.y));
					auto vef = std::make_unique<VEFObject>(std::move(sca));
					shown.areaCell = vef.get();
					area.AddVVCell(std::move(vef));
				}
			}
			it = effects.emplace(key, shown).first;
		}
		ShownEffect& shown = it->second;
		shown.seen = true;
		if (!shown.cell) continue; // a composite cell plays on its own
		// the cell's simulation clock (S2): the frame drawn follows from it
		shown.cell->Phase = vfx.phase <= P_RELEASE ? int(vfx.phase) : P_NOTINITED;
		shown.cell->phaseTicks = vfx.phaseTicks;
		shown.cell->delayTicks = vfx.delayTicks;
		shown.cell->ZOffset = vfx.z;
		if (!owner || (vfx.flags & uint8_t(Valhalla::VfxFlag::Static))) shown.cell->SetPos(Point(vfx.x, vfx.y));
	}
}

void ClientPresenter::ForgetEffectsOf(uint32_t owner)
{
	for (auto it = effects.begin(); it != effects.end();) {
		if (it->second.owner == owner && !it->second.areaCell) {
			it = effects.erase(it);
		} else {
			++it;
		}
	}
}

// a container's items as the server has them (untrusted names: plain resource names only)
static void FillContainer(Container& box, const std::vector<Valhalla::ContainerItemDetail>& items)
{
	for (int i = box.inventory.GetSlotCount() - 1; i >= 0; --i) {
		delete box.RemoveItem(unsigned(i), 0);
	}
	for (const Valhalla::ContainerItemDetail& item : items) {
		auto* copy = new CREItem();
		if (ClientPresenter::PlainResRef(item.resref)) copy->ItemResRef = ResRef(item.resref);
		copy->Expired = item.expired;
		for (size_t k = 0; k < 3; ++k) {
			copy->Usages[k] = item.usages[k];
		}
		copy->Flags = item.flags;
		box.AddItem(copy); // (refreshes a pile's ground icons)
	}
}

void ClientPresenter::SyncContainers(Map& map, const Valhalla::ViewData& view, const ViewArea& area)
{
	TileMap* tiles = map.GetTileMap();
	if (!tiles) return;
	// the server's containers by ID; on first sight by index (the same ARE, the same order),
	// piles made at runtime are added where the server has them
	std::vector<uint32_t> ids;
	ids.reserve(area.containers.size());
	for (const Valhalla::ViewContainer& record : area.containers) {
		ids.push_back(record.id);
		Container* box = map.GetContainerByGlobalID(record.id);
		if (!box) {
			Container* byIndex = tiles->GetContainer(size_t(record.index));
			// not yet one of the server's (a map loaded before the presenter has engine IDs)
			const auto serverID = [&area](const Container* c) {
				return std::any_of(area.containers.begin(), area.containers.end(), [c](const Valhalla::ViewContainer& r) {
					return r.id == c->GetGlobalID();
				});
			};
			if (byIndex && (byIndex->GetGlobalID() >= LocalIDBase || !serverID(byIndex)) && byIndex->containerType == record.type) box = byIndex;
		}
		if (!box && record.type == IE_CONTAINER_PILE) {
			box = map.AddContainer(ieVariable(fmt::format("heap_{}", record.id)), IE_CONTAINER_PILE, nullptr);
			const Point center(record.x, record.y);
			box->SetPos(center);
			const SearchmapPoint smPos { center };
			const Point upperLeft = smPos.ToNavmapOrigin();
			box->BBox = Region::RegionFromPoints(upperLeft, upperLeft + Point(SEARCHMAP_TILE_WIDTH, SEARCHMAP_TILE_HEIGHT));
		}
		if (!box) continue;
		box->AssignGlobalID(record.id);
		box->Flags = record.flags;
		if (record.type != IE_CONTAINER_PILE || record.id == shownContainer) continue;
		// a pile shows its first items on the ground: those the view lists
		std::string shown;
		std::vector<Valhalla::ContainerItemDetail> items;
		for (const std::string& name : record.groundItems) {
			shown += name + '/';
			if (name.empty() || items.size() >= record.items) continue;
			Valhalla::ContainerItemDetail item;
			item.resref = name;
			item.usages[0] = 1;
			items.push_back(item);
		}
		auto& was = pileShown[record.id];
		if (was.first == record.items && was.second == shown) continue;
		was = { record.items, shown };
		FillContainer(*box, items);
	}
	// piles the server no longer has (unless the view left records out)
	if (view.flags & uint8_t(Valhalla::ViewFlag::Truncated)) return;
	std::vector<Container*> gone;
	for (const auto& box : tiles->GetContainers()) {
		if (box->containerType != IE_CONTAINER_PILE || std::find(ids.begin(), ids.end(), box->GetGlobalID()) != ids.end()) continue;
		gone.push_back(box.get());
	}
	for (Container* box : gone) {
		if (box->GetGlobalID() == shownContainer) continue;
		pileShown.erase(box->GetGlobalID());
		FillContainer(*box, {});
		tiles->CleanupContainer(box);
	}
}

void ClientPresenter::ApplyContainer(const Valhalla::DetailBlob& blob)
{
	Valhalla::ContainerDetail detail;
	if (!Valhalla::DecodeContainerDetail(blob.bytes, detail)) return;
	if (!detail.container) {
		// closed on the server: Interface::HandleGUIBehaviour() closes the window
		if (shownContainer && core->GetCurrentContainer() && core->GetCurrentContainer()->GetGlobalID() == shownContainer) {
			core->PresentContainer(nullptr, false);
		}
		pileShown.erase(shownContainer); // the view's items again
		shownContainer = 0;
		return;
	}
	if (!map) return;
	Container* box = map->GetContainerByGlobalID(detail.container);
	if (!box && detail.index != 0xFFFF && map->GetScriptRef() == ResRef(detail.area) && map->GetTileMap()) {
		box = map->GetTileMap()->GetContainer(size_t(detail.index));
		if (box) box->AssignGlobalID(detail.container);
	}
	if (!box) return;
	FillContainer(*box, detail.items);
	box->Flags = detail.flags;
	const bool opening = shownContainer != detail.container;
	shownContainer = detail.container;
	// Interface::HandleGUIBehaviour() opens the window (a client without GUI scripts has none);
	// an open one refreshes
	if (core->GetGUIScriptEngine()) core->PresentContainer(box, true);
	if (!opening) RaiseGUIEvent(EF_COMMANDS);
}

std::unique_ptr<Store> ClientPresenter::DecodeStore(const Valhalla::DetailBlob& blob, bool& closed)
{
	closed = false;
	Valhalla::StoreDetail detail;
	if (!Valhalla::DecodeStoreDetail(blob.bytes, detail)) return nullptr;
	if (detail.name.empty() || !PlainResRef(detail.name)) {
		closed = true; // the store window closed itself (GemRB.LeaveStore)
		return nullptr;
	}
	// untrusted bytes, as the party sheets: a bounded stream, the importer's own checks
	auto sm = MakePluginHolder<StoreMgr>(IE_STO_CLASS_ID);
	if (!sm || detail.sto.empty()) return nullptr;
	void* buffer = malloc(detail.sto.size());
	if (!buffer) return nullptr;
	memcpy(buffer, detail.sto.data(), detail.sto.size());
	if (!sm->Open(new MemoryStream("store", buffer, strpos_t(detail.sto.size())))) return nullptr;
	std::unique_ptr<Store> fresh(sm->GetStore(new Store()));
	if (!fresh) return nullptr;
	fresh->Name = ResRef(detail.name);
	fresh->SetOwnerID(detail.owner);
	// the trade being prepared, as the server has it
	if (fresh->items.size() == detail.purchased.size()) {
		for (size_t i = 0; i < fresh->items.size(); ++i) {
			fresh->items[i]->PurchasedAmount = detail.purchased[i];
			if (detail.selected[i]) {
				fresh->items[i]->Flags |= IE_INV_ITEM_SELECTED;
			} else {
				fresh->items[i]->Flags &= ~IE_INV_ITEM_SELECTED;
			}
		}
	}
	// availability is simulation state: what the server's triggers allow, nothing evaluated here
	if (fresh->items.size() == detail.available.size()) {
		for (size_t i = fresh->items.size(); i-- > 0;) {
			if (detail.available[i]) continue;
			STOItem* item = fresh->items[i];
			fresh->RemoveItem(item);
			delete item;
		}
	}
	for (STOItem* item : fresh->items) {
		item->triggers = nullptr;
	}
	fresh->HasTriggers = false;
	return fresh;
}

void ClientPresenter::ApplyStore(const Valhalla::DetailBlob& blob)
{
	const auto release = [this]() {
		if (store && core->GetCurrentStore() == store.get()) core->PresentStore(nullptr);
		store.reset();
	};
	bool closed = false;
	std::unique_ptr<Store> fresh = DecodeStore(blob, closed);
	if (closed) {
		const bool wasOpen = store != nullptr;
		release();
		// the server closed it (a failed theft throws the thief out): the store window closes
		// too, if the player has not closed it already (GUISTORE.StoreClosedByServer)
		if (wasOpen) {
			if (auto gui = core->GetGUIScriptEngine()) gui->RunFunction("GUISTORE", "StoreClosedByServer", false);
		}
	}
	if (!fresh) return;
	const bool opening = !store || store->Name != fresh->Name;
	release();
	store = std::move(fresh);
	core->PresentStore(store.get());
	RaiseGUIEvent(opening ? EF_OPENSTORE : EF_COMMANDS);
}

void ClientPresenter::ApplyBag(const Valhalla::DetailBlob& blob)
{
	bool closed = false;
	std::unique_ptr<Store> fresh = DecodeStore(blob, closed);
	if (!fresh && !closed) return;
	if (bag && core->GetPresentedRighthandStore() == bag.get()) core->PresentRighthandStore(nullptr);
	bag = std::move(fresh);
	core->PresentRighthandStore(bag.get());
	RaiseGUIEvent(EF_COMMANDS);
}

bool ClientPresenter::PlainResRef(const std::string& name)
{
	if (name.empty() || name.size() > 8) return false;
	return std::all_of(name.begin(), name.end(), [](char c) {
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '#' || c == '!' || c == '$' || c == '@' || c == '-';
	});
}

static Color Unpack(uint32_t c)
{
	return Color(uint8_t(c), uint8_t(c >> 8), uint8_t(c >> 16), uint8_t(c >> 24));
}

void ClientPresenter::PresentEvents(const std::vector<Valhalla::EventData>& events)
{
	using Valhalla::EventType;
	for (const Valhalla::EventData& event : events) {
		switch (event.type) {
			case EventType::Sound:
			case EventType::Speech:
				{
					// names only: never a path into the client's files
					if (!PlainResRef(event.resource)) break;
					const Point where(event.x, event.y);
					const SFXChannel channel = event.type == EventType::Speech ? SFXChannel::Dialog : SFXChannel::Actions;
					if (event.spatial) {
						core->GetAudioPlayback().Play(event.resource, event.type == EventType::Speech ? AudioPreset::SpatialVoice : AudioPreset::Spatial, channel, where);
					} else {
						core->GetAudioPlayback().Play(event.resource, AudioPreset::ScreenAction, channel);
					}
					break;
				}
			case EventType::Text:
				if (displaymsg && !event.text.empty()) displaymsg->DisplayMarkupString(StringFromUtf8(event.text.c_str()));
				break;
			case EventType::AttackRoll:
				if (displaymsg && core->HasFeedback(FT_TOHIT) && !event.text.empty()) {
					displaymsg->DisplayMarkupString(StringFromUtf8(event.text.c_str()));
				}
				break;
			case EventType::OverheadText:
				if (Actor* actor = Mirror(event.speaker)) {
					actor->overHead.SetText(StringFromUtf8(event.text.c_str()), true, true, Unpack(event.color));
				}
				break;
			case EventType::CommandRejected:
				Log(WARNING, "Client", "The server refused a command: {}", event.text);
				break;
			case EventType::Permissions:
				// what the seats may do (the server's Game::SeatPermissions): the mirror's copy, which the GUI reads
				if (Game* mirror = core->GetGame()) {
					std::map<uint8_t, uint8_t> permissions;
					for (size_t seat = 1; seat < event.permissions.size(); ++seat) {
						permissions[uint8_t(seat)] = event.permissions[seat];
					}
					mirror->SetAllSeatPermissions(permissions);
					core->SetEventFlag(EF_PORTRAIT);
				}
				break;
			case EventType::SequencerOffer:
				// what the effect sets for GUIMG.OpenSequencerWindow on the server (P0 the party
				// slot, the spell cast on the actor), then the window; the answer is an
				// ApplyEffect command the server checks against its offer
				if (Actor* actor = Mirror(event.actor)) {
					if (!actor->InParty || !PlainResRef(event.resource)) break;
					auto& dict = core->GetDictionary();
					dict.Set("P0", actor->InParty);
					dict.Set("P1", event.level);
					dict.Set("P2", event.param2);
					actor->objects.LastSpellOnMe = ResolveSpellNumber(ResRef(event.resource));
					RaiseGUIEvent(EF_SEQUENCER);
				}
				break;
			case EventType::DialogOpen:
				OpenDialogue(event);
				break;
			case EventType::DialogState:
				ShowDialogueState(event);
				break;
			case EventType::DialogClose:
				CloseDialogue();
				break;
			default:
				break;
		}
	}
}

bool ClientPresenter::PresentTextScreen(const ClientWorld& world, Game& game)
{
	const ClientWorld::TextScreen& screen = world.LatestTextScreen();
	// the mirror's open text screen, which TextScreen.py's Done dismisses by its serial
	game.SetTextScreenState(screen.serial, screen.open);
	if (screen.count == textScreensShown) return false;
	textScreensShown = screen.count;
	// what the GUI's TextScreen.py reads (GemRB.GetGameString(STR_TEXTSCREEN), the CHAPTER
	// variable), from the server's untrusted event: a plain table name or none, the chapter
	game.TextScreen = PlainResRef(screen.resource) ? ResRef(screen.resource) : ResRef();
	game.locals[ieVariable("CHAPTER")] = screen.chapter;
	// the GUI starts it (Interface::HandleEvents) and unpauses when it closes (GemRB.GamePause:
	// a command to the server); without GUI scripts nothing is shown
	RaiseGUIEvent(EF_TEXTSCREEN);
	return true;
}

// the dialogue as DialogHandler presents it, without running it: the server runs it and says
// what it shows (fork/CLIENT.md §8)
static constexpr int DialogueViewportSpeed = 75; // DialogHandler's DIALOG_MOVE_SPEED

void ClientPresenter::OpenDialogue(const Valhalla::EventData& event)
{
	GameControl* gc = core->GetGameControl();
	if (!gc) return;
	if (gc->GetDialogueFlags() & DF_IN_DIALOG) return; // a linked dialogue: the next state follows
	core->ToggleViewsEnabled(false, "NOT_DLG");
	dialogueViewport = gc->Viewport().origin;
	if (const Actor* partner = Mirror(event.target)) gc->MoveViewportTo(partner->Pos, true, DialogueViewportSpeed);
	gc->SetDialogueFlags(DF_IN_DIALOG, BitOp::OR);
	// what Interface::ApplyDialogChoice() runs before the opening state
	if (auto gui = core->GetGUIScriptEngine()) gui->RunFunction("GUIWORLD", "DialogStarted", false);
}

void ClientPresenter::ShowDialogueState(const Valhalla::EventData& event)
{
	GameControl* gc = core->GetGameControl();
	if (!gc || !gc->dialoghandler) return;
	if (!(gc->GetDialogueFlags() & DF_IN_DIALOG)) OpenDialogue(event); // joined mid-dialogue
	// the GUI's choices (message window options, continue and end) name this state
	gc->dialoghandler->SetChoiceSerial(event.serial);

	if (TextArea* ta = core->GetMessageTextArea()) {
		if (const Actor* speaker = Mirror(event.speaker)) ta->SetSpeakerPicture(speaker->CopyPortrait(1));
		std::vector<SelectOption> options;
		options.reserve(event.choices.size());
		for (const auto& choice : event.choices) {
			options.emplace_back(choice.first, StringFromUtf8(choice.second.c_str()));
		}
		ta->SetSelectOptions(options, true);
		// a player choice is a command, as in DialogHandler::DialogChoose()
		ControlEventHandler handler = [](const Control* c) {
			core->SubmitDialogChoice(int(c->GetValue()), false);
		};
		ta->SetAction(std::move(handler), TextArea::Action::Select);
	}

	if (event.button && core->GetGUIScriptEngine()) {
		// Interface::HandleGUIBehaviour() opens the window; its button picks DialogOption
		core->GetDictionary().Set("DialogOption", event.buttonChoice);
		gc->SetDialogueFlags(event.button == 1 ? DF_OPENCONTINUEWINDOW : DF_OPENENDWINDOW, BitOp::OR);
	} else if (auto gui = core->GetGUIScriptEngine()) {
		gui->RunFunction("GUIWORLD", "NextDialogState", false);
	}
}

void ClientPresenter::CloseDialogue()
{
	GameControl* gc = core->GetGameControl();
	if (!gc || !(gc->GetDialogueFlags() & DF_IN_DIALOG)) return;
	// DialogHandler::EndDialog()'s presentation
	if (TextArea* ta = core->GetMessageTextArea()) {
		ta->SetSpeakerPicture(nullptr);
		ta->ClearSelectOptions();
		ta->ClearDialogStart();
	}
	core->ToggleViewsEnabled(true, "NOT_DLG");
	if (auto gui = core->GetGUIScriptEngine()) gui->RunFunction("GUIWORLD", "DialogEnded", false);
	if (Game* game = core->GetGame()) game->SetControlStatus(CS_DIALOG, BitOp::NAND);
	gc->SetDialogueFlags(0, BitOp::SET);
	gc->MoveViewportTo(dialogueViewport, false, DialogueViewportSpeed);
	RaiseGUIEvent(EF_PORTRAIT);
}

void ClientPresenter::Interpolate(const ClientWorld& world, float alpha)
{
	ClientWorld::Pose pose;
	for (const auto& entry : mirrors) {
		if (world.Interpolate(entry.first, alpha, pose)) entry.second->SetPos(Point(pose.x, pose.y));
	}
	// projectiles fly between their last two positions too (a new one starts where it is)
	alpha = std::min(1.0F, std::max(0.0F, alpha));
	for (auto& entry : projectiles) {
		ShownProjectile& shown = entry.second;
		const Point at(shown.from.x + int(float(shown.to.x - shown.from.x) * alpha), shown.from.y + int(float(shown.to.y - shown.from.y) * alpha));
		const Valhalla::ViewProjectile& last = shown.last;
		shown.pro->Present(shown.map, at, last.z, Point(last.destX, last.destY), orient_t(last.orientation & 15), shown.state, last.travelTicks);
	}
	if (map) map->QueueForPresentation(); // drawing order follows the interpolated positions
}

std::string ClientPresenter::Check(const ClientWorld& world, const Game& game) const
{
	if (!world.HasView()) return "no view";
	const Valhalla::ViewData& view = world.Latest();
	if (view.areas.empty()) return mirrors.empty() ? std::string() : "mirrors without an area";
	if (!map || map->GetScriptRef() != ResRef(view.areas[0].name)) return "not in the area " + view.areas[0].name;
	size_t actors = 0;
	size_t party = 0;
	size_t shownProjectiles = 0;
	for (const ViewArea& area : view.areas) {
		actors += area.actors.size();
		for (const ViewActor& record : area.actors) {
			const Actor* actor = Mirror(record.id);
			if (!actor) return fmt::format("actor {} has no mirror", record.id);
			const Map* where = actor->GetCurrentArea();
			if (!where || where->GetScriptRef() != ResRef(area.name)) return fmt::format("actor {} is not on the map {}", record.id, area.name);
			if (actor->Pos != Point(record.x, record.y)) {
				return fmt::format("actor {} at {} instead of {}.{}", record.id, actor->Pos, record.x, record.y);
			}
			if (actor->GetStance() != record.stance) return fmt::format("actor {} stance {} instead of {}", record.id, actor->GetStance(), record.stance);
			if (uint8_t(actor->GetOrientation()) != (record.orientation & 15)) return fmt::format("actor {} orientation", record.id);
			if (actor->GetStanceTicks() != record.stanceTicks) return fmt::format("actor {} stance clock", record.id);
			if (int32_t(actor->Modified[IE_HITPOINTS]) != record.hp) return fmt::format("actor {} hit points", record.id);
			if (actor->Modified[IE_STATE_ID] != record.state) return fmt::format("actor {} state", record.id);
			if (actor->BaseStats[IE_ANIMATION_ID] != record.animation) return fmt::format("actor {} animation", record.id);
			if (record.flags & uint8_t(ActorFlag::InParty)) {
				++party;
				if (game.InParty(actor) < 0) return fmt::format("actor {} is not in the party", record.id);
			}
		}
		const Map* where = game.GetMap(game.FindMap(ResRef(area.name)));
		if (!where) return "area " + area.name + " is not loaded";
		// doors and containers carry the server's IDs; area animations its states
		const TileMap* tiles = where->GetTileMap();
		for (const Valhalla::ViewDoor& door : area.doors) {
			const Door* mirror = tiles ? tiles->GetDoor(size_t(door.index)) : nullptr;
			if (!mirror || mirror->GetGlobalID() != door.id || bool(mirror->IsOpen()) != door.open) return fmt::format("door {}", door.index);
		}
		for (const Valhalla::ViewContainer& box : area.containers) {
			const Container* mirror = where->GetContainerByGlobalID(box.id);
			if (!mirror || mirror->containerType != box.type) return fmt::format("container {}", box.id);
		}
		auto iter = where->GetFirstAnimation();
		for (uint16_t flags : area.animations) {
			const AreaAnimation* anim = where->GetNextAnimation(iter);
			if (!anim || (uint32_t(UnderType(anim->flags)) & 0xFFFF) != flags) return "area animation flags in " + area.name;
		}
		for (const Valhalla::ViewProjectile& pro : area.projectiles) {
			if (PlainResRef(pro.name)) ++shownProjectiles;
		}
	}
	if (mirrors.size() != actors) return fmt::format("{} mirrors for {} actors", mirrors.size(), actors);
	if (game.GetPartySize(false) != int(party)) return fmt::format("party of {} instead of {}", game.GetPartySize(false), party);
	// (a projectile whose PRO this client lacks is not shown)
	if (projectiles.size() > shownProjectiles) return fmt::format("{} projectiles for {}", projectiles.size(), shownProjectiles);
	if (game.IsPaused() != bool(view.flags & uint8_t(Valhalla::ViewFlag::Paused))) return "pause";
	return std::string();
}

}
