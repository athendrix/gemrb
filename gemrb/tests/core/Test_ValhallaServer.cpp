// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The Valhalla session server (fork/VALHALLA.md) through its native API on the demo game:
// seat-stamped, validated command intake, per-seat views and events, the host tick rate,
// determinism across instances, and fuzzed input and output decoding.

#include "ie_stats.h"

#include "LiveGameFixture.h"
#include "ValhallaSeats.h"

#include "../../core/Command.h"
#include "../../core/CommandVerbs.h"
#include "../../core/Determinism.h"
#include "../../core/Game.h"
#include "../../core/GameScript/GSUtils.h"
#include "../../core/Inventory.h"
#include "../../core/Map.h"
#include "../../core/SaveGameIterator.h"
#include "../../core/Scriptable/Actor.h"
#include "../../core/StateHash.h"
#include "../../core/Store.h"
#include "../../sim/GoldenScenarios.h"
#include "../../sim/ValhallaServer.h"

#include <algorithm>
#include <gtest/gtest.h>
#include <map>
#include <random>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

namespace GemRB {

using Valhalla::RejectReason;
using Valhalla::Server;
using Valhalla::ServerConfig;

class ValhallaServerTest : public LiveGameTest {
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
	static ServerConfig TwoSeats()
	{
		ServerConfig config;
		config.seats = 2;
		config.hostTicksPerSimTick = 1;
		config.autoUnpause = true;
		return config;
	}

	/** handOut: each seat plays party member seat (HandOutParty); else the host owns the party. */
	static void Start(Server& server, const ServerConfig& config, bool handOut = true)
	{
		std::string error;
		ASSERT_TRUE(server.Start(config, &error)) << error;
		if (handOut) HandOutParty(server);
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

	static std::vector<uint8_t> Bytes(const std::vector<Command>& cmds)
	{
		return SerializeCommands(cmds);
	}

	static Valhalla::SubmitResult Send(Server& server, uint8_t seat, const std::vector<Command>& cmds)
	{
		const std::vector<uint8_t> bytes = Bytes(cmds);
		return server.Submit(seat, bytes.data(), bytes.size());
	}

	static std::vector<Valhalla::EventData> SeatEvents(const Server& server, int seat)
	{
		std::vector<Valhalla::EventData> out;
		for (const Valhalla::OutEvent& event : server.Events()) {
			if (event.seat != -1 && event.seat != seat) continue;
			Valhalla::EventData decoded;
			EXPECT_TRUE(Valhalla::DecodeEvent(event.bytes.data(), event.bytes.size(), decoded));
			out.push_back(decoded);
		}
		return out;
	}

	/** The players' commands the last tick applied (not the server's own auto-unpause). */
	static std::vector<Valhalla::AppliedCommand> PlayerApplied(const Server& server)
	{
		std::vector<Valhalla::AppliedCommand> out;
		for (const auto& cmd : server.LastApplied()) {
			if (cmd.seat != Valhalla::ServerSeat) out.push_back(cmd);
		}
		return out;
	}

	/** Whether party member slot has something to do (a command reached it). */
	static bool Busy(const Server& server, size_t slot)
	{
		const Actor* pc = server.GetGame()->GetPC(slot, false);
		return pc->GetCurrentAction() || pc->GetNextAction() || pc->InMove();
	}

	static Valhalla::ViewData View(const Server& server, uint8_t seat)
	{
		Valhalla::ViewData view;
		const std::vector<uint8_t>& bytes = server.View(seat);
		EXPECT_TRUE(Valhalla::DecodeView(bytes.data(), bytes.size(), view));
		return view;
	}
};

TEST_F(ValhallaServerTest, ViewsListTheDemoActors)
{
	Server server;
	Start(server, TwoSeats());
	server.SimTick();
	for (uint8_t seat = 0; seat < 2; ++seat) {
		const Valhalla::ViewData view = View(server, seat);
		EXPECT_EQ(view.seat, seat);
		EXPECT_EQ(view.tick, server.GetGame()->RealTime);
		EXPECT_EQ(view.hash, server.StateHash());
		EXPECT_EQ(view.hash, ComputeStateHash(*server.GetGame()));
		EXPECT_EQ(view.seats, 2);
		EXPECT_EQ(bool(view.flags & uint8_t(Valhalla::ViewFlag::Paused)), server.GetGame()->IsPaused());
		EXPECT_FALSE(view.flags & uint8_t(Valhalla::ViewFlag::Truncated));

		// the party: both protagonists, each seat owns one
		ASSERT_EQ(view.party.size(), 2u);
		for (size_t i = 0; i < 2; ++i) {
			EXPECT_EQ(view.party[i].id, PC(server, i));
			EXPECT_EQ(view.party[i].owner, i);
			EXPECT_EQ(bool(view.party[i].flags & uint8_t(Valhalla::ActorFlag::Owned)), i == seat);
			EXPECT_EQ(view.party[i].area, 0);
		}

		// the starting area with every actor in it, at its position
		ASSERT_EQ(view.areas.size(), 1u);
		const Map* area = server.GetGame()->GetCurrentArea();
		const Valhalla::ViewArea& shown = view.areas[0];
		EXPECT_EQ(shown.name, area->GetScriptRef().c_str());
		ASSERT_EQ(shown.actors.size(), area->GetAllActors().size());
		size_t partyMembers = 0;
		for (size_t i = 0; i < shown.actors.size(); ++i) {
			const Actor* actor = area->GetAllActors()[i];
			const Valhalla::ViewActor& a = shown.actors[i];
			EXPECT_EQ(a.id, actor->GetGlobalID());
			EXPECT_EQ(a.x, actor->Pos.x);
			EXPECT_EQ(a.y, actor->Pos.y);
			EXPECT_EQ(a.hp, int32_t(actor->GetStat(IE_HITPOINTS)));
			EXPECT_EQ(a.maxHp, int32_t(actor->GetStat(IE_MAXHITPOINTS)));
			EXPECT_EQ(a.orientation, actor->GetOrientation());
			EXPECT_EQ(a.stance, actor->GetStance());
			const bool inParty = a.flags & uint8_t(Valhalla::ActorFlag::InParty);
			EXPECT_EQ(inParty, actor->InParty != 0);
			if (inParty) {
				++partyMembers;
				EXPECT_EQ(bool(a.flags & uint8_t(Valhalla::ActorFlag::Owned)), a.partySlot == seat);
			}
		}
		EXPECT_EQ(partyMembers, 2u);
		EXPECT_GT(shown.actors.size(), 2u); // and the rabbits
	}
}

TEST_F(ValhallaServerTest, CommandsFromTwoSeatsApplyInSeatOrder)
{
	Server server;
	Start(server, TwoSeats());
	const uint32_t tick = server.GetGame()->RealTime;

	// seat 1 sends first and claims to be seat 0 at a past tick: the server stamps it anew
	Command forged = Command::Action(PC(server, 1), "MoveToPoint([700.800])");
	forged.seat = 0;
	forged.tick = 3;
	forged.sequence = 99;
	EXPECT_EQ(Send(server, 1, { forged }).accepted, 1u);
	// then seat 0, two commands in one list
	EXPECT_EQ(Send(server, 0, { Command::Action(PC(server, 0), "MoveToPoint([1200.950])"), Command::Action(PC(server, 0), "MoveToPoint([900.760])") }).accepted, 2u);

	server.SimTick();
	const auto applied = PlayerApplied(server);
	ASSERT_EQ(applied.size(), 3u);
	// (tick, seat, sequence): seat 0's two in the order sent, then seat 1's
	EXPECT_EQ(applied[0].seat, 0);
	EXPECT_EQ(applied[1].seat, 0);
	EXPECT_LT(applied[0].sequence, applied[1].sequence);
	EXPECT_EQ(applied[2].seat, 1);
	EXPECT_EQ(applied[2].sequence, 0u);
	for (const auto& cmd : applied) {
		EXPECT_EQ(cmd.tick, tick);
		EXPECT_EQ(cmd.verb, CommandVerb::Action);
	}
	// and they did what they said: both walk
	const Point start0 = server.GetGame()->GetPC(0, false)->Pos;
	const Point start1 = server.GetGame()->GetPC(1, false)->Pos;
	for (int i = 0; i < 15; ++i) {
		server.SimTick();
	}
	EXPECT_NE(server.GetGame()->GetPC(0, false)->Pos, start0);
	EXPECT_NE(server.GetGame()->GetPC(1, false)->Pos, start1);
	for (int seat = 0; seat < 2; ++seat) {
		for (const auto& event : SeatEvents(server, seat)) {
			EXPECT_NE(event.type, Valhalla::EventType::CommandRejected);
		}
	}
}

TEST_F(ValhallaServerTest, RejectsForeignActorsAndForbiddenActions)
{
	Server server;
	Start(server, TwoSeats());
	const uint64_t before = server.StateHash();

	// seat 0 commanding seat 1's protagonist, both directly and inside a batch
	EXPECT_EQ(Send(server, 0, { Command::Action(PC(server, 1), "MoveToPoint([700.800])") }).rejected, 1u);
	Command batch(CommandVerb::Batch);
	const std::vector<uint8_t> inner = Bytes({ Command::Action(PC(server, 1), "MoveToPoint([700.800])") });
	batch.text.assign(inner.begin(), inner.end());
	EXPECT_EQ(Send(server, 0, { batch }).rejected, 1u);
	// a creature nobody controls, and one that does not exist
	EXPECT_EQ(Send(server, 1, { Command::Action(Rabbit(server), "MoveToPoint([700.800])") }).rejected, 1u);
	EXPECT_EQ(Send(server, 1, { Command::Action(123456789, "MoveToPoint([700.800])") }).rejected, 1u);
	// swapping in another seat's party slot
	Command swap(CommandVerb::SwapPCs);
	swap.ints = { 0, 1, 0, 0 };
	EXPECT_EQ(Send(server, 0, { swap }).rejected, 1u);
	// script actions no client sends, and object references by name
	EXPECT_EQ(Send(server, 0, { Command::Action(PC(server, 0), "DestroySelf()") }).rejected, 1u);
	EXPECT_EQ(Send(server, 0, { Command::Action(PC(server, 0), "Attack(\"rabbit1\")") }).rejected, 1u);
	// a seat that is not in the session
	EXPECT_EQ(Send(server, 5, { Command::Action(PC(server, 0), "MoveToPoint([700.800])") }).rejected, 1u);
	// longer than command_max, and plain garbage
	const std::vector<uint8_t> big(server.Config().commandMax + 1, 0x01);
	EXPECT_EQ(server.Submit(0, big.data(), big.size()).rejected, 1u);
	const uint8_t garbage[] = { 0x05, 0x01, 0x00, 0xFF };
	EXPECT_EQ(server.Submit(1, garbage, sizeof(garbage)).rejected, 1u);

	server.SimTick();
	EXPECT_TRUE(PlayerApplied(server).empty());

	// the rejections go to the seat that sent them, with the reason
	std::vector<RejectReason> seat0;
	std::vector<RejectReason> seat1;
	for (const Valhalla::OutEvent& event : server.Events()) {
		Valhalla::EventData decoded;
		ASSERT_TRUE(Valhalla::DecodeEvent(event.bytes.data(), event.bytes.size(), decoded));
		if (decoded.type != Valhalla::EventType::CommandRejected) continue;
		EXPECT_FALSE(decoded.text.empty());
		(event.seat == 0 ? seat0 : seat1).push_back(decoded.reason);
	}
	EXPECT_EQ(seat0, (std::vector<RejectReason> { RejectReason::NotOwner, RejectReason::NotOwner, RejectReason::NotOwner, RejectReason::Refused, RejectReason::Refused, RejectReason::TooLong }));
	EXPECT_EQ(seat1, (std::vector<RejectReason> { RejectReason::NotOwner, RejectReason::NotOwner, RejectReason::Malformed }));

	// and nothing of it reached the game: the same as an idle tick
	Server idle;
	Start(idle, TwoSeats());
	EXPECT_EQ(idle.StateHash(), before);
	idle.SimTick();
	EXPECT_EQ(idle.StateHash(), server.StateHash());
}

static Command AssignSeat(ieDword actor, uint8_t seat)
{
	Command cmd(CommandVerb::AssignSeat);
	cmd.actors.push_back(actor);
	cmd.ints[0] = seat;
	return cmd;
}

TEST_F(ValhallaServerTest, TheHostOwnsThePartyUntilItAssignsMembers)
{
	Server server;
	Start(server, TwoSeats(), false);
	const uint64_t idleHash = server.StateHash();
	// by default every party member is the host's, and the view says so
	for (const auto& pc : View(server, 1).party) {
		EXPECT_EQ(pc.owner, uint8_t(Game::HostSeat));
	}
	EXPECT_EQ(View(server, 1).activeSeats, 0x3);

	// a player may neither command a party member nor assign one
	EXPECT_EQ(Send(server, 1, { Command::Action(PC(server, 1), "MoveToPoint([700.800])") }).rejected, 1u);
	EXPECT_EQ(Send(server, 1, { AssignSeat(PC(server, 1), 1) }).rejected, 1u);
	// malformed assignments: out of range, a creature outside the party, a member named twice
	EXPECT_EQ(Send(server, 0, { AssignSeat(PC(server, 1), Game::MaxSeats) }).rejected, 1u);
	EXPECT_EQ(Send(server, 0, { AssignSeat(Rabbit(server), 1) }).rejected, 1u);
	Command twice = AssignSeat(PC(server, 1), 1);
	twice.actors.push_back(PC(server, 1));
	EXPECT_EQ(Send(server, 0, { twice }).rejected, 1u);
	server.SimTick();
	EXPECT_TRUE(PlayerApplied(server).empty());
	EXPECT_EQ(server.OwnerOf(server.GetGame()->GetPC(1, false)), uint8_t(Game::HostSeat));

	// the host hands the second protagonist to seat 1: simulation state, in the hash and the views
	EXPECT_EQ(Send(server, 0, { AssignSeat(PC(server, 1), 1) }).accepted, 1u);
	server.SimTick();
	ASSERT_EQ(PlayerApplied(server).size(), 1u);
	EXPECT_EQ(PlayerApplied(server)[0].verb, CommandVerb::AssignSeat);
	EXPECT_EQ(server.OwnerOf(server.GetGame()->GetPC(1, false)), 1);
	EXPECT_EQ(server.GetGame()->SeatOf(PC(server, 1)), 1);
	const Valhalla::ViewData view = View(server, 1);
	ASSERT_GE(view.party.size(), 2u);
	EXPECT_EQ(view.party[0].owner, uint8_t(Game::HostSeat));
	EXPECT_EQ(view.party[1].owner, 1);
	const uint64_t assignedHash = server.StateHash();

	// now seat 1 commands it, and the host no longer does
	EXPECT_EQ(Send(server, 1, { Command::Action(PC(server, 1), "MoveToPoint([700.800])") }).accepted, 1u);
	EXPECT_EQ(Send(server, 1, { Command::Action(PC(server, 0), "MoveToPoint([700.800])") }).rejected, 1u);
	EXPECT_EQ(Send(server, 0, { Command::Action(PC(server, 1), "MoveToPoint([700.800])") }).rejected, 1u);
	server.SimTick();
	ASSERT_EQ(PlayerApplied(server).size(), 1u);
	EXPECT_EQ(PlayerApplied(server)[0].seat, 1);
	EXPECT_TRUE(Busy(server, 1));

	// the assignment is in the state hash: unlike two idle ticks (a second server last, as it
	// replaces the game)
	Server idle;
	Start(idle, TwoSeats(), false);
	EXPECT_EQ(idle.StateHash(), idleHash);
	idle.SimTick();
	idle.SimTick();
	EXPECT_NE(idle.StateHash(), assignedHash);
}

TEST_F(ValhallaServerTest, AReassignmentAppliesBeforeTheOldOwnersCommands)
{
	Server server;
	Start(server, TwoSeats(), false);
	Send(server, 0, { AssignSeat(PC(server, 1), 1) });
	server.SimTick();
	// in one tick the host takes the member back and seat 1 still commands it: both were valid
	// when sent, but the host's seat applies first and the seat check runs again at apply time
	EXPECT_EQ(Send(server, 0, { AssignSeat(PC(server, 1), uint8_t(Game::HostSeat)) }).accepted, 1u);
	EXPECT_EQ(Send(server, 1, { Command::Action(PC(server, 1), "MoveToPoint([700.800])") }).accepted, 1u);
	server.SimTick();
	// both are recorded (a replay refuses the same), only the first applies
	ASSERT_EQ(PlayerApplied(server).size(), 2u);
	EXPECT_EQ(PlayerApplied(server)[0].verb, CommandVerb::AssignSeat);
	EXPECT_EQ(server.OwnerOf(server.GetGame()->GetPC(1, false)), uint8_t(Game::HostSeat));
	EXPECT_FALSE(Busy(server, 1));
}

TEST_F(ValhallaServerTest, ALeavingSeatReturnsItsMembersToTheHost)
{
	Server server;
	Start(server, TwoSeats(), false);
	Send(server, 0, { AssignSeat(PC(server, 1), 1) });
	server.SimTick();
	ASSERT_EQ(server.OwnerOf(server.GetGame()->GetPC(1, false)), 1);

	server.SetSeatActive(1, false);
	EXPECT_FALSE(server.SeatActive(1));
	EXPECT_EQ(server.ActiveSeats(), 0x1);
	// a seat that is not in the session sends nothing
	EXPECT_EQ(Send(server, 1, { Command::Action(PC(server, 1), "MoveToPoint([700.800])") }).rejected, 1u);
	server.SimTick();
	// the return is a command of the session, applied (and replayed) like any other
	bool returned = false;
	for (const auto& cmd : server.LastApplied()) {
		returned = returned || (cmd.verb == CommandVerb::AssignSeat && cmd.seat == Valhalla::ServerSeat);
	}
	EXPECT_TRUE(returned);
	EXPECT_EQ(server.OwnerOf(server.GetGame()->GetPC(1, false)), uint8_t(Game::HostSeat));
	EXPECT_EQ(View(server, 0).activeSeats, 0x1);
	EXPECT_TRUE(server.GetGame()->GetSeatAssignments().empty());

	// leaving the host seat, or a seat that owns nothing, changes no state
	server.SetSeatActive(1, true);
	server.SetSeatActive(1, false);
	server.SetSeatActive(0, false);
	server.SetSeatActive(0, true);
	server.SimTick();
	for (const auto& cmd : server.LastApplied()) {
		EXPECT_NE(cmd.verb, CommandVerb::AssignSeat);
	}
}

TEST_F(ValhallaServerTest, AJoiningSeatIsSentThePartysDetails)
{
	ServerConfig config = TwoSeats();
	config.details = true;
	Server server;
	Start(server, config, false);
	server.SetSeatActive(1, false);
	server.SimTick();
	server.SimTick(); // the details that went out at the start are sent
	server.SimTick();
	std::set<uint32_t> before;
	for (const auto& event : SeatEvents(server, 1)) {
		if (event.type == Valhalla::EventType::Detail) before.insert(event.subject);
	}
	EXPECT_TRUE(before.empty());

	server.SetSeatActive(1, true);
	server.SimTick();
	std::set<uint32_t> joined;
	bool toOthers = false;
	for (const Valhalla::OutEvent& out : server.Events()) {
		Valhalla::EventData event;
		ASSERT_TRUE(Valhalla::DecodeEvent(out.bytes.data(), out.bytes.size(), event));
		if (event.type != Valhalla::EventType::Detail) continue;
		if (out.seat == 1) {
			joined.insert(event.subject);
		} else {
			toOthers = true;
		}
	}
	EXPECT_FALSE(toOthers);
	for (int i = 0; i < server.GetGame()->GetPartySize(false); ++i) {
		EXPECT_TRUE(joined.count(PC(server, size_t(i)))) << "party member " << i;
	}
	EXPECT_EQ(View(server, 1).activeSeats, 0x3);
}

static Command SetPermissions(int seat, int bits)
{
	Command cmd(CommandVerb::SetPermissions);
	cmd.ints[0] = seat;
	cmd.ints[1] = bits;
	return cmd;
}

/** Sends one command from seat and runs a tick: whether it was refused, and why (Accepted: it was not). */
static constexpr int Accepted = -1;

static int Refusal(Server& server, uint8_t seat, const Command& cmd)
{
	const std::vector<uint8_t> bytes = SerializeCommands({ cmd });
	server.Submit(seat, bytes.data(), bytes.size());
	server.SimTick();
	int reason = Accepted;
	for (const Valhalla::OutEvent& out : server.Events()) {
		if (out.seat != seat) continue;
		Valhalla::EventData event;
		EXPECT_TRUE(Valhalla::DecodeEvent(out.bytes.data(), out.bytes.size(), event));
		if (event.type == Valhalla::EventType::CommandRejected) reason = int(event.reason);
	}
	return reason;
}

// fork/CLIENT.md §10b: the host sets what each seat may do; simulation state, host only
TEST_F(ValhallaServerTest, TheHostSetsTheSeatsPermissions)
{
	Server server;
	Start(server, TwoSeats());
	Game* game = server.GetGame();
	EXPECT_EQ(game->SeatPermissions(1), uint8_t(SeatPermission::Default));
	EXPECT_EQ(game->SeatPermissions(Game::HostSeat), uint8_t(SeatPermission::All));
	EXPECT_FALSE(game->SeatMay(1, SeatPermission::OthersInventory));

	// a player may not, for itself or for another seat
	EXPECT_EQ(Refusal(server, 1, SetPermissions(1, SeatPermission::All)), int(RejectReason::NotPermitted));
	EXPECT_EQ(Refusal(server, 1, SetPermissions(0, 0)), int(RejectReason::NotPermitted));
	// malformed: no such seat, the host's own seat, unknown bits, unexpected arguments
	EXPECT_EQ(Refusal(server, 0, SetPermissions(Game::MaxSeats, 0)), int(RejectReason::Refused));
	EXPECT_EQ(Refusal(server, 0, SetPermissions(-1, 0)), int(RejectReason::Refused));
	EXPECT_EQ(Refusal(server, 0, SetPermissions(Game::HostSeat, 0)), int(RejectReason::Refused));
	EXPECT_EQ(Refusal(server, 0, SetPermissions(1, SeatPermission::All + 1)), int(RejectReason::Refused));
	EXPECT_EQ(Refusal(server, 0, SetPermissions(1, -1)), int(RejectReason::Refused));
	Command extra = SetPermissions(1, 0);
	extra.actors.push_back(PC(server, 0));
	EXPECT_EQ(Refusal(server, 0, extra), int(RejectReason::Refused));
	extra = SetPermissions(1, 0);
	extra.ints[2] = 1;
	EXPECT_EQ(Refusal(server, 0, extra), int(RejectReason::Refused));
	EXPECT_TRUE(game->GetSeatPermissions().empty());

	// the host takes travel away from seat 1: in the hash and announced to every seat
	const uint8_t noTravel = SeatPermission::Default & ~SeatPermission::Travel;
	EXPECT_EQ(Refusal(server, 0, SetPermissions(1, noTravel)), Accepted);
	EXPECT_EQ(game->SeatPermissions(1), noTravel);
	const uint64_t withPermissions = ComputeStateHash(*game);
	game->SetSeatPermissions(1, SeatPermission::Default);
	EXPECT_NE(ComputeStateHash(*game), withPermissions);
	game->SetSeatPermissions(1, noTravel);
	EXPECT_EQ(ComputeStateHash(*game), withPermissions);
	for (int seat = 0; seat < 2; ++seat) {
		bool announced = false;
		for (const auto& event : SeatEvents(server, seat)) {
			if (event.type != Valhalla::EventType::Permissions) continue;
			announced = true;
			ASSERT_EQ(event.permissions.size(), 2u);
			EXPECT_EQ(event.permissions[0], uint8_t(SeatPermission::All));
			EXPECT_EQ(event.permissions[1], noTravel);
		}
		EXPECT_TRUE(announced) << "seat " << seat;
	}
	// the event decodes strictly: seat count, the host's seat with every permission, known bits, nothing more
	std::vector<uint8_t> sent;
	for (const Valhalla::OutEvent& out : server.Events()) {
		Valhalla::EventData event;
		if (Valhalla::DecodeEvent(out.bytes.data(), out.bytes.size(), event) && event.type == Valhalla::EventType::Permissions) sent = out.bytes;
	}
	ASSERT_GE(sent.size(), 3u);
	const auto decodes = [](std::vector<uint8_t> bytes, size_t fromEnd, int value) {
		if (value < 0) {
			bytes.resize(bytes.size() - fromEnd);
		} else if (fromEnd == 0) {
			bytes.push_back(uint8_t(value));
		} else {
			bytes[bytes.size() - fromEnd] = uint8_t(value);
		}
		Valhalla::EventData event;
		return Valhalla::DecodeEvent(bytes.data(), bytes.size(), event);
	};
	EXPECT_TRUE(decodes(sent, 1, noTravel));
	EXPECT_FALSE(decodes(sent, 1, SeatPermission::All + 1)); // unknown bit
	EXPECT_FALSE(decodes(sent, 2, SeatPermission::Default)); // the host's seat lacks one
	EXPECT_FALSE(decodes(sent, 3, 0)); // no seats
	EXPECT_FALSE(decodes(sent, 3, 3)); // more seats than sent
	EXPECT_FALSE(decodes(sent, 3, Game::MaxSeats + 1));
	EXPECT_FALSE(decodes(sent, 0, 0)); // left over
	EXPECT_FALSE(decodes(sent, 1, -1)); // cut short

	// once: the next tick says nothing
	server.SimTick();
	for (const auto& event : SeatEvents(server, 1)) {
		EXPECT_NE(event.type, Valhalla::EventType::Permissions);
	}

	// back to the default: nothing kept (no hash section, nothing saved)
	EXPECT_EQ(Refusal(server, 0, SetPermissions(1, SeatPermission::Default)), Accepted);
	EXPECT_TRUE(game->GetSeatPermissions().empty());
}

TEST_F(ValhallaServerTest, ASeatDoesOnlyWhatTheHostAllows)
{
	ServerConfig config = TwoSeats();
	config.autoUnpause = false;
	Server server;
	Start(server, config);
	Game* game = server.GetGame();
	// sent: also sent while allowed, and by the host (not where it would leave the demo's area, which has no world map,
	// or talk); otherwise only the check is asked
	const auto refusedFor = [&](uint8_t permission, const Command& cmd, bool sent = true) {
		// with the permission the seat's command is not refused for it, without it is (the host never is)
		if (sent) {
			EXPECT_NE(Refusal(server, 1, cmd), int(RejectReason::NotPermitted)) << cmd.dump();
		} else {
			Command stamped = cmd;
			stamped.seat = 1;
			EXPECT_TRUE(CommandDetail::CheckSeatPermissions(*game, stamped, nullptr)) << cmd.dump();
		}
		EXPECT_EQ(Refusal(server, 0, SetPermissions(1, SeatPermission::All & ~permission)), Accepted);
		EXPECT_EQ(Refusal(server, 1, cmd), int(RejectReason::NotPermitted)) << cmd.dump();
		if (sent) {
			Command host = cmd;
			for (ieDword& id : host.actors) {
				if (id == PC(server, 1)) id = PC(server, 0);
			}
			EXPECT_NE(Refusal(server, 0, host), int(RejectReason::NotPermitted)) << host.dump();
		}
		EXPECT_EQ(Refusal(server, 0, SetPermissions(1, SeatPermission::All)), Accepted);
	};

	Command donate(CommandVerb::StoreItem);
	donate.actors.push_back(PC(server, 1));
	donate.ints[0] = 10;
	donate.ints[3] = 4;
	refusedFor(SeatPermission::StoreGold, donate);
	Command buy(CommandVerb::StoreItem);
	buy.actors.push_back(PC(server, 1));
	buy.resref = "nostore";
	buy.ints[1] = int(StoreActionFlags::Buy);
	buy.ints[3] = 5;
	refusedFor(SeatPermission::StoreGold, buy);

	Command travel(CommandVerb::Travel);
	travel.resref = "ar0001";
	refusedFor(SeatPermission::Travel, travel, false);
	Command walkOut(CommandVerb::UseExit);
	walkOut.actors.push_back(PC(server, 1));
	refusedFor(SeatPermission::Travel, walkOut, false);

	refusedFor(SeatPermission::Dialogue, Command::Action(PC(server, 1), "Dialogue([ANYONE])", CommandFlag::DialogTarget, Rabbit(server)), false);
	refusedFor(SeatPermission::Dialogue, Command::Action(PC(server, 1), "PlayerDialogue([ANYONE])", 0, Rabbit(server)), false);

	Command pause(CommandVerb::Pause);
	pause.ints[0] = 1;
	pause.ints[1] = PF_QUIET;
	refusedFor(SeatPermission::Pause, pause);

	Command level(CommandVerb::TakeClassLevel);
	level.actors.push_back(PC(server, 1));
	level.ints[0] = 1;
	refusedFor(SeatPermission::LevelUp, level);
	Command stat(CommandVerb::SetStat);
	stat.actors.push_back(PC(server, 1));
	stat.ints[0] = IE_STR;
	stat.ints[1] = 18;
	refusedFor(SeatPermission::LevelUp, stat);
	// inside a batch, too
	Command batch(CommandVerb::Batch);
	const std::vector<uint8_t> parts = SerializeCommands({ stat });
	batch.text.assign(parts.begin(), parts.end());
	refusedFor(SeatPermission::LevelUp, batch);

	// a plain walk needs no permission at all
	EXPECT_EQ(Refusal(server, 0, SetPermissions(1, 0)), Accepted);
	EXPECT_EQ(Refusal(server, 1, Command::Action(PC(server, 1), "MoveToPoint([700.800])")), Accepted);
	EXPECT_EQ(game->SeatPermissions(1), 0);
}

TEST_F(ValhallaServerTest, OthersInventoriesNeedThePermission)
{
	Server server;
	Start(server, TwoSeats());
	Game* game = server.GetGame();
	// seat 1 picks up from the host's character's inventory: not its own
	Command take(CommandVerb::PickUpItem);
	take.actors.push_back(PC(server, 0));
	take.ints[0] = 0;
	EXPECT_EQ(Refusal(server, 1, take), int(RejectReason::NotOwner));
	EXPECT_EQ(Refusal(server, 0, SetPermissions(1, SeatPermission::Default | SeatPermission::OthersInventory)), Accepted);
	EXPECT_TRUE(game->SeatMay(1, SeatPermission::OthersInventory));
	EXPECT_NE(Refusal(server, 1, take), int(RejectReason::NotOwner));
	// still only items: commanding the character is not allowed by it
	EXPECT_EQ(Refusal(server, 1, Command::Action(PC(server, 0), "MoveToPoint([700.800])")), int(RejectReason::NotOwner));
	EXPECT_EQ(Refusal(server, 0, SetPermissions(1, SeatPermission::Default)), Accepted);
	EXPECT_EQ(Refusal(server, 1, take), int(RejectReason::NotOwner));
}

// a seat without the inventory permission may give: put what it holds into another seat's character, nothing more
TEST_F(ValhallaServerTest, ItemsMayBeGivenWithoutTheInventoryPermission)
{
	Server server;
	Start(server, TwoSeats());
	Game* game = server.GetGame();
	Actor* pc0 = game->GetPC(0, false);
	Actor* pc1 = game->GetPC(1, false);
	pc1->SetPosition(pc0->Pos + Point(40, 0), true); // close enough to hand over
	ASSERT_FALSE(game->SeatMay(1, SeatPermission::OthersInventory));

	auto make = [](const char* name) {
		auto* item = new CREItem();
		EXPECT_TRUE(CreateItemCore(item, ResRef(name), 1, 0, 0));
		return item;
	};
	auto slotOf = [](const Actor* pc, const char* name) {
		for (size_t i = 0; i <= core->GetInventorySize(); ++i) {
			const CREItem* item = pc->inventory.GetSlotItem(core->QuerySlot(unsigned(i)));
			if (item && item->ItemResRef == ResRef(name) && (core->QuerySlotType(core->QuerySlot(unsigned(i))) & SLOT_INVENTORY)) return int(i);
		}
		return -1;
	};
	auto drop = [&](const Actor* receiver, int slot) {
		Command cmd(CommandVerb::DropItem);
		cmd.actors.push_back(receiver->GetGlobalID());
		cmd.ints[0] = slot;
		cmd.target = pc1->GetGlobalID();
		return cmd;
	};

	// seat 1 holds a ruby: giving it to the host's character (the any-backpack-slot form) is allowed and arrives
	game->SetHeldItem(1, make("ruby"));
	Command give = drop(pc0, -3);
	give.seat = 1;
	EXPECT_TRUE(CommandDetail::CheckSeatOwnership(*game, give, nullptr));
	EXPECT_EQ(Refusal(server, 1, give), Accepted);
	EXPECT_GE(slotOf(pc0, "ruby"), 0);
	EXPECT_EQ(game->GetHeldItem(1), nullptr);

	// taking it back out, or from the ground of the other character, stays refused
	Command take(CommandVerb::PickUpItem);
	take.actors.push_back(pc0->GetGlobalID());
	take.ints[0] = slotOf(pc0, "ruby");
	EXPECT_EQ(Refusal(server, 1, take), int(RejectReason::NotOwner));
	EXPECT_GE(slotOf(pc0, "ruby"), 0);
	Command container(CommandVerb::ContainerItem);
	container.actors.push_back(pc0->GetGlobalID());
	EXPECT_EQ(Refusal(server, 1, container), int(RejectReason::NotOwner));

	// a swap into an occupied slot would pull their ruby out: refused at the intake ...
	const int rubySlot = slotOf(pc0, "ruby");
	game->SetHeldItem(1, make("tstbag"));
	Command swap = drop(pc0, rubySlot);
	swap.seat = 1;
	std::string why;
	EXPECT_FALSE(CommandDetail::CheckSeatOwnership(*game, swap, &why));
	EXPECT_EQ(Refusal(server, 1, swap), int(RejectReason::NotOwner));
	// ... and, were it let through, when it applies
	game->SetHeldItem(1, make("tstbag"));
	bool applied = false;
	EXPECT_EQ(CommandDetail::ApplyDropItem(*game, [&] { Command c = swap; c.seat = 1; return c; }(), applied), ASI_FAILED);
	EXPECT_FALSE(applied);
	EXPECT_EQ(slotOf(pc0, "tstbag"), -1);
	EXPECT_EQ(slotOf(pc0, "ruby"), rubySlot);
	ASSERT_NE(game->GetHeldItem(1), nullptr);
	EXPECT_EQ(game->GetHeldItem(1)->ItemResRef, ResRef("tstbag"));

	// with the permission the swap is the old behaviour
	EXPECT_EQ(Refusal(server, 0, SetPermissions(1, SeatPermission::Default | SeatPermission::OthersInventory)), Accepted);
	EXPECT_TRUE(CommandDetail::CheckSeatOwnership(*game, swap, nullptr));
	EXPECT_EQ(Refusal(server, 1, take), Accepted);

	// the host is not restricted by any of it: it may swap into a seat's character at once
	EXPECT_EQ(Refusal(server, 0, SetPermissions(1, SeatPermission::Default)), Accepted);
	Command hostSwap = drop(pc1, 0);
	hostSwap.seat = 0;
	hostSwap.target = pc0->GetGlobalID();
	EXPECT_TRUE(CommandDetail::CheckSeatOwnership(*game, hostSwap, nullptr));
}

TEST_F(ValhallaServerTest, ARevokedPermissionAppliesBeforeTheSeatsCommands)
{
	ServerConfig config = TwoSeats();
	config.autoUnpause = false;
	Server server;
	Start(server, config);
	Game* game = server.GetGame();
	server.SimTick();
	// in one tick the host takes pausing away and seat 1 pauses: both valid when sent, but the
	// host's seat applies first and the permission is checked again at apply time
	Command unpause(CommandVerb::Pause);
	unpause.ints[0] = 0;
	unpause.ints[1] = PF_QUIET;
	EXPECT_EQ(Send(server, 0, { unpause }).accepted, 1u);
	server.SimTick();
	ASSERT_FALSE(View(server, 1).flags & uint8_t(Valhalla::ViewFlag::Paused));
	Command pause = unpause;
	pause.ints[0] = 1;
	EXPECT_EQ(Send(server, 0, { SetPermissions(1, SeatPermission::Default & ~SeatPermission::Pause) }).accepted, 1u);
	EXPECT_EQ(Send(server, 1, { pause }).accepted, 1u);
	server.SimTick();
	EXPECT_FALSE(game->SeatMay(1, SeatPermission::Pause));
	EXPECT_FALSE(View(server, 1).flags & uint8_t(Valhalla::ViewFlag::Paused));

	// walking out of the area: the travel region refuses a party member whose seat may not travel
	Map* area = game->GetCurrentArea();
	EXPECT_TRUE(area->SeatMayTravel(game->GetPC(0, false)));
	EXPECT_EQ(Send(server, 0, { SetPermissions(1, SeatPermission::Default) }).accepted, 1u);
	server.SimTick();
	EXPECT_TRUE(area->SeatMayTravel(game->GetPC(1, false)));
	EXPECT_EQ(Send(server, 0, { SetPermissions(1, SeatPermission::Default & ~SeatPermission::Travel) }).accepted, 1u);
	server.SimTick();
	EXPECT_FALSE(area->SeatMayTravel(game->GetPC(1, false)));
	EXPECT_TRUE(area->SeatMayTravel(game->GetPC(0, false)));
}

// a joining seat learns the permissions; with the defaults nothing is sent (the goldens stay)
TEST_F(ValhallaServerTest, AJoiningSeatIsSentThePermissions)
{
	Server server;
	Start(server, TwoSeats());
	const auto joinPermissions = [&]() {
		server.SetSeatActive(1, false);
		server.SimTick();
		server.SetSeatActive(1, true);
		server.SimTick();
		int found = 0;
		for (const auto& event : SeatEvents(server, 1)) {
			if (event.type == Valhalla::EventType::Permissions) ++found;
		}
		return found;
	};
	EXPECT_EQ(joinPermissions(), 0);
	EXPECT_EQ(Refusal(server, 0, SetPermissions(1, 0)), Accepted);
	EXPECT_EQ(joinPermissions(), 1);
}

TEST_F(ValhallaServerTest, RunsAtTheDeclaredHostTickRate)
{
	ServerConfig config = TwoSeats();
	config.hostTicksPerSimTick = 4;
	Server server;
	Start(server, config);
	std::vector<bool> ran;
	for (int h = 0; h < 9; ++h) {
		if (h == 1) Send(server, 0, { Command::Action(PC(server, 0), "MoveToPoint([1200.950])") });
		ran.push_back(server.HostTick());
		if (h == 4) {
			// sent at host tick 1, applied with the next simulation tick
			ASSERT_EQ(PlayerApplied(server).size(), 1u);
			EXPECT_EQ(PlayerApplied(server)[0].seat, 0);
		}
	}
	EXPECT_EQ(ran, (std::vector<bool> { true, false, false, false, true, false, false, false, true }));
	EXPECT_EQ(server.SimTicks(), 3u);
	EXPECT_EQ(server.HostTicks(), 9u);
	EXPECT_EQ(View(server, 0).hostTicksPerSimTick, 4);
}

TEST_F(ValhallaServerTest, GoldenScenariosThroughSeatCommands)
{
	// the golden hashes, with the scripted commands sent as seat input: the server's intake and
	// views must not change the simulation
	for (const bool party : { true, false }) {
		ServerConfig config = TwoSeats();
		if (party) {
			// RandomWalk() and Attack("rabbit1") are no client actions: a trusted single seat
			config.seats = 1;
			config.hostSeat = 0;
		}
		Server server;
		// the host owns the whole party; in the fight it hands the second protagonist to seat 1
		// (an AssignSeat command, so the assignment is part of the hashed state from tick 1)
		Start(server, config, false);
		Game* game = server.GetGame();
		if (!party) GoldenScenarios::CombatSetup(game);
		const auto script = party ? GoldenScenarios::PartyCommands() : GoldenScenarios::CombatCommands();
		const auto& golden = party ? GoldenScenarios::PartyGolden() : GoldenScenarios::CombatSeatsGolden();
		std::vector<uint64_t> hashes { ComputeStateHash(*game) };
		std::vector<uint64_t> plain; // combat: the checkpoints without the assignment
		size_t sounds = 0;
		size_t texts = 0;
		for (unsigned int tick = 1; tick <= GoldenScenarios::Ticks; ++tick) {
			if (!party && tick == 1) {
				EXPECT_EQ(Send(server, 0, { GoldenScenarios::HandOverSecond(game) }).accepted, 1u);
			}
			for (const SimHarness::Command& cmd : script) {
				if (cmd.tick != tick) continue;
				const Actor* pc = game->GetPC(cmd.pc, false);
				const Actor* target = cmd.target.empty() ? nullptr : pc->GetCurrentArea()->GetActor(ieVariable(cmd.target), 0);
				const uint8_t seat = party ? 0 : uint8_t(cmd.pc);
				EXPECT_EQ(Send(server, seat, { Command::Action(pc->GetGlobalID(), cmd.action, 0, target ? target->GetGlobalID() : 0) }).accepted, 1u) << cmd.action;
			}
			server.HostTick();
			for (const auto& event : SeatEvents(server, 0)) {
				sounds += event.type == Valhalla::EventType::Sound || event.type == Valhalla::EventType::Speech;
				texts += event.type == Valhalla::EventType::Text || event.type == Valhalla::EventType::OverheadText;
			}
			if (tick % GoldenScenarios::CheckpointEvery == 0 || tick == GoldenScenarios::Ticks) {
				hashes.push_back(server.StateHash());
				if (!party) {
					// the assignment is all that differs from the single-player run
					const auto seats = game->GetSeatAssignments();
					game->SetSeatAssignments({});
					plain.push_back(ComputeStateHash(*game));
					game->SetSeatAssignments(seats);
				}
			}
		}
		EXPECT_EQ(hashes, golden) << (party ? "party" : "combat");
		if (!party) {
			std::vector<uint64_t> expected(GoldenScenarios::CombatGolden().begin() + 1, GoldenScenarios::CombatGolden().end());
			EXPECT_EQ(plain, expected);
		}
		if (!party) {
			// the fight is heard and reported
			EXPECT_GT(sounds + texts, 0u);
		}
	}
}

TEST_F(ValhallaServerTest, TwoInstancesGiveTheSameViewsEveryTick)
{
	struct Tick {
		uint64_t hash;
		std::vector<std::vector<uint8_t>> views;
		std::vector<std::vector<uint8_t>> events;
	};
	const auto run = [&](std::vector<Tick>& out) {
		Server server;
		Start(server, TwoSeats());
		GoldenScenarios::CombatSetup(server.GetGame());
		const ieDword rabbit = Rabbit(server);
		for (unsigned int tick = 1; tick <= 150; ++tick) {
			if (tick == 2) Send(server, 0, { Command::Action(PC(server, 0), "NIDSpecial3()", 0, rabbit) });
			if (tick == 3) Send(server, 1, { Command::Action(PC(server, 1), "MoveToPoint([700.800])") });
			if (tick == 40) Send(server, 1, { Command::Action(PC(server, 1), "NIDSpecial3()", 0, rabbit) });
			if (tick % 7 == 0) {
				const uint8_t junk[] = { 0x02, 0x01, 0x01, 0x80 };
				server.Submit(uint8_t(tick % 2), junk, sizeof(junk));
			}
			server.HostTick();
			Tick t { server.StateHash(), { server.View(0), server.View(1) }, {} };
			for (const auto& event : server.Events()) {
				t.events.push_back(event.bytes);
				t.events.back().push_back(uint8_t(event.seat));
			}
			out.push_back(std::move(t));
		}
	};
	std::vector<Tick> first;
	std::vector<Tick> second;
	run(first);
	run(second);
	ASSERT_EQ(first.size(), second.size());
	size_t events = 0;
	for (size_t i = 0; i < first.size(); ++i) {
		EXPECT_EQ(first[i].hash, second[i].hash) << "tick " << i + 1;
		EXPECT_EQ(first[i].views, second[i].views) << "tick " << i + 1;
		EXPECT_EQ(first[i].events, second[i].events) << "tick " << i + 1;
		EXPECT_NE(first[i].views[0], first[i].views[1]); // per seat: the seat and its ownership
		events += first[i].events.size();
	}
	EXPECT_GT(events, 0u);
}

TEST_F(ValhallaServerTest, FuzzedInputNeverReachesTheGameUnchecked)
{
	Server server;
	Start(server, TwoSeats());
	std::mt19937_64 rng(0x5EED);
	const std::vector<uint8_t> valid = Bytes({ Command::Action(PC(server, 0), "MoveToPoint([1200.950])"), Command::Action(PC(server, 0), "NIDSpecial3()", 0, Rabbit(server)), AssignSeat(PC(server, 1), 1) });

	size_t accepted = 0;
	size_t rejected = 0;
	for (int round = 0; round < 20000; ++round) {
		std::vector<uint8_t> input;
		switch (round % 4) {
			case 0:
				{
					// random bytes, random length (some over command_max)
					input.resize(rng() % 1200);
					for (uint8_t& b : input) {
						b = uint8_t(rng());
					}
					break;
				}
			case 1:
				{
					// a valid list with flipped bits
					input = valid;
					for (int flips = 1 + int(rng() % 4); flips > 0; --flips) {
						input[rng() % input.size()] ^= uint8_t(1u << (rng() % 8));
					}
					break;
				}
			case 2:
				// a valid list cut short
				input.assign(valid.begin(), valid.begin() + std::ptrdiff_t(rng() % valid.size()));
				break;
			default:
				{
					// huge counts and lengths in varints
					input = { 0xFF, 0xFF, 0xFF, 0xFF, 0x0F, 0x01, 0x00 };
					for (int i = int(rng() % 16); i > 0; --i) {
						input.push_back(uint8_t(rng() | 0x80));
					}
					break;
				}
		}
		const auto result = server.Submit(uint8_t(rng() % 3), input.data(), input.size());
		accepted += result.accepted;
		rejected += result.rejected;
		if (round % 500 == 499) server.SimTick(); // apply whatever got through, now and then
	}
	server.SimTick();
	EXPECT_GT(rejected, 15000u);
	// everything accepted passed the seat and peer checks; the game still runs and hashes
	EXPECT_EQ(server.StateHash(), ComputeStateHash(*server.GetGame()));
	SUCCEED() << accepted << " mutated commands were valid and accepted";
}

TEST_F(ValhallaServerTest, FuzzedViewsAndEventsDecodeSafely)
{
	Server server;
	Start(server, TwoSeats());
	Send(server, 0, { Command::Action(PC(server, 0), "MoveToPoint([1200.950])") });
	const uint8_t junk[] = { 0x01 };
	server.Submit(1, junk, sizeof(junk));
	server.SimTick();
	const std::vector<uint8_t> view = server.View(0);
	ASSERT_FALSE(server.Events().empty());
	const std::vector<uint8_t> event = server.Events()[0].bytes;

	std::mt19937_64 rng(0xFACE);
	for (int round = 0; round < 20000; ++round) {
		const bool isView = round % 2 == 0;
		std::vector<uint8_t> bytes = isView ? view : event;
		switch ((round / 2) % 3) {
			case 0:
				for (int flips = 1 + int(rng() % 4); flips > 0; --flips) {
					bytes[rng() % bytes.size()] ^= uint8_t(1u << (rng() % 8));
				}
				break;
			case 1:
				bytes.resize(rng() % bytes.size());
				break;
			default:
				bytes.resize(rng() % 2048);
				for (uint8_t& b : bytes) {
					b = uint8_t(rng());
				}
				break;
		}
		if (isView) {
			Valhalla::ViewData decoded;
			if (Valhalla::DecodeView(bytes.data(), bytes.size(), decoded)) {
				EXPECT_LE(decoded.areas.size(), 255u);
			}
		} else {
			Valhalla::EventData decoded;
			if (Valhalla::DecodeEvent(bytes.data(), bytes.size(), decoded)) {
				EXPECT_LE(decoded.choices.size(), bytes.size() / 6);
			}
		}
	}
	// the unmodified ones decode
	Valhalla::ViewData decodedView;
	EXPECT_TRUE(Valhalla::DecodeView(view.data(), view.size(), decodedView));
	Valhalla::EventData decodedEvent;
	EXPECT_TRUE(Valhalla::DecodeEvent(event.data(), event.size(), decodedEvent));
	EXPECT_FALSE(Valhalla::DecodeView(nullptr, 100, decodedView));
}

TEST_F(ValhallaServerTest, ViewsStayWithinViewMax)
{
	ServerConfig config = TwoSeats();
	config.viewMax = 1; // raised to the smallest view that holds a full party
	Server server;
	Start(server, config);
	EXPECT_EQ(server.Config().viewMax, Valhalla::MinViewSize);
	server.SimTick();
	EXPECT_LE(server.View(0).size(), Valhalla::MinViewSize);
	View(server, 0);
}

TEST_F(ValhallaServerTest, PauseIsASeatCommand)
{
	ServerConfig config = TwoSeats();
	config.autoUnpause = false;
	Server server;
	Start(server, config);
	Game* game = server.GetGame();
	const auto setPause = [&](uint8_t seat, bool on) {
		Command pause(CommandVerb::Pause);
		pause.ints[0] = on;
		pause.ints[1] = PF_QUIET;
		EXPECT_EQ(Send(server, seat, { pause }).accepted, 1u);
		server.SimTick();
		for (uint8_t viewer = 0; viewer < 2; ++viewer) {
			EXPECT_EQ(bool(View(server, viewer).flags & uint8_t(Valhalla::ViewFlag::Paused)), on);
		}
	};
	// the demo pauses itself when its scripts first run; a player unpauses
	server.SimTick();
	EXPECT_TRUE(View(server, 0).flags & uint8_t(Valhalla::ViewFlag::Paused));
	setPause(0, false);

	// one player pausing pauses everyone, as in the original multiplayer
	setPause(1, true);
	const uint32_t gameTime = game->GameTime;
	server.SimTick();
	server.SimTick();
	EXPECT_EQ(game->GameTime, gameTime);
	setPause(0, false);
	server.SimTick();
	EXPECT_GT(game->GameTime, gameTime);
}

// fork/VALHALLA.md "Saves": a seat's SaveGame command makes the server write a savegame folder
// after the tick and send it on the save channel; a LoadGame command loads it for everyone, the
// same way every time (two loads of one save play on with equal hashes)
TEST_F(ValhallaServerTest, SavesAndLoadsAreSessionCommands)
{
	const path_t oldSavePath = core->config.SavePath;
	const path_t root = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-vhsave-{}", getpid()));
	ASSERT_TRUE(MakeDirectories(root));
	core->config.SavePath = root;

	Server server;
	Start(server, TwoSeats());
	for (int i = 0; i < 20; ++i) {
		server.SimTick();
	}
	// refused before they reach the server: a path, a control character, a dot folder
	Command bad(CommandVerb::SaveGame);
	bad.text = "../escape";
	EXPECT_EQ(Send(server, 0, { bad }).rejected, 1u);
	bad.text = "a\nb";
	EXPECT_EQ(Send(server, 0, { bad }).rejected, 1u);
	Command badLoad(CommandVerb::LoadGame);
	badLoad.text = "..";
	EXPECT_EQ(Send(server, 1, { badLoad }).rejected, 1u);

	Command save(CommandVerb::SaveGame);
	save.text = "channel";
	ASSERT_EQ(Send(server, 1, { save }).accepted, 1u);
	server.SimTick();
	ASSERT_EQ(server.SavesDone(), 1u);

	// the folder, as the seats receive it
	std::string folder;
	std::map<std::string, std::vector<uint8_t>> files;
	for (int i = 0; i < 20 && folder.empty(); ++i) {
		for (const auto& event : SeatEvents(server, 0)) {
			if (event.type == Valhalla::EventType::SaveFile) {
				std::vector<uint8_t>& bytes = files[event.resource];
				EXPECT_EQ(event.serial, bytes.size());
				bytes.insert(bytes.end(), event.payload.begin(), event.payload.end());
			} else if (event.type == Valhalla::EventType::SaveReady) {
				EXPECT_EQ(event.kind, uint8_t(Valhalla::SaveAction::Saved));
				EXPECT_EQ(event.chunks, files.size());
				folder = event.text;
			}
		}
		if (folder.empty()) server.SimTick();
	}
	ASSERT_FALSE(folder.empty());
	EXPECT_NE(folder.find("channel"), std::string::npos);
	ASSERT_TRUE(files.count("gemrbsim.dat"));
	const path_t onDisk = PathJoin(PathJoin(root, "save"), folder);
	for (const auto& file : files) {
		std::vector<uint8_t> bytes;
		ASSERT_TRUE(SaveGameIterator::ReadSaveFile(onDisk, file.first, bytes, Valhalla::MaxSaveTransfer)) << file.first;
		EXPECT_EQ(bytes, file.second) << file.first;
	}

	// a folder that is not there is refused with an event, the game plays on
	badLoad.text = "000000099-nothing";
	ASSERT_EQ(Send(server, 0, { badLoad }).accepted, 1u);
	server.SimTick();
	server.SimTick();
	bool refused = false;
	for (const auto& event : SeatEvents(server, 0)) {
		refused |= event.type == Valhalla::EventType::CommandRejected;
	}
	EXPECT_TRUE(refused);
	EXPECT_EQ(server.LoadsDone(), 0u);

	// two loads of the save play on alike
	std::vector<uint64_t> runs[2];
	for (auto& hashes : runs) {
		Command load(CommandVerb::LoadGame);
		load.text = folder;
		ASSERT_EQ(Send(server, 1, { load }).accepted, 1u);
		const size_t loads = server.LoadsDone();
		server.SimTick();
		ASSERT_EQ(server.LoadsDone(), loads + 1);
		ASSERT_TRUE(server.Started());
		hashes.push_back(server.StateHash());
		for (int i = 0; i < 30; ++i) {
			server.SimTick();
			hashes.push_back(server.StateHash());
		}
	}
	EXPECT_EQ(runs[0], runs[1]);

	// a seat that is not there when a save loads stays out of the session, and the party member
	// the save gives it is the host's again (as when a seat leaves)
	Game* game = server.GetGame();
	ASSERT_GE(game->GetPartySize(false), 2);
	const Actor* second = game->GetPC(1, false);
	const ieDword secondID = second->GetGlobalID();
	server.SetOwner(second, 1);
	save.text = "seats";
	ASSERT_EQ(Send(server, 0, { save }).accepted, 1u);
	server.SimTick();
	std::string seatsFolder;
	for (int i = 0; i < 20 && seatsFolder.empty(); ++i) {
		for (const auto& event : SeatEvents(server, 0)) {
			if (event.type == Valhalla::EventType::SaveReady) seatsFolder = event.text;
		}
		if (seatsFolder.empty()) server.SimTick();
	}
	ASSERT_FALSE(seatsFolder.empty());
	server.SetSeatActive(1, false);
	server.SimTick();
	EXPECT_EQ(server.ActiveSeats(), 1u);
	Command load(CommandVerb::LoadGame);
	load.text = seatsFolder;
	ASSERT_EQ(Send(server, 0, { load }).accepted, 1u);
	server.SimTick();
	ASSERT_TRUE(server.Started());
	EXPECT_EQ(server.ActiveSeats(), 1u) << "seat 1 is still away";
	Valhalla::ViewData view;
	ASSERT_TRUE(Valhalla::DecodeView(server.View(0).data(), server.View(0).size(), view));
	EXPECT_EQ(view.activeSeats, 1u) << "the view says so at once";
	EXPECT_EQ(server.OwnerOf(server.GetGame()->GetActorByGlobalID(secondID)), 1) << "as saved, until the next tick";
	server.SimTick();
	server.SimTick();
	EXPECT_EQ(server.OwnerOf(server.GetGame()->GetActorByGlobalID(secondID)), 0) << "the host's";

	core->config.SavePath = oldSavePath;
}

TEST(ValhallaText, Utf16ToUtf8)
{
	EXPECT_EQ(Valhalla::ToUTF8(u"abc"), "abc");
	EXPECT_EQ(Valhalla::ToUTF8(u"é中"), "\xC3\xA9\xE4\xB8\xAD");
	EXPECT_EQ(Valhalla::ToUTF8(String(u"\U0001F600")), "\xF0\x9F\x98\x80");
	EXPECT_EQ(Valhalla::ToUTF8(String(1, char16_t(0xD800))), "\xEF\xBF\xBD"); // a lone surrogate
	EXPECT_EQ(Valhalla::ToUTF8(String(u"ab\0cd", 5)), "ab");
}

}
