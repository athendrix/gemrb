// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ClientPresenter.h"

#include "ie_stats.h"

#include "ActorMgr.h"
#include "CharAnimations.h"
#include "DisplayMessage.h"
#include "Game.h"
#include "Interface.h"
#include "Map.h"
#include "PluginMgr.h"
#include "TileMap.h"

#include "Audio/Playback.h"
#include "GUI/GameControl.h"
#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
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

ClientPresenter::~ClientPresenter() = default; // the game owns the mirror actors

Actor* ClientPresenter::Mirror(uint32_t id) const
{
	const auto it = mirrors.find(id);
	return it == mirrors.end() ? nullptr : it->second;
}

static AnimRef Ref(const char (&ref)[2])
{
	return AnimRef(ref, strnlen(ref, 2));
}

Actor* ClientPresenter::Create(const ViewActor& record, Map& area) const
{
	Actor* actor = new Actor();
	actor->AssignGlobalID(record.id);
	// an empty inventory of the game's shape (the GUI asks for equipped slots)
	actor->inventory.SetSlotCount(core->GetInventorySize() + 1);
	actor->SetName(ieStrRef(record.name), 0);
	actor->BaseStats[IE_ARMOR_TYPE] = record.armourLevel;
	actor->Modified[IE_ARMOR_TYPE] = record.armourLevel;
	for (int i = 0; i < 7; ++i) {
		actor->BaseStats[IE_COLORS + i] = record.colors[i];
		actor->Modified[IE_COLORS + i] = record.colors[i];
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
		colors = colors || actor.BaseStats[IE_COLORS + i] != record.colors[i];
		actor.BaseStats[IE_COLORS + i] = record.colors[i];
		actor.Modified[IE_COLORS + i] = record.colors[i];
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
	game.SelectActor(actor, false, SELECT_QUIET);
	const int slot = game.InParty(actor);
	if (slot >= 0) game.DelPC(unsigned(slot), false);
	if (Map* area = actor->GetCurrentArea()) area->RemoveActor(actor);
	delete actor;
}

void ClientPresenter::EnterArea(Game& game, const std::string& name)
{
	// the previous area's mirrors go (the party's too: they are remade in the new area)
	std::vector<uint32_t> ids;
	ids.reserve(mirrors.size());
	for (const auto& entry : mirrors) {
		ids.push_back(entry.first);
	}
	for (uint32_t id : ids) {
		Remove(game, id);
	}

	// the area as the data has it; its own actors are the server's business (they come in views)
	map = game.GetMap(ResRef(name), true);
	if (!map) {
		Log(ERROR, "Client", "Cannot load the server's area {}", name);
		return;
	}
	std::vector<Actor*> local;
	for (Actor* actor : map->GetAllActors()) {
		if (!actor->Persistent()) local.push_back(actor);
	}
	for (Actor* actor : local) {
		map->RemoveActor(actor);
		delete actor;
	}
}

void ClientPresenter::SyncParty(Game& game, const ViewArea& area, const ClientWorld& world)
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
	for (const ViewActor& record : area.actors) {
		if (record.flags & uint8_t(ActorFlag::InParty)) party.push_back(&record);
	}
	std::stable_sort(party.begin(), party.end(), [](const ViewActor* a, const ViewActor* b) { return a->partySlot < b->partySlot; });
	for (const ViewActor* record : party) {
		Actor* actor = Mirror(record->id);
		if (!actor || game.InParty(actor) >= 0) continue;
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
	fresh->SetPos(mirror->Pos);
	fresh->SetOrientation(mirror->GetOrientation(), false);
	fresh->SetStanceDirect(mirror->GetStance());
	fresh->SetStanceTicks(mirror->GetStanceTicks());
	Map* where = mirror->GetCurrentArea();
	where->RemoveActor(mirror);
	where->AddActor(fresh, true);
	game.ReplacePC(mirror, fresh);
	mirrors[id] = fresh;
	imported[id] = blob.version;
	delete mirror;
	return true;
}

void ClientPresenter::ApplyDetails(const ClientWorld& world, Game& game, const std::vector<uint32_t>& subjects)
{
	for (uint32_t subject : subjects) {
		const Valhalla::DetailBlob* blob = world.Detail(subject);
		if (!blob) continue;
		if (blob->kind == uint8_t(Valhalla::DetailKind::PartyMember)) {
			ImportMember(game, subject, *blob);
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
		}
	}
}

void ClientPresenter::Apply(const ClientWorld& world, Game& game)
{
	if (!world.HasView() || world.Views() == appliedViews) return;
	appliedViews = world.Views();
	const Valhalla::ViewData& view = world.Latest();
	if (view.areas.empty()) return;
	const ViewArea& area = view.areas[0]; // the seat's camera area

	if (!map || game.GetCurrentArea() != map || map->GetScriptRef() != ResRef(area.name)) {
		EnterArea(game, area.name);
		if (!map) return;
	}

	// actors: update the known, make the new, drop the gone
	std::unordered_map<uint32_t, bool> seen;
	seen.reserve(area.actors.size());
	for (const ViewActor& record : area.actors) {
		seen[record.id] = true;
		Actor* actor = Mirror(record.id);
		if (!actor) {
			actor = Create(record, *map);
			mirrors[record.id] = actor;
		}
		actor->SetPos(Point(record.x, record.y));
		Update(*actor, record);
	}
	std::vector<uint32_t> gone;
	for (const auto& entry : mirrors) {
		if (!seen.count(entry.first)) gone.push_back(entry.first);
	}
	for (uint32_t id : gone) {
		Remove(game, id);
	}
	SyncParty(game, area, world);
	map->QueueForPresentation(); // what the tick did on the server

	// doors open and close as the server's do (their sounds come as events)
	if (TileMap* tiles = map->GetTileMap()) {
		for (const Valhalla::ViewDoor& record : area.doors) {
			Door* door = tiles->GetDoor(size_t(record.index));
			if (!door || bool(door->IsOpen()) == record.open) continue;
			door->ToggleTiles(record.open, false);
			door->UpdateDoor();
		}
	}

	// what the party sees
	if ((view.sections & Valhalla::ViewSectionFog) && view.fog.width == unsigned(map->ExploredBitmap.GetSize().w) &&
	    view.fog.height == unsigned(map->ExploredBitmap.GetSize().h) && view.fog.explored.size() == size_t(map->ExploredBitmap.Bytes()) &&
	    view.fog.visible.size() == size_t(map->VisibleBitmap.Bytes())) {
		std::copy(view.fog.explored.begin(), view.fog.explored.end(), map->ExploredBitmap.begin());
		std::copy(view.fog.visible.begin(), view.fog.visible.end(), map->VisibleBitmap.begin());
	}

	game.SetPaused(view.flags & uint8_t(Valhalla::ViewFlag::Paused));
	game.GameTime = view.gameTime;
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
			case EventType::OverheadText:
				if (Actor* actor = Mirror(event.speaker)) {
					actor->overHead.SetText(StringFromUtf8(event.text.c_str()), true, true, Unpack(event.color));
				}
				break;
			case EventType::CommandRejected:
				Log(WARNING, "Client", "The server refused a command: {}", event.text);
				break;
			default:
				break;
		}
	}
}

void ClientPresenter::Interpolate(const ClientWorld& world, float alpha)
{
	ClientWorld::Pose pose;
	for (const auto& entry : mirrors) {
		if (world.Interpolate(entry.first, alpha, pose)) entry.second->SetPos(Point(pose.x, pose.y));
	}
	if (map) map->QueueForPresentation(); // drawing order follows the interpolated positions
}

std::string ClientPresenter::Check(const ClientWorld& world, const Game& game) const
{
	if (!world.HasView()) return "no view";
	const Valhalla::ViewData& view = world.Latest();
	if (view.areas.empty()) return mirrors.empty() ? std::string() : "mirrors without an area";
	const ViewArea& area = view.areas[0];
	if (!map || map->GetScriptRef() != ResRef(area.name)) return "not in the area " + area.name;
	if (mirrors.size() != area.actors.size()) return fmt::format("{} mirrors for {} actors", mirrors.size(), area.actors.size());
	size_t party = 0;
	for (const ViewActor& record : area.actors) {
		const Actor* actor = Mirror(record.id);
		if (!actor) return fmt::format("actor {} has no mirror", record.id);
		if (actor->GetCurrentArea() != map) return fmt::format("actor {} is not on the map", record.id);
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
	if (game.GetPartySize(false) != int(party)) return fmt::format("party of {} instead of {}", game.GetPartySize(false), party);
	if (game.IsPaused() != bool(view.flags & uint8_t(Valhalla::ViewFlag::Paused))) return "pause";
	return std::string();
}

}
