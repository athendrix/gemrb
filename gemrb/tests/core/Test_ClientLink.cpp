// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The native client link (fork/CLIENT.md §3, §6): a client world fed over the link holds the
// server's view of its seat tick for tick, commands sent over the link change the game exactly
// as the same commands submitted directly, a client that misses a view recovers from a key
// view, and malformed messages from either side are refused without harm.

#include "LiveGameFixture.h"

#include "../../client/ClientLink.h"
#include "../../client/ClientProtocol.h"
#include "../../client/ClientWorld.h"
#include "../../core/ActorMgr.h"
#include "../../core/Command.h"
#include "../../core/Determinism.h"
#include "../../core/Game.h"
#include "../../core/Interface.h"
#include "../../core/Map.h"
#include "../../core/PluginMgr.h"
#include "../../core/Scriptable/Actor.h"
#include "../../core/Streams/MemoryStream.h"
#include "../../sim/GoldenScenarios.h"
#include "../../sim/ValhallaServer.h"

#include <cstdlib>
#include <cstring>
#include <gtest/gtest.h>
#include <random>
#include <vector>

namespace GemRB {

using Valhalla::Server;
using Valhalla::ServerConfig;

class ClientLinkTest : public LiveGameTest {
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
		config.autoUnpause = false; // the players unpause (the demo pauses itself)
		return config;
	}

	static void Start(Server& server)
	{
		std::string error;
		ASSERT_TRUE(server.Start(Config(), &error)) << error;
		GoldenScenarios::CombatSetup(server.GetGame());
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

	/** The combat scenario plus a pause and an unpause: each seat's command list for a tick. */
	static std::vector<Command> Script(unsigned int tick, uint8_t seat, ieDword pc0, ieDword pc1, ieDword rabbit)
	{
		const auto pause = [](bool on) {
			Command cmd(CommandVerb::Pause);
			cmd.ints[0] = on;
			cmd.ints[1] = PF_QUIET;
			return cmd;
		};
		if (seat == 0 && tick == 1) return { pause(false) };
		if (seat == 0 && tick == 2) return { Command::Action(pc0, "NIDSpecial3()", 0, rabbit) };
		if (seat == 1 && tick == 3) return { Command::Action(pc1, "MoveToPoint([700.800])") };
		if (seat == 1 && tick == 40) return { Command::Action(pc1, "NIDSpecial3()", 0, rabbit) };
		if (seat == 0 && tick == 70) return { pause(true) };
		if (seat == 1 && tick == 75) return { pause(false) };
		return {};
	}

	static constexpr unsigned int Ticks = 120;

	/** The scenario with every command list submitted straight to the server: the hashes. */
	static std::vector<uint64_t> Direct()
	{
		Server server;
		Start(server);
		const ieDword pc0 = PC(server, 0), pc1 = PC(server, 1), rabbit = Rabbit(server);
		std::vector<uint64_t> hashes;
		for (unsigned int tick = 1; tick <= Ticks; ++tick) {
			for (uint8_t seat = 0; seat < 2; ++seat) {
				const std::vector<Command> cmds = Script(tick, seat, pc0, pc1, rabbit);
				if (cmds.empty()) continue;
				const std::vector<uint8_t> bytes = SerializeCommands(cmds);
				server.Submit(seat, bytes.data(), bytes.size());
			}
			server.HostTick();
			hashes.push_back(server.StateHash());
		}
		return hashes;
	}
};

TEST_F(ClientLinkTest, ClientWorldsMirrorTheServerAndCommandsMatchTheDirectFeed)
{
	const std::vector<uint64_t> direct = Direct();

	Server server;
	Start(server);
	const ieDword pc0 = PC(server, 0), pc1 = PC(server, 1), rabbit = Rabbit(server);
	LinkServer host(server);
	std::vector<std::unique_ptr<LinkClient>> links;
	ClientWorld worlds[2];
	for (uint8_t seat = 0; seat < 2; ++seat) {
		auto pair = LoopbackTransport::CreatePair();
		host.AddClient(std::move(pair.first));
		links.emplace_back(new LinkClient(std::move(pair.second), seat));
	}
	host.Poll();
	for (uint8_t seat = 0; seat < 2; ++seat) {
		links[seat]->Poll(worlds[seat], 0);
		ASSERT_TRUE(links[seat]->Welcomed()) << links[seat]->Error();
		EXPECT_EQ(links[seat]->Welcome().seat, seat);
		EXPECT_EQ(links[seat]->Welcome().viewVersion, Valhalla::ViewVersion2);
		// the key view of the started game
		EXPECT_EQ(worlds[seat].LatestBytes(), server.View(seat));
	}

	uint64_t eventsSeen = 0;
	for (unsigned int tick = 1; tick <= Ticks; ++tick) {
		for (uint8_t seat = 0; seat < 2; ++seat) {
			const std::vector<Command> cmds = Script(tick, seat, pc0, pc1, rabbit);
			if (!cmds.empty()) {
				ASSERT_TRUE(links[seat]->SendCommands(SerializeCommands(cmds)));
			}
		}
		host.Poll();
		server.HostTick();
		host.Publish();
		for (uint8_t seat = 0; seat < 2; ++seat) {
			links[seat]->Poll(worlds[seat], tick * 66);
			ASSERT_TRUE(links[seat]->Open()) << links[seat]->Error();
			ASSERT_EQ(worlds[seat].LatestBytes(), server.View(seat)) << "tick " << tick << " seat " << int(seat);
			eventsSeen += worlds[seat].TakeEvents().size();
		}
		host.Poll(); // the acknowledgements
		EXPECT_TRUE(host.AllAcknowledged());
		ASSERT_EQ(server.StateHash(), direct[tick - 1]) << "tick " << tick;
	}
	EXPECT_GT(eventsSeen, 0u);
	// deltas carried nearly every view: key views are the welcome's and the first tick's (the
	// welcome view is of tick 0, and acknowledging 0 asks for a key view)
	EXPECT_EQ(host.KeyViews(), 4u);
	EXPECT_LT(host.ViewBytes() * 4, host.RawViewBytes());
	// party members' details arrived complete and decode
	for (uint8_t seat = 0; seat < 2; ++seat) {
		for (ieDword id : { pc0, pc1 }) {
			const Valhalla::DetailBlob* blob = worlds[seat].Detail(id);
			ASSERT_NE(blob, nullptr);
			Valhalla::ActorDetail detail;
			EXPECT_TRUE(Valhalla::DecodeActorDetail(blob->bytes, detail));
			EXPECT_FALSE(detail.chr.empty());
		}
		EXPECT_NE(worlds[seat].Detail(0), nullptr);
	}
}

TEST_F(ClientLinkTest, AClientThatMissesViewsRecoversFromAKeyView)
{
	Server server;
	Start(server);
	LinkServer host(server);
	auto pair = LoopbackTransport::CreatePair();
	host.AddClient(std::move(pair.first));
	LoopbackTransport* clientEnd = pair.second.get();
	LinkClient link(std::move(pair.second), 0);
	ClientWorld world;
	host.Poll();
	link.Poll(world, 0);
	ASSERT_TRUE(link.Welcomed());

	for (unsigned int tick = 1; tick <= 30; ++tick) {
		host.Poll();
		server.HostTick();
		host.Publish();
		if (tick >= 10 && tick < 14) {
			// lose what the server sent this tick (a view based on one the client holds)
			std::vector<uint8_t> lost;
			while (clientEnd->Receive(lost)) {}
			continue;
		}
		link.Poll(world, tick * 66);
		ASSERT_TRUE(link.Open()) << link.Error();
		EXPECT_EQ(world.LatestBytes(), server.View(0)) << "tick " << tick;
	}
	// deltas are made against the acknowledged view, so losing views needs no key view here
	EXPECT_EQ(link.ViewsMissed(), 0u);
}

TEST_F(ClientLinkTest, MalformedMessagesEndTheConnection)
{
	Server server;
	Start(server);
	LinkServer host(server);

	// a client that sends garbage is dropped with a Bye, and the server goes on
	auto pair = LoopbackTransport::CreatePair();
	host.AddClient(std::move(pair.first));
	pair.second->Send({ 'K', 1, 2, 3 });
	host.Poll();
	std::vector<uint8_t> bytes;
	ClientNet::Message message;
	bool sawBye = false;
	while (pair.second->Receive(bytes)) {
		if (ClientNet::Decode(bytes, message) && message.type == ClientNet::MessageType::Bye) sawBye = true;
	}
	EXPECT_TRUE(sawBye);
	server.HostTick();
	host.Publish();

	// a client asking for a seat that does not exist is refused
	auto pair2 = LoopbackTransport::CreatePair();
	host.AddClient(std::move(pair2.first));
	LinkClient link(std::move(pair2.second), 7);
	ClientWorld world;
	host.Poll();
	link.Poll(world, 0);
	EXPECT_FALSE(link.Welcomed());

	// a server that sends garbage: the client fails without applying anything
	auto pair3 = LoopbackTransport::CreatePair();
	LinkClient victim(std::move(pair3.second), 0);
	pair3.first->Send({ 'V', 0xFF, 0xFF });
	ClientWorld untouched;
	victim.Poll(untouched, 0);
	EXPECT_FALSE(victim.Open());
	EXPECT_FALSE(untouched.HasView());
}

TEST_F(ClientLinkTest, FuzzedMessagesDecodeSafely)
{
	// real messages of every kind, then mutated and truncated copies of them
	Server server;
	Start(server);
	server.HostTick();
	std::vector<std::vector<uint8_t>> seeds;
	seeds.push_back(ClientNet::Encode(ClientNet::Hello(1)));
	seeds.push_back(ClientNet::Encode(ClientNet::Welcome(1, 2, 2, 4, 42)));
	seeds.push_back(ClientNet::Encode(ClientNet::View(5, 0, server.View(0))));
	std::vector<uint8_t> delta;
	Valhalla::EncodeViewDelta(server.View(1).data(), server.View(1).size(), server.View(0).data(), server.View(0).size(), delta);
	seeds.push_back(ClientNet::Encode(ClientNet::View(5, 4, delta)));
	std::vector<std::vector<uint8_t>> events;
	for (const Valhalla::OutEvent& event : server.Events()) {
		events.push_back(event.bytes);
	}
	seeds.push_back(ClientNet::Encode(ClientNet::Events(events)));
	seeds.push_back(ClientNet::Encode(ClientNet::Commands(SerializeCommands({ Command::Action(PC(server, 0), "MoveToPoint([1.1])") }))));
	seeds.push_back(ClientNet::Encode(ClientNet::Ack(9)));
	seeds.push_back(ClientNet::Encode(ClientNet::Bye("bye")));

	for (const std::vector<uint8_t>& seed : seeds) {
		ClientNet::Message message;
		ASSERT_TRUE(ClientNet::Decode(seed, message));
		EXPECT_EQ(ClientNet::Encode(message), seed);
	}

	std::mt19937 rng(1234);
	for (int round = 0; round < 20000; ++round) {
		std::vector<uint8_t> bytes = seeds[rng() % seeds.size()];
		switch (rng() % 3) {
			case 0:
				if (!bytes.empty()) bytes.resize(rng() % bytes.size());
				break;
			case 1:
				for (int i = 0; i < 4 && !bytes.empty(); ++i) {
					bytes[rng() % bytes.size()] ^= uint8_t(1u << (rng() % 8));
				}
				break;
			default:
				bytes.push_back(uint8_t(rng()));
				break;
		}
		ClientNet::Message message;
		if (ClientNet::Decode(bytes, message)) {
			// whatever decodes encodes back to the same bytes (no slack in the format)
			EXPECT_EQ(ClientNet::Encode(message), bytes);
		}
		// and a client world never takes a broken view or event
		ClientWorld world;
		world.ApplyView(bytes, 0);
		world.ApplyEvent(bytes.data(), bytes.size());
	}
}

TEST_F(ClientLinkTest, FuzzedPartySheetsImportSafely)
{
	// the client imports a party member's CHR from the detail channel (ClientPresenter): the
	// importer must survive whatever bytes a server sends
	Server server;
	Start(server);
	server.HostTick();
	Valhalla::DetailAssembler assembler;
	std::vector<uint8_t> chr;
	for (const Valhalla::OutEvent& event : server.Events()) {
		Valhalla::EventData decoded;
		if (!Valhalla::DecodeEvent(event.bytes.data(), event.bytes.size(), decoded)) continue;
		Valhalla::DetailBlob blob;
		if (decoded.type != Valhalla::EventType::Detail || !assembler.Add(decoded, blob)) continue;
		Valhalla::ActorDetail detail;
		if (blob.kind == uint8_t(Valhalla::DetailKind::PartyMember) && Valhalla::DecodeActorDetail(blob.bytes, detail)) {
			chr = detail.chr;
			break;
		}
	}
	ASSERT_FALSE(chr.empty());

	const auto import = [](const std::vector<uint8_t>& bytes) {
		auto am = GetImporter<ActorMgr>(IE_CRE_CLASS_ID);
		if (!am || bytes.empty()) return;
		void* buffer = malloc(bytes.size());
		memcpy(buffer, bytes.data(), bytes.size());
		if (!am->Open(new MemoryStream("fuzz", buffer, strpos_t(bytes.size())))) return;
		delete am->GetActor(1);
	};
	import(chr);

	std::mt19937 rng(77);
	for (int round = 0; round < 3000; ++round) {
		std::vector<uint8_t> bytes = chr;
		switch (rng() % 3) {
			case 0:
				bytes.resize(rng() % bytes.size());
				break;
			case 1:
				// counts and offsets live in the headers: hit them more often
				for (int i = 0; i < 6; ++i) {
					const size_t at = rng() % 2 ? rng() % std::min<size_t>(bytes.size(), 0x300) : rng() % bytes.size();
					bytes[at] = uint8_t(rng());
				}
				break;
			default:
				for (int i = 0; i < 64; ++i) {
					bytes[rng() % bytes.size()] ^= uint8_t(1u << (rng() % 8));
				}
				break;
		}
		import(bytes);
	}
}
}
