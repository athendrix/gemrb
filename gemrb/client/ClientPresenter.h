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
#include "Projectile.h"
#include "Region.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace GemRB {

class Actor;
class Game;
class Map;
class Projectile;
class ScriptedAnimation;
class Store;
class VEFObject;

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
	/** The seats in the session and the party's assignment, from a view (what the portraits show). */
	void SyncSeats(Game& game, const Valhalla::ViewData& view) const;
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
	 * feedback. Dialogue events drive the GUI's dialogue: the message window lists the options
	 * the server evaluated, the continue and end buttons pick the state's button transition,
	 * and every pick is a DialogChoose command naming the server's serial.
	 */
	void PresentEvents(const std::vector<Valhalla::EventData>& events);
	/**
	 * A text screen the server started and this client has not shown yet: the GUI's own text
	 * screen (its chapter text and Done button) starts, whose closing unpauses the game with a
	 * command, as in single player. True if one was started.
	 */
	bool PresentTextScreen(const ClientWorld& world, Game& game);
	/** Text screens started on this client. */
	uint32_t TextScreensShown() const noexcept { return textScreensShown; }
	/** A resource name a server may make the client open: 1 to 8 of [A-Za-z0-9_#!$@-]. */
	static bool PlainResRef(const std::string& name);
	/** Places the mirror actors at render fraction alpha between the last two views. */
	void Interpolate(const ClientWorld& world, float alpha);
	/** Empty if the mirror holds exactly the latest view's records (positions at alpha 1), else what differs. */
	std::string Check(const ClientWorld& world, const Game& game) const;

	size_t Mirrors() const noexcept { return mirrors.size(); }
	/** Projectiles and visual effects shown now (all the view's areas). */
	size_t Projectiles() const noexcept { return projectiles.size(); }
	size_t VisualEffects() const noexcept { return effects.size(); }
	/** Party members made from their detail. */
	size_t Imported() const noexcept { return imported.size(); }
	Actor* Mirror(uint32_t id) const;
	/** The server's container this seat has open (0 none), the store it trades with (or nullptr). */
	uint32_t ShownContainer() const noexcept { return shownContainer; }
	const Store* ShownStore() const noexcept { return store.get(); }

private:
	Actor* Create(const Valhalla::ViewActor& record, Map& map) const;
	void Update(Actor& actor, const Valhalla::ViewActor& record) const;
	void Remove(Game& game, uint32_t id);
	Map* PrepareMap(Game& game, const std::string& name, bool camera);
	void SyncParty(Game& game, const Valhalla::ViewData& view, const ClientWorld& world);
	void SyncDoors(Map& area, const Valhalla::ViewArea& record) const;
	void SyncAnimations(Map& area, const Valhalla::ViewArea& record) const;
	void SyncProjectiles(Map& area, const Valhalla::ViewArea& record);
	void SyncVisualEffects(Map& area, const Valhalla::ViewArea& record);
	void ForgetEffectsOf(uint32_t owner);
	bool ImportMember(Game& game, uint32_t id, const Valhalla::DetailBlob& blob);
	void SyncContainers(Map& map, const Valhalla::ViewData& view, const Valhalla::ViewArea& area);
	void ApplyContainer(const Valhalla::DetailBlob& blob);
	void ApplyStore(const Valhalla::DetailBlob& blob);
	/** The seat's bag beside the store (Interface::PresentRighthandStore). */
	void ApplyBag(const Valhalla::DetailBlob& blob);
	/** A store detail as a Store of ours; closed when the detail says the store closed. */
	static std::unique_ptr<Store> DecodeStore(const Valhalla::DetailBlob& blob, bool& closed);
	void OpenDialogue(const Valhalla::EventData& event);
	void ShowDialogueState(const Valhalla::EventData& event);
	void CloseDialogue();

	std::unordered_map<uint32_t, Actor*> mirrors; // the game owns them; removed from maps and party before deletion
	std::unordered_map<uint32_t, uint32_t> imported; // detail version a mirror was made from
	Map* map = nullptr;
	bool localPartyGone = false;
	Point dialogueViewport; // where the camera was when the dialogue opened
	uint32_t shownContainer = 0; // the server's container this seat has open, 0 none
	std::unordered_map<uint32_t, std::pair<uint16_t, std::string>> pileShown; // pile ID → its view items
	std::unique_ptr<Store> store; // the store this seat trades with (Interface::PresentStore)
	std::unique_ptr<Store> bag; // this seat's bag beside it (Interface::PresentRighthandStore)
	std::vector<Map*> prepared; // maps whose own actors were dropped (they come in views)
	// projectiles and visual effects shown, keyed by what identifies them across views (area,
	// resource, owner or caster and target, and the n-th of those alike)
	struct ShownProjectile {
		Map* map = nullptr;
		Projectile* pro = nullptr;
		Point from;
		Point to;
		Valhalla::ViewProjectile last;
		ProjectileState state = ProjectileState::EXPIRED;
		bool seen = false;
	};
	std::unordered_map<std::string, ShownProjectile> projectiles;
	struct ShownEffect {
		Map* map = nullptr;
		uint32_t owner = 0; // actor ID, 0 for the area
		ScriptedAnimation* cell = nullptr; // an actor's
		VEFObject* areaCell = nullptr; // the area's
		bool seen = false;
	};
	std::unordered_map<std::string, ShownEffect> effects;
	uint64_t appliedViews = 0;
	uint32_t textScreensShown = 0;
};

}

#endif
