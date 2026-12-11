// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The presenter (fork/CLIENT.md §6): turns the client world into the engine objects the
// renderer and the GUI already know. The game it fills is a mirror: an ordinary Game, Map and
// Actors that never run a simulation tick. Mirror actors carry the server's global IDs, so the
// commands the GUI makes from them name the server's objects; local objects number from
// LocalIDBase on. Everything drawn advances cosmetically from what the views say: position
// (interpolated), orientation, stance and its clock, hit points, state.

#ifndef CLIENT_CLIENTPRESENTER_H
#define CLIENT_CLIENTPRESENTER_H

#include "ClientWorld.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace GemRB {

class Actor;
class Game;
class Map;

class ClientPresenter {
public:
	/** Local objects' global IDs start here, above any the server hands out. */
	static constexpr uint32_t LocalIDBase = 0x40000000;

	ClientPresenter();
	~ClientPresenter();
	ClientPresenter(const ClientPresenter&) = delete;
	ClientPresenter& operator=(const ClientPresenter&) = delete;

	/**
	 * The world's latest view into game: the area, the actors (made, updated, removed), the
	 * party, doors, fog, pause and time. Positions are the latest; Interpolate() moves them.
	 */
	void Apply(const ClientWorld& world, Game& game);
	/**
	 * Completed details (ClientWorld::TakeChangedDetails()): a party member's CHR becomes its
	 * mirror (inventory, spellbook, effects, portraits: what the GUI reads), with the server's
	 * modified stats; the game's detail sets reputation, formation and journal. Details of
	 * actors that are not mirrored party members are kept by the world and applied when they join.
	 */
	void ApplyDetails(const ClientWorld& world, Game& game, const std::vector<uint32_t>& subjects);
	/**
	 * Events as the engine presents them: sounds and speech (only plain resource names are
	 * played), message window lines, overhead text on the mirror actors, refused commands as
	 * feedback. Dialogue events are not presented yet (fork/CLIENT.md, status).
	 */
	void PresentEvents(const std::vector<Valhalla::EventData>& events);
	/** A resource name a server may make the client open: 1 to 8 of [A-Za-z0-9_#!$@-]. */
	static bool PlainResRef(const std::string& name);
	/** Places the mirror actors at render fraction alpha between the last two views. */
	void Interpolate(const ClientWorld& world, float alpha);
	/** Empty if the mirror holds exactly the latest view's records (positions at alpha 1), else what differs. */
	std::string Check(const ClientWorld& world, const Game& game) const;

	size_t Mirrors() const noexcept { return mirrors.size(); }
	/** Party members made from their detail. */
	size_t Imported() const noexcept { return imported.size(); }
	Actor* Mirror(uint32_t id) const;

private:
	Actor* Create(const Valhalla::ViewActor& record, Map& map) const;
	void Update(Actor& actor, const Valhalla::ViewActor& record) const;
	void Remove(Game& game, uint32_t id);
	void EnterArea(Game& game, const std::string& name);
	void SyncParty(Game& game, const Valhalla::ViewArea& area, const ClientWorld& world);
	bool ImportMember(Game& game, uint32_t id, const Valhalla::DetailBlob& blob);

	std::unordered_map<uint32_t, Actor*> mirrors; // the game owns them; removed from maps and party before deletion
	std::unordered_map<uint32_t, uint32_t> imported; // detail version a mirror was made from
	Map* map = nullptr;
	bool localPartyGone = false;
	uint64_t appliedViews = 0;
};

}

#endif
