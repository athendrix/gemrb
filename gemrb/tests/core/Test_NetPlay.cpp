// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The lockstep multiplayer prototype (fork/NETPLAY.md): protocol messages, transports, the
// session's gate and desync detection on a toy simulation in one process, and two GemRB
// processes playing the demo game in lockstep over TCP.

#include "../../core/Net/NetMessage.h"
#include "../../core/Net/NetPlay.h"
#include "../../core/Net/NetSession.h"
#include "../../core/Net/NetTransport.h"
#include "../../core/Net/SocketTransport.h"

#include <algorithm>
#include <chrono>
#include <gtest/gtest.h>
#include <thread>

namespace GemRB {

// --- messages ------------------------------------------------------------------------------

static std::vector<NetMessage> SampleMessages()
{
	Command move = Command::Action(10001, "MoveToPoint([1200.950])");
	move.tick = 77;
	move.seat = 1;
	move.sequence = 3;
	Command stop(CommandVerb::Stop);
	stop.tick = 77;
	stop.seat = 1;
	stop.sequence = 4;
	return {
		NetMessage::Hello(NetAnySeat),
		NetMessage::Welcome(1, 2, 1234, 0x0123456789ABCDEFULL, 4, 15),
		NetMessage::TickCommands(77, 1, { move, stop }),
		NetMessage::TickCommands(78, 1, {}),
		NetMessage::Hash(90, 0, 0xFEDCBA9876543210ULL),
		NetMessage::HashSections(90, 0, { { "game/core", 1 }, { "map AR0001/actor 0 PC/core", 2 } }),
		NetMessage::Bye("done"),
	};
}

static bool SameMessage(const NetMessage& a, const NetMessage& b)
{
	if (a.sections.size() != b.sections.size()) return false;
	for (size_t i = 0; i < a.sections.size(); ++i) {
		if (a.sections[i].name != b.sections[i].name || a.sections[i].hash != b.sections[i].hash) return false;
	}
	return a.type == b.type && a.version == b.version && a.seat == b.seat && a.seats == b.seats && a.seed == b.seed &&
		a.inputDelay == b.inputDelay && a.hashEvery == b.hashEvery && a.tick == b.tick && a.commands == b.commands &&
		a.hash == b.hash && a.reason == b.reason;
}

TEST(NetMessage, RoundTrips)
{
	for (const NetMessage& msg : SampleMessages()) {
		std::vector<uint8_t> bytes = EncodeNetMessage(msg);
		NetMessage back;
		ASSERT_TRUE(DecodeNetMessage(bytes, back)) << NetMessageTypeName(msg.type);
		EXPECT_TRUE(SameMessage(back, msg)) << NetMessageTypeName(msg.type);
	}
}

TEST(NetMessage, RejectsMalformedInput)
{
	for (const NetMessage& msg : SampleMessages()) {
		std::vector<uint8_t> bytes = EncodeNetMessage(msg);
		// every truncation and any trailing byte fails
		for (size_t length = 0; length < bytes.size(); ++length) {
			NetMessage back;
			EXPECT_FALSE(DecodeNetMessage(std::vector<uint8_t>(bytes.begin(), bytes.begin() + length), back))
				<< NetMessageTypeName(msg.type) << " cut to " << length;
		}
		bytes.push_back(0);
		NetMessage back;
		EXPECT_FALSE(DecodeNetMessage(bytes, back)) << NetMessageTypeName(msg.type);
	}
	NetMessage back;
	EXPECT_FALSE(DecodeNetMessage({ 0 }, back)); // type None
	EXPECT_FALSE(DecodeNetMessage({ uint8_t(NetMessageType::Count) }, back)); // unknown type
	// a wrong magic
	std::vector<uint8_t> hello = EncodeNetMessage(NetMessage::Hello(0));
	hello[1] ^= 0xFF;
	EXPECT_FALSE(DecodeNetMessage(hello, back));
	// 4 billion sections in a few bytes
	EXPECT_FALSE(DecodeNetMessage({ uint8_t(NetMessageType::HashSections), 0, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF }, back));
	// a command list longer than the message
	EXPECT_FALSE(DecodeNetMessage({ uint8_t(NetMessageType::TickCommands), 0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0 }, back));
	// a reason longer than allowed
	std::vector<uint8_t> bye = EncodeNetMessage(NetMessage::Bye(std::string(NetMaxReason + 10, 'x')));
	ASSERT_TRUE(DecodeNetMessage(bye, back)); // the encoder cuts it
	EXPECT_EQ(back.reason.size(), NetMaxReason);
	bye[1] = 0xFF;
	bye[2] = 0xFF;
	EXPECT_FALSE(DecodeNetMessage(bye, back));
}

TEST(NetPlay, ParsesAddresses)
{
	std::string host;
	uint16_t port = 0;
	EXPECT_TRUE(NetPlay::ParseAddress("127.0.0.1:5000", host, port));
	EXPECT_EQ(host, "127.0.0.1");
	EXPECT_EQ(port, 5000);
	EXPECT_TRUE(NetPlay::ParseAddress("[::1]:65535", host, port));
	EXPECT_EQ(host, "::1");
	EXPECT_EQ(port, 65535);
	EXPECT_FALSE(NetPlay::ParseAddress("localhost", host, port));
	EXPECT_FALSE(NetPlay::ParseAddress("localhost:", host, port));
	EXPECT_FALSE(NetPlay::ParseAddress(":5000", host, port));
	EXPECT_FALSE(NetPlay::ParseAddress("localhost:0", host, port));
	EXPECT_FALSE(NetPlay::ParseAddress("localhost:65536", host, port));
	EXPECT_FALSE(NetPlay::ParseAddress("localhost:50x", host, port));
}

// --- transports ----------------------------------------------------------------------------

TEST(NetTransport, ChaosDelaysAndReorders)
{
	auto pair = LoopbackTransport::CreatePair();
	uint64_t now = 0;
	ChaosTransport chaos(std::move(pair.second), 7, 0, 20, [&now]() { return now; });
	for (uint8_t i = 0; i < 100; ++i) {
		ASSERT_TRUE(pair.first->Send({ i }));
	}
	std::vector<uint8_t> got;
	std::vector<uint8_t> message;
	chaos.Pump();
	for (now = 0; now <= 20; ++now) {
		while (chaos.Receive(message)) {
			got.push_back(message[0]);
		}
	}
	ASSERT_EQ(got.size(), 100u); // nothing lost
	EXPECT_GT(chaos.Reordered(), 10u);
	std::sort(got.begin(), got.end());
	for (uint8_t i = 0; i < 100; ++i) {
		EXPECT_EQ(got[i], i);
	}
}

static bool WaitFor(const std::function<bool()>& done, int milliseconds = 5000)
{
	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
	while (!done()) {
		if (std::chrono::steady_clock::now() > deadline) return false;
		std::this_thread::sleep_for(std::chrono::microseconds(200));
	}
	return true;
}

TEST(NetTransport, SocketsCarryFramedMessages)
{
	std::string error;
	auto listener = SocketListener::Listen(0, error, true);
	ASSERT_TRUE(listener) << error;
	ASSERT_NE(listener->Port(), 0);
	auto client = SocketTransport::Connect("127.0.0.1", listener->Port(), error);
	ASSERT_TRUE(client) << error;
	std::unique_ptr<NetTransport> server;
	ASSERT_TRUE(WaitFor([&]() {
		client->Pump();
		server = listener->Accept();
		return server != nullptr;
	}));

	// small and large messages, both ways, in order
	std::vector<uint8_t> big(300000);
	for (size_t i = 0; i < big.size(); ++i) {
		big[i] = uint8_t(i * 31);
	}
	ASSERT_TRUE(client->Send({ 1, 2, 3 }));
	ASSERT_TRUE(client->Send(big));
	ASSERT_TRUE(client->Send({}));
	ASSERT_TRUE(server->Send({ 9 }));
	EXPECT_FALSE(client->Send(std::vector<uint8_t>(NetMaxMessageSize + 1))); // too big to send

	std::vector<std::vector<uint8_t>> atServer;
	std::vector<uint8_t> message;
	ASSERT_TRUE(WaitFor([&]() {
		client->Pump();
		while (server->Receive(message)) atServer.push_back(message);
		return atServer.size() == 3;
	}));
	EXPECT_EQ(atServer[0], (std::vector<uint8_t> { 1, 2, 3 }));
	EXPECT_EQ(atServer[1], big);
	EXPECT_TRUE(atServer[2].empty());
	ASSERT_TRUE(WaitFor([&]() { return client->Receive(message); }));
	EXPECT_EQ(message, (std::vector<uint8_t> { 9 }));

	// closing is seen by the other side, after what was sent before
	ASSERT_TRUE(server->Send({ 4 }));
	server->Pump();
	server->Close();
	ASSERT_TRUE(WaitFor([&]() { return client->Receive(message) || !client->IsOpen(); }));
	EXPECT_EQ(message, (std::vector<uint8_t> { 4 }));
	ASSERT_TRUE(WaitFor([&]() {
		client->Pump();
		return !client->IsOpen();
	}));
	EXPECT_FALSE(client->Send({ 5 }));
}

TEST(NetTransport, ConnectingToNobodyFails)
{
	std::string error;
	uint16_t port;
	{
		// a port that was free a moment ago
		auto listener = SocketListener::Listen(0, error, true);
		ASSERT_TRUE(listener) << error;
		port = listener->Port();
	}
	auto client = SocketTransport::Connect("127.0.0.1", port, error);
	if (!client) return; // refused at once
	EXPECT_TRUE(WaitFor([&]() {
		client->Pump();
		return !client->IsOpen();
	}));
	EXPECT_FALSE(client->Error().empty());
}

// --- the session on a toy simulation -------------------------------------------------------

/**
 * A stand-in for the game: a 64-bit state that every applied command and every tick mixes
 * into, order dependent, so any difference in which commands apply at which tick or in which
 * order shows in the hash.
 */
class ToySimulation : public LockstepSimulation {
public:
	explicit ToySimulation(uint32_t firstTick)
		: next(firstTick) {}

	uint32_t NextTick() const override { return next; }
	void SetLocalSeat(uint8_t seat, unsigned int delay) override
	{
		localSeat = seat;
		inputDelay = delay;
	}
	std::vector<Command> LocalCommands(uint32_t tick) const override
	{
		std::vector<Command> local;
		for (const Command& cmd : pending) {
			if (cmd.tick == tick && cmd.seat == localSeat) local.push_back(cmd);
		}
		return local;
	}
	bool InsertCommand(const Command& cmd) override
	{
		if (cmd.tick < next) return false;
		auto it = std::upper_bound(pending.begin(), pending.end(), cmd, [](const Command& a, const Command& b) {
			return a.AppliesBefore(b);
		});
		pending.insert(it, cmd);
		return true;
	}
	uint64_t StateHash(std::vector<StateHashSection>* sections) const override
	{
		if (sections) {
			sections->push_back({ "toy/value", value });
			sections->push_back({ "toy/tick", next });
		}
		return value * 31 + next;
	}

	/** Player input between ticks, stamped like Game::SubmitCommand(). */
	void Submit(int32_t argument)
	{
		Command cmd(CommandVerb::Stop);
		cmd.tick = next + inputDelay;
		cmd.seat = localSeat;
		cmd.sequence = sequence++;
		cmd.ints[0] = argument;
		InsertCommand(cmd);
		++submitted;
	}

	void Step()
	{
		while (!pending.empty() && pending.front().tick <= next) {
			const Command& cmd = pending.front();
			if (cmd.tick < next) ++late;
			value = (value ^ (uint64_t(cmd.seat) << 56 ^ uint64_t(cmd.sequence) << 24 ^ uint32_t(cmd.ints[0]))) * 0x100000001B3ULL;
			++applied;
			pending.erase(pending.begin());
		}
		value = (value ^ next) * 0x100000001B3ULL;
		++next;
	}

	uint64_t value = 0xCBF29CE484222325ULL;
	unsigned int applied = 0;
	unsigned int submitted = 0;
	unsigned int late = 0;

private:
	uint32_t next;
	uint8_t localSeat = 0;
	unsigned int inputDelay = 0;
	uint32_t sequence = 0;
	std::vector<Command> pending;
};

struct ToyPeer {
	std::unique_ptr<NetSession> session;
	ToySimulation sim { 100 };
	uint64_t inputRng;
};

/**
 * Two toy peers over the given transports: handshake, then both play until tick `until` with
 * random input (one command every few ticks), stepping only when the gate allows. divergeAt
 * flips a bit of peer B's state after that tick. clock advances the chaos transports' clock.
 */
static void RunToyLockstep(ToyPeer& a, ToyPeer& b, uint32_t until, uint32_t divergeAt, const std::function<void()>& clock)
{
	ASSERT_TRUE(WaitFor([&]() {
		clock();
		a.session->Poll();
		b.session->Poll();
		return a.session->GetState() == NetSession::State::Ready && b.session->GetState() == NetSession::State::Ready;
	}));
	ASSERT_TRUE(a.session->Attach(a.sim));
	ASSERT_TRUE(b.session->Attach(b.sim));

	auto play = [&](ToyPeer& peer, bool diverge) {
		if (peer.sim.NextTick() >= until || !peer.session->ReadyForTick()) return;
		peer.sim.Step();
		peer.session->TickDone();
		if (diverge && peer.sim.NextTick() == divergeAt) peer.sim.value ^= 1;
		peer.inputRng = peer.inputRng * 6364136223846793005ULL + 1442695040888963407ULL;
		if ((peer.inputRng >> 33) % 3 == 0) peer.sim.Submit(int32_t(peer.inputRng >> 40));
	};
	auto stopped = [](const ToyPeer& peer) {
		return peer.session->GetState() != NetSession::State::Running;
	};
	EXPECT_TRUE(WaitFor([&]() {
		clock();
		play(a, false);
		play(b, true);
		bool doneA = a.sim.NextTick() >= until || stopped(a);
		bool doneB = b.sim.NextTick() >= until || stopped(b);
		return doneA && doneB;
	},
			    60000))
		<< "stuck at ticks " << a.sim.NextTick() << " and " << b.sim.NextTick();

	// the last checkpoints (or, after a desync, the sections) still travel
	EXPECT_TRUE(WaitFor([&]() {
		clock();
		a.session->Poll();
		b.session->Poll();
		if (stopped(a) || stopped(b)) {
			return !a.session->DivergedSections().empty() && !b.session->DivergedSections().empty();
		}
		return a.session->HashesConfirmed() && b.session->HashesConfirmed();
	}));
}

static void ConnectToyPeers(ToyPeer& a, ToyPeer& b, std::unique_ptr<NetTransport> toB, std::unique_ptr<NetTransport> toA, unsigned int delay, unsigned int hashEvery)
{
	NetSessionConfig config;
	config.inputDelay = delay;
	config.hashEvery = hashEvery;
	config.seed = 1234;
	a.session = NetSession::Host(config);
	a.session->AddPeer(std::move(toB));
	NetSessionConfig joinConfig; // the joiner's own settings do not matter
	b.session = NetSession::Join(joinConfig, std::move(toA));
	a.inputRng = 1;
	b.inputRng = 2;
}

TEST(NetSession, LoopbackPeersStayInLockstepThroughDelaysAndReordering)
{
	auto pair = LoopbackTransport::CreatePair();
	uint64_t now = 0;
	auto clock = [&now]() { return now; };
	// both directions delay every message by 0-12 clock steps: later messages overtake
	auto chaosA = std::make_unique<ChaosTransport>(std::move(pair.first), 11, 0, 12, clock);
	auto chaosB = std::make_unique<ChaosTransport>(std::move(pair.second), 22, 0, 12, clock);
	const ChaosTransport* atA = chaosA.get();
	const ChaosTransport* atB = chaosB.get();
	ToyPeer a;
	ToyPeer b;
	ConnectToyPeers(a, b, std::move(chaosA), std::move(chaosB), 3, 10);
	bool welcomed = false;
	b.session->onWelcome = [&welcomed](NetSession& session) {
		welcomed = true;
		EXPECT_EQ(session.Seed(), 1234u);
		EXPECT_EQ(session.InputDelay(), 3u);
		EXPECT_EQ(session.HashEvery(), 10u);
	};

	RunToyLockstep(a, b, 700, 0, [&now]() { ++now; });
	EXPECT_TRUE(welcomed);
	EXPECT_EQ(a.session->Seat(), 0);
	EXPECT_EQ(b.session->Seat(), 1);
	EXPECT_EQ(a.session->GetState(), NetSession::State::Running) << a.session->StopReason();
	EXPECT_EQ(b.session->GetState(), NetSession::State::Running) << b.session->StopReason();
	EXPECT_EQ(a.sim.NextTick(), 700u);
	EXPECT_EQ(b.sim.NextTick(), 700u);
	EXPECT_EQ(a.sim.value, b.sim.value);
	// the start and every 10th tick up to 700
	EXPECT_EQ(a.session->ConfirmedCheckpoints(), 61u);
	EXPECT_EQ(b.session->ConfirmedCheckpoints(), 61u);
	// every command of both seats applied on both peers, none after its tick
	EXPECT_GT(a.sim.submitted, 100u);
	EXPECT_GT(b.sim.submitted, 100u);
	EXPECT_EQ(a.sim.applied, b.sim.applied);
	EXPECT_GE(a.sim.applied + 2 * 3, a.sim.submitted + b.sim.submitted); // the last D ticks' may be unapplied
	EXPECT_EQ(a.sim.late + b.sim.late, 0u);
	EXPECT_GT(atA->Reordered(), 20u);
	EXPECT_GT(atB->Reordered(), 20u);

	a.session->Leave("done");
	for (int step = 0; step <= 12; ++step) { // through the chaos delay
		++now;
		b.session->Poll();
	}
	EXPECT_EQ(b.session->GetState(), NetSession::State::Closed);
	EXPECT_TRUE(b.session->PeersLeft());
}

TEST(NetSession, DetectsADesyncWithTheDifferingSection)
{
	auto pair = LoopbackTransport::CreatePair();
	uint64_t now = 0;
	auto clock = [&now]() { return now; };
	ToyPeer a;
	ToyPeer b;
	ConnectToyPeers(a, b, std::make_unique<ChaosTransport>(std::move(pair.first), 3, 0, 8, clock),
			std::make_unique<ChaosTransport>(std::move(pair.second), 4, 0, 8, clock), 4, 10);

	RunToyLockstep(a, b, 700, 305, [&now]() { ++now; });
	for (const ToyPeer* peer : { &a, &b }) {
		EXPECT_EQ(peer->session->GetState(), NetSession::State::Desynced);
		// the first checkpoint after the change
		EXPECT_EQ(peer->session->DesyncTick(), 310u);
		EXPECT_EQ(peer->session->DivergedSections(), std::vector<std::string> { "toy/value" });
		// stopped there: at most the input delay further
		EXPECT_LE(peer->sim.NextTick(), 310u + 4u);
	}
	EXPECT_EQ(a.session->ConfirmedCheckpoints(), 21u); // 100 to 300
}

TEST(NetSession, SocketPeersStayInLockstep)
{
	std::string error;
	auto listener = SocketListener::Listen(0, error, true);
	ASSERT_TRUE(listener) << error;
	auto client = SocketTransport::Connect("127.0.0.1", listener->Port(), error);
	ASSERT_TRUE(client) << error;
	ToyPeer a;
	ToyPeer b;
	NetSessionConfig config;
	config.inputDelay = 2;
	config.hashEvery = 5;
	a.session = NetSession::Host(config);
	a.session->SetListener(std::move(listener));
	// real time, 0-3 ms per message on the joiner's side
	b.session = NetSession::Join(NetSessionConfig(), std::make_unique<ChaosTransport>(std::move(client), 5, 0, 3));
	a.inputRng = 3;
	b.inputRng = 4;

	RunToyLockstep(a, b, 400, 0, []() {});
	EXPECT_EQ(a.session->GetState(), NetSession::State::Running) << a.session->StopReason();
	EXPECT_EQ(b.session->GetState(), NetSession::State::Running) << b.session->StopReason();
	EXPECT_EQ(a.sim.value, b.sim.value);
	EXPECT_EQ(a.session->ConfirmedCheckpoints(), 61u);

	b.session->Leave("done");
	EXPECT_TRUE(WaitFor([&]() {
		a.session->Poll();
		return a.session->PeersLeft();
	}));
	EXPECT_EQ(a.session->GetState(), NetSession::State::Closed);
}

TEST(NetSession, RejectsCommandsForAnotherSeat)
{
	auto pair = LoopbackTransport::CreatePair();
	auto host = NetSession::Host(NetSessionConfig());
	host->AddPeer(std::move(pair.first));
	NetTransport& rogue = *pair.second;

	rogue.Send(EncodeNetMessage(NetMessage::Hello(NetAnySeat)));
	host->Poll();
	std::vector<uint8_t> bytes;
	NetMessage welcome;
	ASSERT_TRUE(rogue.Receive(bytes));
	ASSERT_TRUE(DecodeNetMessage(bytes, welcome));
	ASSERT_EQ(welcome.type, NetMessageType::Welcome);
	ASSERT_EQ(welcome.seat, 1);
	EXPECT_EQ(host->GetState(), NetSession::State::Ready);

	// the commands claim the host's seat
	Command forged(CommandVerb::Stop);
	forged.tick = 5;
	forged.seat = 0;
	rogue.Send(EncodeNetMessage(NetMessage::TickCommands(5, 1, { forged })));
	host->Poll();
	EXPECT_EQ(host->GetState(), NetSession::State::Closed);
	EXPECT_NE(host->StopReason().find("another tick or seat"), std::string::npos) << host->StopReason();
}

TEST(NetSession, RejectsGarbageAndAThirdPeer)
{
	auto first = LoopbackTransport::CreatePair();
	auto second = LoopbackTransport::CreatePair();
	auto third = LoopbackTransport::CreatePair();
	auto host = NetSession::Host(NetSessionConfig());
	host->AddPeer(std::move(first.first));
	host->AddPeer(std::move(second.first));
	host->AddPeer(std::move(third.first));

	first.second->Send(EncodeNetMessage(NetMessage::Hello(NetAnySeat)));
	second.second->Send(EncodeNetMessage(NetMessage::Hello(NetAnySeat)));
	third.second->Send({ 0xDE, 0xAD });
	host->Poll();
	EXPECT_EQ(host->GetState(), NetSession::State::Ready);

	std::vector<uint8_t> bytes;
	NetMessage msg;
	ASSERT_TRUE(second.second->Receive(bytes));
	ASSERT_TRUE(DecodeNetMessage(bytes, msg));
	EXPECT_EQ(msg.type, NetMessageType::Bye);
	EXPECT_EQ(msg.reason, "the session is full");
	EXPECT_FALSE(second.second->IsOpen());
}

}

// FIXME: remove once fixed, this is excluding non-linux build bots (as the other live tests)
#if defined(USE_OPENGL_BACKEND) || (!defined(__APPLE__) && !defined(WIN32))

	#include "DeterminismHarness.h"

	#include "../../core/Determinism.h"
	#include "../../includes/ie_stats.h"

	#include <cstdlib>
	#include <spawn.h>
	#include <sys/wait.h>
	#include <unistd.h>

extern char** environ;

namespace GemRB {

/**
 * Two GemRB processes play the demo in lockstep. The engine is a process-wide singleton (core,
 * gamedata, the global ID counter, the GlobalTimer, the world map, the cache directory), so two
 * Games cannot run side by side in one process; the test process is the host and starts itself
 * again as the joiner (the DISABLED_ test below, selected by name), each with its own cache
 * directory, talking TCP over 127.0.0.1 with random delays and reordering on both ends.
 */
class NetPlayGameTest : public LiveGameTest {
public:
	static constexpr const char* PeerVariable = "GEMRB_NETPLAY_PEER";

	static void SetUpTestSuite()
	{
		// the joiner keeps out of the host's cache directory (LoadDemoGame() empties it)
		bool peer = std::getenv(PeerVariable) != nullptr;
		StartEngine({ { "CachePath", peer ? "Cache-netpeer" : "Cache-nethost" } });
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
	}

	static void TearDownTestSuite()
	{
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		LiveGameTest::TearDownTestSuite();
	}

	struct PeerResult {
		NetSession::State state = NetSession::State::Connecting;
		std::string reason;
		uint32_t ticks = 0;
		unsigned int confirmed = 0;
		bool hashesConfirmed = false;
		uint32_t desyncTick = 0;
		uint32_t divergedAt = 0;
		std::vector<std::string> diverged;
		int rabbitHP[2] = { -1, -1 };
	};

	// MaxJitter: ms per message, each direction
	enum : unsigned int { Ticks = 300,
			      InputDelay = 4,
			      HashEvery = 15,
			      MaxJitter = 15 };

	static Actor* Rabbit(Game* game)
	{
		return game->GetCurrentArea()->GetActor(ieVariable("rabbit1"), 0);
	}

	/**
	 * One peer's run: wait for the other seat, load the demo, then 300 ticks through the gate.
	 * The host (seat 0) moves the first party member; the joiner (seat 1) moves the second and
	 * sends it at a rabbit. With divergeAt, the joiner changes a stat of the second party member
	 * outside any command after that tick.
	 */
	static PeerResult RunPeer(NetSession& session, unsigned int divergeAt)
	{
		PeerResult result;
		auto stopped = [&session]() {
			return session.GetState() == NetSession::State::Desynced || session.GetState() == NetSession::State::Closed;
		};
		if (!WaitFor([&]() {
			    session.Poll();
			    return session.GetState() == NetSession::State::Ready || stopped();
		    },
			     60000) ||
		    stopped()) {
			ADD_FAILURE() << "no peer: " << session.StopReason();
			return result;
		}

		Game* game = DeterminismHarness::LoadDemoGame();
		if (!game) {
			ADD_FAILURE() << "could not load the demo game";
			return result;
		}
		// as in the determinism tests' combat scenario
		int n = 0;
		for (Actor* actor : game->GetCurrentArea()->GetAllActors()) {
			if (actor->InParty || !actor->GetScriptName().IsEmpty()) continue;
			actor->SetScriptName(ieVariable(fmt::format("rabbit{}", ++n)));
		}
		for (int i = 0; i < game->GetPartySize(false); ++i) {
			game->GetPC(i, false)->SetBase(IE_TOHIT, 0);
		}
		result.rabbitHP[0] = int(Rabbit(game)->GetBase(IE_HITPOINTS));

		GameSimulation sim(*game);
		if (!session.Attach(sim)) {
			ADD_FAILURE() << "could not attach: " << session.StopReason();
			return result;
		}
		const bool host = session.Seat() == NetSession::HostSeat;
		// a session queues everything, even GUI commands that apply at once in a local game
		EXPECT_TRUE(game->GetCommandQueue().networked);
		EXPECT_FALSE(game->GetCommandQueue().AppliesAtOnce());
		Actor* pc0 = game->GetPC(0, false);
		Actor* pc1 = game->GetPC(1, false);
		const ieDword rabbit = Rabbit(game)->GetGlobalID();

		for (unsigned int tick = 1; tick <= Ticks; ++tick) {
			// local input between ticks, as the GUI submits it (stamped tick + D for this seat)
			if (host && tick == 3) game->SubmitCommand(Command::Action(pc0->GetGlobalID(), "MoveToPoint([1200.950])"));
			if (host && tick == 120) game->SubmitCommand(Command::Action(pc0->GetGlobalID(), "MoveToPoint([900.760])"));
			if (!host && tick == 5) game->SubmitCommand(Command::Action(pc1->GetGlobalID(), "MoveToPoint([700.800])"));
			if (!host && tick == 40) game->SubmitCommand(Command::Action(pc1->GetGlobalID(), "NIDSpecial3()", 0, rabbit));

			if (!WaitFor([&]() { return session.ReadyForTick() || stopped(); }, 30000)) {
				ADD_FAILURE() << "stuck before tick " << tick;
				break;
			}
			if (stopped()) break;
			DeterminismHarness::Tick(game);
			session.TickDone();
			result.ticks = tick;
			if (divergeAt && tick == divergeAt && !host) {
				pc1->SetBase(IE_LUCK, pc1->GetBase(IE_LUCK) + 1);
				result.divergedAt = game->RealTime;
			}
		}
		result.rabbitHP[1] = int(Rabbit(game)->GetBase(IE_HITPOINTS));

		// the state the run ended in; the other side may say Bye once it is done, which is fine
		result.state = session.GetState();
		result.reason = session.StopReason();
		// the last hashes (read also after the other side's Bye), or after a desync both sides'
		// sections, still travel
		WaitFor([&]() {
			session.Poll();
			if (session.GetState() == NetSession::State::Desynced) return !session.DivergedSections().empty();
			return session.HashesConfirmed() || session.StopReason().find("lost") != std::string::npos;
		},
			30000);
		result.hashesConfirmed = session.HashesConfirmed();
		result.confirmed = session.ConfirmedCheckpoints();
		result.desyncTick = session.DesyncTick();
		result.diverged = session.DivergedSections();

		// and wait for the other side's Bye, so neither closes the connection while the other still reads
		session.Leave("done");
		WaitFor([&]() {
			session.Poll();
			return session.PeersLeft();
		},
			30000);
		return result;
	}

	static void ExpectLockstep(const PeerResult& result)
	{
		EXPECT_EQ(result.state, NetSession::State::Running) << result.reason;
		EXPECT_EQ(result.ticks, Ticks);
		// the starting state and every 15th tick
		EXPECT_TRUE(result.hashesConfirmed);
		EXPECT_GE(result.confirmed, Ticks / HashEvery);
		// the joiner's attack landed: the run did something worth comparing
		EXPECT_LT(result.rabbitHP[1], result.rabbitHP[0]);
	}

	static void ExpectDesync(const PeerResult& result)
	{
		EXPECT_EQ(result.state, NetSession::State::Desynced) << result.reason;
		EXPECT_GT(result.desyncTick, 0u);
		bool actorCore = false;
		for (const std::string& section : result.diverged) {
			if (section.rfind("map ", 0) == 0 && section.find("/actor ") != std::string::npos &&
			    section.size() >= 5 && section.compare(section.size() - 5, 5, "/core") == 0) {
				actorCore = true;
			}
		}
		std::string all;
		for (const std::string& section : result.diverged) {
			all += "\n  " + section;
		}
		EXPECT_TRUE(actorCore) << "differing sections:" << all;
	}

	/** Hosts on 127.0.0.1 and runs this test binary again as the joiner. */
	static void RunHostAgainstChild(unsigned int divergeAt, PeerResult& result, int& childStatus)
	{
		std::string error;
		auto listener = SocketListener::Listen(0, error, true);
		ASSERT_TRUE(listener) << error;
		uint16_t port = listener->Port();

		NetSessionConfig config;
		config.inputDelay = InputDelay;
		config.hashEvery = HashEvery;
		config.seed = Determinism::DefaultSeed;
		auto session = NetSession::Host(config);
		session->SetListener(std::make_unique<ChaosListener>(std::move(listener)));

		std::string peerSetting = std::string(PeerVariable) + "=" + std::to_string(port) + " " + std::to_string(divergeAt);
		std::vector<char*> env;
		for (char** var = environ; *var; ++var) {
			if (std::string(*var).rfind(std::string(PeerVariable) + "=", 0) != 0) env.push_back(*var);
		}
		env.push_back(&peerSetting[0]);
		env.push_back(nullptr);
		std::string filter = "--gtest_filter=NetPlayGameTest.DISABLED_Peer";
		std::string disabled = "--gtest_also_run_disabled_tests";
		std::string self = "/proc/self/exe";
		char* argv[] = { &self[0], &filter[0], &disabled[0], nullptr };
		pid_t child = 0;
		ASSERT_EQ(posix_spawn(&child, "/proc/self/exe", nullptr, nullptr, argv, env.data()), 0);

		result = RunPeer(*session, divergeAt);
		session.reset();
		ASSERT_EQ(waitpid(child, &childStatus, 0), child);
	}

	/** Wraps every accepted connection in a ChaosTransport. */
	class ChaosListener : public NetListener {
	public:
		explicit ChaosListener(std::unique_ptr<SocketListener> inner)
			: inner(std::move(inner)) {}
		std::unique_ptr<NetTransport> Accept() override
		{
			auto transport = inner->Accept();
			if (!transport) return nullptr;
			return std::make_unique<ChaosTransport>(std::move(transport), 0xA11CE, 0, MaxJitter);
		}

	private:
		std::unique_ptr<SocketListener> inner;
	};
};

TEST_F(NetPlayGameTest, TwoProcessesStayInLockstep)
{
	PeerResult host;
	int childStatus = -1;
	RunHostAgainstChild(0, host, childStatus);
	ExpectLockstep(host);
	EXPECT_TRUE(WIFEXITED(childStatus) && WEXITSTATUS(childStatus) == 0) << "the joining process failed: " << childStatus;
}

TEST_F(NetPlayGameTest, TwoProcessesDetectADesync)
{
	PeerResult host;
	int childStatus = -1;
	RunHostAgainstChild(100, host, childStatus);
	ExpectDesync(host);
	// stopped soon after the change, well before the end
	EXPECT_LT(host.ticks, 100u + HashEvery + InputDelay + 1);
	EXPECT_TRUE(WIFEXITED(childStatus) && WEXITSTATUS(childStatus) == 0) << "the joining process failed: " << childStatus;
}

// the joining process of the tests above (started by them, never on its own)
TEST_F(NetPlayGameTest, DISABLED_Peer)
{
	const char* setting = std::getenv(PeerVariable);
	ASSERT_NE(setting, nullptr) << "started by TwoProcesses* only";
	unsigned int port = 0;
	unsigned int divergeAt = 0;
	ASSERT_EQ(sscanf(setting, "%u %u", &port, &divergeAt), 2);

	std::string error;
	auto transport = SocketTransport::Connect("127.0.0.1", uint16_t(port), error);
	ASSERT_TRUE(transport) << error;
	NetSessionConfig config;
	auto session = NetSession::Join(config, std::make_unique<ChaosTransport>(std::move(transport), 0xB0B, 0, MaxJitter));
	session->onWelcome = [](NetSession& welcomed) {
		core->SetDeterministicMode(true, welcomed.Seed());
	};
	PeerResult result = RunPeer(*session, divergeAt);
	if (divergeAt) {
		ExpectDesync(result);
		EXPECT_GT(result.desyncTick, result.divergedAt - 1);
		EXPECT_LE(result.desyncTick, result.divergedAt + HashEvery);
	} else {
		ExpectLockstep(result);
	}
}

}

#endif
