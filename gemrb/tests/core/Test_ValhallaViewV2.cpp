// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// View version 2 and the detail channel (fork/CLIENT.md §4, §5): views mirror the game with the
// documented quantisation and visibility, version 1 stays available, deltas rebuild views
// exactly, details arrive complete and only when they change, and all of it decodes safely
// whatever bytes arrive.

#include "ie_stats.h"

#include "LiveGameFixture.h"
#include "ValhallaSeats.h"

#include "../../core/ActorMgr.h"
#include "../../core/Combat5e.h"
#include "../../core/Command.h"
#include "../../core/Determinism.h"
#include "../../core/Game.h"
#include "../../core/Map.h"
#include "../../core/PluginMgr.h"
#include "../../core/Scriptable/Actor.h"
#include "../../core/Streams/MemoryStream.h"
#include "../../sim/GoldenScenarios.h"
#include "../../sim/ValhallaServer.h"

#include <cstdlib>
#include <cstring>
#include <gtest/gtest.h>
#include <map>
#include <random>
#include <vector>

// GCC 12 and 13 at -O2 see a copied Command's one-element actors vector as copied out of
// bounds (a false -Warray-bounds in libstdc++'s inlined memmove, GCC bug 107852)
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12 && __GNUC__ <= 13
	#pragma GCC diagnostic ignored "-Warray-bounds"
#endif

namespace GemRB {

using Valhalla::Server;
using Valhalla::ServerConfig;

class ValhallaViewV2Test : public LiveGameTest {
public:
	static void SetUpTestSuite()
	{
		LiveGameTest::SetUpTestSuite();
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
	}

	static void TearDownTestSuite()
	{
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		LiveGameTest::TearDownTestSuite();
	}

protected:
	static ServerConfig Config()
	{
		ServerConfig config;
		config.seats = 2;
		config.hostTicksPerSimTick = 1;
		config.autoUnpause = true;
		return config;
	}

	static void Start(Server& server, const ServerConfig& config)
	{
		std::string error;
		ASSERT_TRUE(server.Start(config, &error)) << error;
		HandOutParty(server);
	}

	static ieDword PC(const Server& server, size_t slot)
	{
		const Actor* pc = server.GetGame()->GetPC(slot, false);
		return pc ? pc->GetGlobalID() : 0;
	}

	static ieDword Rabbit(const Server& server)
	{
		for (const Actor* actor : server.GetGame()->GetCurrentArea()->GetAllActors()) {
			if (!actor->InParty) return actor->GetGlobalID();
		}
		return 0;
	}

	static void Send(Server& server, uint8_t seat, const std::vector<Command>& cmds)
	{
		const std::vector<uint8_t> bytes = SerializeCommands(cmds);
		server.Submit(seat, bytes.data(), bytes.size());
	}

	static Valhalla::ViewData Decode(const std::vector<uint8_t>& bytes)
	{
		Valhalla::ViewData view;
		EXPECT_TRUE(Valhalla::DecodeView(bytes.data(), bytes.size(), view));
		return view;
	}

	/** The completed details of the last tick's events (as every seat sees them). */
	static std::vector<Valhalla::DetailBlob> Details(const Server& server, Valhalla::DetailAssembler& assembler)
	{
		std::vector<Valhalla::DetailBlob> out;
		for (const Valhalla::OutEvent& event : server.Events()) {
			Valhalla::EventData decoded;
			EXPECT_TRUE(Valhalla::DecodeEvent(event.bytes.data(), event.bytes.size(), decoded));
			EXPECT_LE(event.bytes.size(), Valhalla::MaxEventSize);
			if (decoded.type != Valhalla::EventType::Detail) continue;
			EXPECT_EQ(event.seat, -1);
			Valhalla::DetailBlob blob;
			if (assembler.Add(decoded, blob)) out.push_back(std::move(blob));
		}
		return out;
	}

	/** The combat scenario's commands, so views have movement, swings and damage in them. */
	static void Scenario(Server& server, unsigned int tick, ieDword rabbit)
	{
		if (tick == 2) Send(server, 0, { Command::Action(PC(server, 0), "NIDSpecial3()", 0, rabbit) });
		if (tick == 3) Send(server, 1, { Command::Action(PC(server, 1), "MoveToPoint([700.800])") });
		if (tick == 40) Send(server, 1, { Command::Action(PC(server, 1), "NIDSpecial3()", 0, rabbit) });
	}
};

TEST_F(ValhallaViewV2Test, MirrorsTheGameWithQuantisationAndVisibility)
{
	Server server;
	Start(server, Config());
	GoldenScenarios::CombatSetup(server.GetGame());
	const ieDword rabbit = Rabbit(server);
	for (unsigned int tick = 1; tick <= 60; ++tick) {
		Scenario(server, tick, rabbit);
		server.HostTick();

		const Valhalla::ViewData view = Decode(server.View(0));
		ASSERT_EQ(view.version, Valhalla::ViewVersion2);
		const Game* game = server.GetGame();
		EXPECT_EQ(view.tick, game->RealTime);
		EXPECT_EQ(view.hash, server.StateHash());
		EXPECT_EQ(view.reputation, int16_t(game->Reputation));
		ASSERT_FALSE(view.areas.empty());
		const Map* map = game->GetPC(0, false)->GetCurrentArea();
		ASSERT_EQ(view.areas[0].name, map->GetScriptRef().c_str());

		// actors: the ones the party sees, in the map's order, every field as documented
		size_t next = 0;
		for (const Actor* actor : map->GetAllActors()) {
			const bool seen = actor->InParty || (map->IsExplored(actor->Pos) && map->IsActorSeen(actor));
			if (!seen) continue;
			ASSERT_LT(next, view.areas[0].actors.size());
			const Valhalla::ViewActor& a = view.areas[0].actors[next++];
			EXPECT_EQ(a.id, actor->GetGlobalID());
			EXPECT_EQ(a.x, actor->Pos.x);
			EXPECT_EQ(a.y, actor->Pos.y);
			EXPECT_EQ(a.orientation, uint8_t(actor->GetOrientation()));
			EXPECT_EQ(a.stance, actor->GetStance());
			EXPECT_EQ(a.animation, uint16_t(actor->GetStat(IE_ANIMATION_ID)));
			EXPECT_EQ(a.hp, int32_t(actor->GetStat(IE_HITPOINTS)));
			EXPECT_EQ(a.maxHp, int32_t(actor->GetStat(IE_MAXHITPOINTS)));
			EXPECT_EQ(a.state, actor->GetStat(IE_STATE_ID));
			EXPECT_EQ(a.stanceTicks, std::min<ieDword>(actor->GetStanceTicks(), 0xFFFF));
			EXPECT_EQ(a.armourLevel, uint8_t(actor->Modified[IE_ARMOR_TYPE]));
			for (int i = 0; i < 7; ++i) {
				EXPECT_EQ(a.colors[i], uint8_t(actor->Modified[IE_METAL_COLOR + i]));
			}
			EXPECT_EQ(std::string(a.weaponRef, strnlen(a.weaponRef, 2)), actor->WeaponRef.c_str());
			EXPECT_EQ(std::string(a.helmetRef, strnlen(a.helmetRef, 2)), actor->HelmetRef.c_str());
			EXPECT_EQ(bool(a.flags & uint8_t(Valhalla::ActorFlag::InParty)), actor->InParty != 0);
		}
		EXPECT_EQ(next, view.areas[0].actors.size());

		// the camera area's fog, byte for byte
		ASSERT_TRUE(view.sections & Valhalla::ViewSectionFog);
		EXPECT_EQ(view.fog.width, map->ExploredBitmap.GetSize().w);
		EXPECT_EQ(view.fog.height, map->ExploredBitmap.GetSize().h);
		EXPECT_EQ(view.fog.explored, std::vector<uint8_t>(map->ExploredBitmap.begin(), map->ExploredBitmap.end()));
		EXPECT_EQ(view.fog.visible, std::vector<uint8_t>(map->VisibleBitmap.begin(), map->VisibleBitmap.end()));
		EXPECT_EQ(view.areas[0].animations.size(), map->GetAnimationCount());
	}
	// seat 0 sent one command at tick 2 (sequence 0), seat 1 two
	EXPECT_EQ(Decode(server.View(0)).lastSequence, 1u);
	EXPECT_EQ(Decode(server.View(1)).lastSequence, 2u);
}

TEST_F(ValhallaViewV2Test, VersionOneStaysAvailable)
{
	Server server;
	ServerConfig config = Config();
	config.viewVersion = 1;
	Start(server, config);
	server.HostTick();
	const Valhalla::ViewData view = Decode(server.View(0));
	EXPECT_EQ(view.version, Valhalla::ViewVersion);
	ASSERT_FALSE(view.areas.empty());
	EXPECT_FALSE(view.areas[0].actors.empty());
	EXPECT_TRUE(view.areas[0].vfx.empty());
}

TEST_F(ValhallaViewV2Test, DeltasRebuildEveryViewExactly)
{
	Server server;
	Start(server, Config());
	GoldenScenarios::CombatSetup(server.GetGame());
	const ieDword rabbit = Rabbit(server);
	std::vector<std::vector<uint8_t>> views;
	for (unsigned int tick = 1; tick <= 150; ++tick) {
		Scenario(server, tick, rabbit);
		server.HostTick();
		views.push_back(server.View(0));
	}

	std::vector<uint8_t> delta;
	std::vector<uint8_t> rebuilt;
	size_t raw = 0;
	size_t coded = 0;
	for (size_t i = 0; i < views.size(); ++i) {
		const std::vector<uint8_t>& view = views[i];
		// a key view (no base) and bases 1, 2, 5 and 32 views back
		for (size_t back : { size_t(0), size_t(1), size_t(2), size_t(5), size_t(32) }) {
			if (back > i) continue;
			const std::vector<uint8_t> none;
			const std::vector<uint8_t>& base = back ? views[i - back] : none;
			Valhalla::EncodeViewDelta(base.data(), base.size(), view.data(), view.size(), delta);
			ASSERT_TRUE(Valhalla::ApplyViewDelta(base.data(), base.size(), delta.data(), delta.size(), rebuilt)) << i << " " << back;
			ASSERT_EQ(rebuilt, view) << "view " << i << " against " << back << " back";
			if (back == 1) {
				raw += view.size();
				coded += delta.size();
			}
		}
	}
	// consecutive views of a fight differ in a few records
	EXPECT_LT(coded * 4, raw);
	RecordProperty("view bytes", int(raw / (views.size() - 1)));
	RecordProperty("delta bytes", int(coded / (views.size() - 1)));
	std::cout << "views: " << raw / (views.size() - 1) << " bytes on average, deltas against the previous one " << coded / (views.size() - 1) << " bytes\n";

	// a delta does not apply to another base
	Valhalla::EncodeViewDelta(views[10].data(), views[10].size(), views[11].data(), views[11].size(), delta);
	std::vector<uint8_t> shorter(views[10].begin(), views[10].end() - 1);
	EXPECT_FALSE(Valhalla::ApplyViewDelta(shorter.data(), shorter.size(), delta.data(), delta.size(), rebuilt));
	// nor beyond the size limit
	EXPECT_FALSE(Valhalla::ApplyViewDelta(views[10].data(), views[10].size(), delta.data(), delta.size(), rebuilt, views[11].size() - 1));
}

TEST_F(ValhallaViewV2Test, DetailsArriveCompleteAndOnlyWhenChanged)
{
	Server server;
	Start(server, Config());
	Valhalla::DetailAssembler assembler;
	std::map<uint32_t, Valhalla::DetailBlob> latest;

	server.HostTick();
	for (Valhalla::DetailBlob& blob : Details(server, assembler)) {
		latest[blob.subject] = std::move(blob);
	}
	const Game* game = server.GetGame();
	ASSERT_EQ(game->GetPartySize(false), 2);
	ASSERT_EQ(latest.size(), 3u); // both protagonists and the game
	for (int slot = 0; slot < 2; ++slot) {
		const Actor* pc = game->GetPC(size_t(slot), false);
		ASSERT_TRUE(latest.count(pc->GetGlobalID()));
		const Valhalla::DetailBlob& blob = latest[pc->GetGlobalID()];
		EXPECT_EQ(blob.kind, uint8_t(Valhalla::DetailKind::PartyMember));
		EXPECT_EQ(blob.version, 1u);
		Valhalla::ActorDetail detail;
		ASSERT_TRUE(Valhalla::DecodeActorDetail(blob.bytes, detail));
		ASSERT_EQ(detail.modified.size(), Valhalla::ModifiedStatCount);
		for (size_t i = 0; i < Valhalla::ModifiedStatCount; ++i) {
			EXPECT_EQ(detail.modified[i], pc->Modified[i]) << "stat " << i;
		}
		EXPECT_EQ(std::string(reinterpret_cast<const char*>(detail.chr.data()), 4), "CHR ");
	}
	Valhalla::GameDetail gameDetail;
	ASSERT_TRUE(Valhalla::DecodeGameDetail(latest[0].bytes, gameDetail));
	EXPECT_EQ(gameDetail.reputation, int32_t(game->Reputation));
	EXPECT_EQ(gameDetail.journal.size(), game->GetJournalCount());

	// the demo's chapter text screen, open in the first game detail, closes with the server's
	// unpause on the next tick (its game detail says so: fork/CLIENT.md §8a)
	EXPECT_NE(gameDetail.textScreen, 0u);
	server.HostTick();
	std::vector<Valhalla::DetailBlob> closed = Details(server, assembler);
	ASSERT_EQ(closed.size(), 1u);
	ASSERT_TRUE(Valhalla::DecodeGameDetail(closed[0].bytes, gameDetail));
	EXPECT_EQ(gameDetail.textScreen, 0u);

	// nothing changes while nobody acts: no detail is sent again
	size_t before = server.DetailsSent();
	for (int i = 0; i < 20; ++i) {
		server.HostTick();
		EXPECT_TRUE(Details(server, assembler).empty()) << "tick " << i;
	}
	EXPECT_EQ(server.DetailsSent(), before);

	// a command changing a stat: that member's detail follows on the same tick, version 2
	const ieDword pc1 = PC(server, 1);
	// (one a peer may set: a racial enemy, as the level-up window does)
	Command setStat(CommandVerb::SetStat);
	setStat.actors = { pc1 };
	setStat.ints = { IE_HATEDRACE, 17, 0, 0 };
	Send(server, 1, { setStat });
	server.HostTick();
	std::vector<Valhalla::DetailBlob> changed = Details(server, assembler);
	ASSERT_EQ(changed.size(), 1u);
	EXPECT_EQ(changed[0].subject, pc1);
	EXPECT_EQ(changed[0].version, 2u);
	Valhalla::ActorDetail detail;
	ASSERT_TRUE(Valhalla::DecodeActorDetail(changed[0].bytes, detail));
	EXPECT_EQ(detail.modified[IE_HATEDRACE], 17u);

	// what a client does with it: the CHR imports into an actor with the same sheet
	auto am = GetImporter<ActorMgr>(IE_CRE_CLASS_ID);
	ASSERT_TRUE(am);
	void* buffer = malloc(detail.chr.size());
	memcpy(buffer, detail.chr.data(), detail.chr.size());
	ASSERT_TRUE(am->Open(new MemoryStream("detail", buffer, strpos_t(detail.chr.size()))));
	std::unique_ptr<Actor> imported(am->GetActor(1));
	ASSERT_TRUE(imported);
	const Actor* original = server.GetGame()->GetPC(1, false);
	EXPECT_EQ(imported->GetBase(IE_HATEDRACE), 17u);
	EXPECT_EQ(imported->GetBase(IE_MAXHITPOINTS), original->GetBase(IE_MAXHITPOINTS));
	EXPECT_EQ(imported->inventory.GetSlotCount(), original->inventory.GetSlotCount());
	EXPECT_EQ(imported->GetShortName(), original->GetShortName());
}

TEST_F(ValhallaViewV2Test, ReactionPromptsAndSettingsReachTheClients)
{
	// the 5e reaction questions live in the server's game (Combat5e::Ask) and the settings on
	// its actors: the game detail and the party member's detail carry them to every client
	Server server;
	Start(server, Config());
	Valhalla::DetailAssembler assembler;
	server.HostTick();
	server.HostTick();
	(void) Details(server, assembler);
	Game* game = server.GetGame();
	Actor* pc = game->GetPC(0, false);
	const Actor* other = game->GetPC(1, false);
	ASSERT_TRUE(pc && other);
	pc->combat5e.reactionSettings[ResRef("SPWI114")] = uint8_t(ActorCombat5e::Setting::Never);
	ReactionPrompt5e prompt;
	prompt.id = 7;
	prompt.actor = pc->GetGlobalID();
	prompt.source = other->GetGlobalID();
	prompt.tick = 42;
	prompt.reaction = Combat5e::OpportunityAttack;
	game->reactionPrompts5e.push_back(prompt);

	Valhalla::GameDetail gameDetail;
	Valhalla::ActorDetail actorDetail;
	bool sawGame = false;
	bool sawActor = false;
	for (int tick = 0; tick < 4 && !(sawGame && sawActor); ++tick) {
		server.HostTick();
		for (const Valhalla::DetailBlob& blob : Details(server, assembler)) {
			if (blob.subject == 0) {
				ASSERT_TRUE(Valhalla::DecodeGameDetail(blob.bytes, gameDetail));
				sawGame = true;
			} else if (blob.subject == pc->GetGlobalID()) {
				ASSERT_TRUE(Valhalla::DecodeActorDetail(blob.bytes, actorDetail));
				sawActor = true;
			}
		}
	}
	ASSERT_TRUE(sawGame);
	ASSERT_TRUE(sawActor);
	EXPECT_EQ(gameDetail.textScreen, 0u); // none open: the section only leads to the prompts
	ASSERT_EQ(gameDetail.reactionPrompts.size(), 1u);
	EXPECT_EQ(gameDetail.reactionPrompts[0].id, 7u);
	EXPECT_EQ(gameDetail.reactionPrompts[0].actor, pc->GetGlobalID());
	EXPECT_EQ(gameDetail.reactionPrompts[0].source, other->GetGlobalID());
	EXPECT_EQ(gameDetail.reactionPrompts[0].tick, 42u);
	EXPECT_EQ(ResRef(gameDetail.reactionPrompts[0].reaction), Combat5e::OpportunityAttack);
	ASSERT_EQ(actorDetail.reactionSettings.size(), 1u);
	EXPECT_EQ(actorDetail.reactionSettings.begin()->second, uint8_t(ActorCombat5e::Setting::Never));
	EXPECT_EQ(ResRef(actorDetail.reactionSettings.begin()->first), ResRef("SPWI114"));

	// answered: the next game detail has no prompts (and no empty sections)
	game->reactionPrompts5e.clear();
	server.HostTick();
	for (const Valhalla::DetailBlob& blob : Details(server, assembler)) {
		if (blob.subject != 0) continue;
		ASSERT_TRUE(Valhalla::DecodeGameDetail(blob.bytes, gameDetail));
		EXPECT_TRUE(gameDetail.reactionPrompts.empty());
	}
	pc->combat5e.reactionSettings.clear();
}

TEST_F(ValhallaViewV2Test, TurnBasedFightReachesTheClients)
{
	// the 5e turn-based fight (core/TurnBased5e.h) lives in the server's game: the game detail carries the
	// order and the current turn to every client's initiative strip
	Server server;
	Start(server, Config());
	Valhalla::DetailAssembler assembler;
	server.HostTick();
	server.HostTick();
	(void) Details(server, assembler);
	Game* game = server.GetGame();
	Actor* pc = game->GetPC(0, false);
	Actor* rabbit = game->GetActorByGlobalID(Rabbit(server));
	ASSERT_TRUE(pc && rabbit);
	// a hostile going for the party keeps the fight on
	const ieDword rabbitEA = rabbit->GetBase(IE_EA);
	rabbit->SetBase(IE_EA, EA_ENEMY);
	rabbit->objects.LastTarget = pc->GetGlobalID();
	TurnBasedState5e& tb = game->turnBased5e;
	tb.active = true;
	tb.round = 3;
	tb.roundBase = 10;
	tb.turnSerial = 9;
	tb.flags = TurnBasedState5e::PlayerTurn | TurnBasedState5e::ActionUsed;
	tb.moved = 48 * 5;
	tb.moveBudget = 48 * 30;
	// every party member is in the fight (the server would add the missing ones)
	for (int i = 0; i < game->GetPartySize(false); ++i) {
		tb.order.push_back({ game->GetPC(size_t(i), false)->GetGlobalID(), int16_t(17 - i), 16 });
	}
	tb.order.push_back({ rabbit->GetGlobalID(), -2, 3 });
	tb.current = 0;
	const size_t count = tb.order.size();

	Valhalla::GameDetail gameDetail;
	bool sawGame = false;
	for (int tick = 0; tick < 4 && !sawGame; ++tick) {
		server.HostTick();
		for (const Valhalla::DetailBlob& blob : Details(server, assembler)) {
			if (blob.subject != 0) continue;
			ASSERT_TRUE(Valhalla::DecodeGameDetail(blob.bytes, gameDetail));
			sawGame = true;

			// malformed fight sections are refused whole: no combatants, a current one out of range, cut short,
			// trailing bytes
			const size_t at = blob.bytes.size() - 4 - count * 9; // count, current, the combatants
			std::vector<uint8_t> bad = blob.bytes;
			bad[at] = 0;
			bad[at + 1] = 0;
			Valhalla::GameDetail refused;
			EXPECT_FALSE(Valhalla::DecodeGameDetail(bad, refused));
			bad = blob.bytes;
			bad[at + 2] = uint8_t(count);
			EXPECT_FALSE(Valhalla::DecodeGameDetail(bad, refused));
			bad = blob.bytes;
			bad.pop_back();
			EXPECT_FALSE(Valhalla::DecodeGameDetail(bad, refused));
			bad = blob.bytes;
			bad.push_back(0);
			EXPECT_FALSE(Valhalla::DecodeGameDetail(bad, refused));
			bad = blob.bytes;
			bad[at + 4] = bad[at + 5] = bad[at + 6] = bad[at + 7] = 0; // global ID 0
			EXPECT_FALSE(Valhalla::DecodeGameDetail(bad, refused));
		}
	}
	ASSERT_TRUE(sawGame);
	ASSERT_TRUE(gameDetail.turnBased.active);
	EXPECT_FALSE(gameDetail.turnBased.suspended);
	EXPECT_EQ(gameDetail.turnBased.round, 3u);
	EXPECT_EQ(gameDetail.turnBased.roundBase, 10u);
	EXPECT_EQ(gameDetail.turnBased.turnSerial, 9u);
	EXPECT_EQ(gameDetail.turnBased.flags, tb.flags);
	EXPECT_EQ(gameDetail.turnBased.moved, 48u * 5);
	EXPECT_EQ(gameDetail.turnBased.moveBudget, 48u * 30);
	EXPECT_EQ(gameDetail.turnBased.current, 0);
	ASSERT_EQ(gameDetail.turnBased.order.size(), count);
	EXPECT_EQ(gameDetail.turnBased.order[0].id, pc->GetGlobalID());
	EXPECT_EQ(gameDetail.turnBased.order[0].initiative, 17);
	EXPECT_EQ(gameDetail.turnBased.order.back().id, rabbit->GetGlobalID());
	EXPECT_EQ(gameDetail.turnBased.order.back().initiative, -2);
	EXPECT_EQ(gameDetail.turnBased.order.back().dex, 3);
	EXPECT_TRUE(gameDetail.reactionPrompts.empty()) << "the prompts' section is there, empty, for the fight after it";

	// the fight is over: the next game detail has no fight section
	game->turnBased5e = TurnBasedState5e();
	rabbit->SetBase(IE_EA, rabbitEA);
	rabbit->objects.LastTarget = 0;
	server.HostTick();
	for (const Valhalla::DetailBlob& blob : Details(server, assembler)) {
		if (blob.subject != 0) continue;
		ASSERT_TRUE(Valhalla::DecodeGameDetail(blob.bytes, gameDetail));
		EXPECT_FALSE(gameDetail.turnBased.active);
	}
}

TEST_F(ValhallaViewV2Test, FuzzedViewsDeltasAndDetailsDecodeSafely)
{
	Server server;
	Start(server, Config());
	GoldenScenarios::CombatSetup(server.GetGame());
	server.HostTick();
	const std::vector<uint8_t> view1 = server.View(0);
	std::vector<uint8_t> detailEvent;
	for (const Valhalla::OutEvent& event : server.Events()) {
		if (event.bytes[0] == uint8_t(Valhalla::EventType::Detail)) {
			detailEvent = event.bytes;
			break;
		}
	}
	ASSERT_FALSE(detailEvent.empty());
	Send(server, 0, { Command::Action(PC(server, 0), "MoveToPoint([1200.950])") });
	for (int i = 0; i < 5; ++i) {
		server.HostTick();
	}
	const std::vector<uint8_t> view2 = server.View(0);
	std::vector<uint8_t> delta;
	Valhalla::EncodeViewDelta(view1.data(), view1.size(), view2.data(), view2.size(), delta);

	std::mt19937_64 rng(0xC11E57);
	std::vector<uint8_t> out;
	Valhalla::DetailAssembler assembler;
	for (int round = 0; round < 30000; ++round) {
		const int which = round % 3;
		std::vector<uint8_t> bytes = which == 0 ? view2 : (which == 1 ? delta : detailEvent);
		switch ((round / 3) % 4) {
			case 0:
				for (int flips = 1 + int(rng() % 4); flips > 0; --flips) {
					bytes[rng() % bytes.size()] ^= uint8_t(1u << (rng() % 8));
				}
				break;
			case 1:
				bytes.resize(rng() % bytes.size());
				break;
			case 2: // huge varints and lengths
				for (size_t i = 0; i < bytes.size(); i += 1 + rng() % 16) {
					bytes[i] = 0xFF;
				}
				break;
			default:
				bytes.resize(rng() % 4096);
				for (uint8_t& b : bytes) {
					b = uint8_t(rng());
				}
				break;
		}
		if (which == 0) {
			Valhalla::ViewData decoded;
			if (Valhalla::DecodeView(bytes.data(), bytes.size(), decoded)) {
				EXPECT_LE(decoded.fog.explored.size(), bytes.size());
			}
		} else if (which == 1) {
			if (Valhalla::ApplyViewDelta(view1.data(), view1.size(), bytes.data(), bytes.size(), out, 65536)) {
				EXPECT_LE(out.size(), 65536u);
			}
		} else {
			Valhalla::EventData decoded;
			if (Valhalla::DecodeEvent(bytes.data(), bytes.size(), decoded) && decoded.type == Valhalla::EventType::Detail) {
				EXPECT_LE(decoded.payload.size(), Valhalla::DetailChunkPayload);
				Valhalla::DetailBlob blob;
				if (assembler.Add(decoded, blob)) {
					EXPECT_LE(blob.bytes.size(), Valhalla::MaxDetailSize);
					Valhalla::ActorDetail actorDetail;
					Valhalla::DecodeActorDetail(blob.bytes, actorDetail);
					Valhalla::GameDetail gameDetail;
					Valhalla::DecodeGameDetail(blob.bytes, gameDetail);
				}
				EXPECT_LE(assembler.Partials(), size_t(Valhalla::DetailAssembler::MaxPartials));
			}
		}
	}
	// the originals still decode and apply
	Valhalla::ViewData decoded;
	EXPECT_TRUE(Valhalla::DecodeView(view2.data(), view2.size(), decoded));
	ASSERT_TRUE(Valhalla::ApplyViewDelta(view1.data(), view1.size(), delta.data(), delta.size(), out));
	EXPECT_EQ(out, view2);
}

}
