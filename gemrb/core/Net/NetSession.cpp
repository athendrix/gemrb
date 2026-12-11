// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Net/NetSession.h"

#include "Game.h"

#include "Logging/Logging.h"

#include <algorithm>
#include <unordered_map>

namespace GemRB {

namespace {
	// bounds on what peers can make us hold
	constexpr size_t MaxPendingBatches = 4096;
	constexpr size_t MaxRemoteHashes = 1024;
	constexpr size_t MaxEarlyMessages = 4096;
	constexpr size_t MaxMessagesPerPoll = 4096;
}

// --- the game as a lockstep simulation ------------------------------------------------------

uint32_t GameSimulation::NextTick() const
{
	return game.RealTime;
}

void GameSimulation::SetLocalSeat(uint8_t seat, unsigned int inputDelay)
{
	CommandQueue& queue = game.GetCommandQueue();
	queue.localSeat = seat;
	queue.inputDelay = inputDelay;
	// every command goes through the lockstep queue, including the ones the GUI wants an answer
	// for at once (those get a prediction instead, see CommandQueue::AppliesAtOnce())
	queue.networked = true;
}

std::vector<Command> GameSimulation::LocalCommands(uint32_t tick) const
{
	const CommandQueue& queue = game.GetCommandQueue();
	std::vector<Command> local;
	for (const Command& cmd : queue.PendingCommands()) {
		if (cmd.tick == tick && cmd.seat == queue.localSeat) local.push_back(cmd);
	}
	return local;
}

bool GameSimulation::InsertCommand(const Command& cmd)
{
	return game.GetCommandQueue().Insert(cmd);
}

uint64_t GameSimulation::StateHash(std::vector<StateHashSection>* sections) const
{
	return ComputeStateHash(game, sections);
}

// --- session -------------------------------------------------------------------------------

// C++14: std::min/max take references, which odr-use these, so they need a definition (an
// unoptimised build fails to link without one)
constexpr unsigned int NetSession::MaxInputDelay;
constexpr unsigned int NetSession::MaxHashEvery;

NetSession::NetSession(const NetSessionConfig& config, bool host)
	: isHost(host),
	  seat(host ? HostSeat : NetAnySeat),
	  seats(config.seats),
	  inputDelay(std::min(std::max(config.inputDelay, 1u), MaxInputDelay)),
	  hashEvery(std::min(std::max(config.hashEvery, 1u), MaxHashEvery)),
	  seed(config.seed)
{
}

NetSession::~NetSession()
{
	for (auto& peer : peers) {
		peer->transport->Pump();
	}
}

std::unique_ptr<NetSession> NetSession::Host(const NetSessionConfig& config)
{
	std::unique_ptr<NetSession> session(new NetSession(config, true));
	if (session->seats != 2) {
		Log(WARNING, "Net", "Only two peers are supported yet, not {}.", session->seats);
		session->seats = 2;
	}
	Log(MESSAGE, "Net", "Hosting a lockstep session: input delay {} ticks, hash every {} ticks, seed {:#x}.",
	    session->inputDelay, session->hashEvery, session->seed);
	return session;
}

std::unique_ptr<NetSession> NetSession::Join(const NetSessionConfig& config, std::unique_ptr<NetTransport> toHost)
{
	std::unique_ptr<NetSession> session(new NetSession(config, false));
	auto peer = std::make_unique<Peer>();
	peer->transport = std::move(toHost);
	peer->seat = HostSeat;
	session->peers.push_back(std::move(peer));
	session->SendTo(*session->peers.back(), NetMessage::Hello(config.requestedSeat));
	Log(MESSAGE, "Net", "Joining a lockstep session through {}.", session->peers.back()->transport->Describe());
	return session;
}

const char* NetSession::StateName(State state)
{
	switch (state) {
		case State::Connecting:
			return "connecting";
		case State::Ready:
			return "ready";
		case State::Running:
			return "running";
		case State::Desynced:
			return "desynced";
		case State::Closed:
			return "closed";
	}
	return "?";
}

void NetSession::SetListener(std::unique_ptr<NetListener> newListener)
{
	listener = std::move(newListener);
}

void NetSession::AddPeer(std::unique_ptr<NetTransport> transport)
{
	auto peer = std::make_unique<Peer>();
	peer->transport = std::move(transport);
	Log(MESSAGE, "Net", "Connection from {}.", peer->transport->Describe());
	peers.push_back(std::move(peer));
}

bool NetSession::PeersLeft() const
{
	for (const auto& peer : peers) {
		if (!peer->left && !peer->saidBye && peer->transport->IsOpen()) return false;
	}
	return true;
}

void NetSession::SendTo(Peer& peer, const NetMessage& msg)
{
	if (peer.left || peer.saidBye) return;
	if (!peer.transport->Send(EncodeNetMessage(msg))) {
		Log(WARNING, "Net", "Could not send {} to {}.", NetMessageTypeName(msg.type), peer.transport->Describe());
	}
}

void NetSession::SendAll(const NetMessage& msg)
{
	for (auto& peer : peers) {
		if (peer->greeted) SendTo(*peer, msg);
	}
}

void NetSession::Stop(State newState, const std::string& reason)
{
	if (state == State::Desynced || state == State::Closed) return;
	state = newState;
	stopReason = reason;
	Log(newState == State::Desynced ? ERROR : MESSAGE, "Net", "Session stopped: {}", reason);
}

void NetSession::ProtocolError(Peer& peer, const std::string& why)
{
	std::string reason = "protocol error from " + peer.transport->Describe() + ": " + why;
	SendTo(peer, NetMessage::Bye(reason));
	peer.transport->Pump();
	peer.transport->Close();
	Log(WARNING, "Net", "{}", reason);
	// with two peers a seated peer breaking the protocol ends the session; a stranger is only dropped
	if (peer.greeted || !isHost) Stop(State::Closed, reason);
	peer.left = true;
}

void NetSession::Poll()
{
	if (listener) {
		while (auto transport = listener->Accept()) {
			AddPeer(std::move(transport));
		}
	}

	for (size_t i = 0; i < peers.size(); ++i) {
		Peer& peer = *peers[i];
		if (peer.left) continue;
		peer.transport->Pump();
		std::vector<uint8_t> bytes;
		size_t handled = 0;
		while (!peer.left && handled++ < MaxMessagesPerPoll && peer.transport->Receive(bytes)) {
			NetMessage msg;
			if (!DecodeNetMessage(bytes, msg)) {
				ProtocolError(peer, "malformed message");
				break;
			}
			Handle(peer, msg);
		}
		if (!peer.left && !peer.transport->IsOpen() && !peer.transport->Receive(bytes)) {
			peer.left = true;
			if (peer.greeted) {
				Stop(State::Closed, "the connection to " + peer.transport->Describe() + " was lost");
			} else if (!isHost) {
				Stop(State::Closed, "could not reach the host " + peer.transport->Describe());
			}
		}
	}
	// forget connections that never got a seat
	peers.erase(std::remove_if(peers.begin(), peers.end(), [](const std::unique_ptr<Peer>& peer) {
			    return peer->left && !peer->greeted;
		    }),
		    peers.end());
}

void NetSession::Handle(Peer& peer, NetMessage& msg)
{
	if (msg.type == NetMessageType::Bye) {
		Log(MESSAGE, "Net", "{} left: {}", peer.transport->Describe(), msg.reason);
		// what it sent before can still be on its way (or reordered), so keep reading
		peer.saidBye = true;
		if (peer.greeted || !isHost) Stop(State::Closed, "a peer left: " + msg.reason);
		return;
	}
	if (msg.type == NetMessageType::Hello) {
		HandleHello(peer, msg);
		return;
	}
	if (msg.type == NetMessageType::Welcome) {
		HandleWelcome(peer, msg);
		return;
	}
	if (!peer.greeted) {
		if (isHost) {
			ProtocolError(peer, std::string(NetMessageTypeName(msg.type)) + " before Hello");
		} else if (early.size() < MaxEarlyMessages) {
			// overtook the Welcome
			early.push_back(std::move(msg));
		} else {
			ProtocolError(peer, "too many messages before Welcome");
		}
		return;
	}
	if (msg.seat != peer.seat) {
		ProtocolError(peer, "a message for seat " + std::to_string(msg.seat) + " from seat " + std::to_string(peer.seat));
		return;
	}
	switch (msg.type) {
		case NetMessageType::TickCommands:
			HandleTickCommands(peer, msg);
			break;
		case NetMessageType::Hash:
			HandleHash(peer, msg);
			break;
		case NetMessageType::HashSections:
			HandleHashSections(peer, msg);
			break;
		default:
			ProtocolError(peer, "unexpected message");
			break;
	}
}

void NetSession::HandleHello(Peer& peer, const NetMessage& msg)
{
	if (!isHost || peer.greeted) {
		ProtocolError(peer, "unexpected Hello");
		return;
	}
	if (msg.version != NetProtocolVersion) {
		ProtocolError(peer, "protocol version " + std::to_string(msg.version) + ", expected " + std::to_string(NetProtocolVersion));
		return;
	}
	std::set<uint8_t> taken { seat };
	for (const auto& other : peers) {
		if (other->greeted) taken.insert(other->seat);
	}
	uint8_t given = NetAnySeat;
	if (msg.seat != NetAnySeat && msg.seat < seats && !taken.count(msg.seat)) {
		given = msg.seat;
	}
	for (uint8_t s = 0; given == NetAnySeat && s < seats; ++s) {
		if (!taken.count(s)) given = s;
	}
	if (given == NetAnySeat || state != State::Connecting) {
		SendTo(peer, NetMessage::Bye("the session is full"));
		peer.transport->Pump();
		peer.transport->Close();
		peer.left = true;
		return;
	}
	peer.seat = given;
	peer.greeted = true;
	SendTo(peer, NetMessage::Welcome(given, seats, startTick, seed, uint8_t(inputDelay), uint16_t(hashEvery)));
	Log(MESSAGE, "Net", "{} joined as seat {}.", peer.transport->Describe(), given);
	CheckReady();
}

void NetSession::HandleWelcome(Peer& peer, const NetMessage& msg)
{
	if (isHost || peer.greeted) {
		ProtocolError(peer, "unexpected Welcome");
		return;
	}
	if (msg.version != NetProtocolVersion) {
		ProtocolError(peer, "protocol version " + std::to_string(msg.version) + ", expected " + std::to_string(NetProtocolVersion));
		return;
	}
	if (msg.seats != 2 || msg.seat >= msg.seats || msg.seat == HostSeat || msg.inputDelay < 1 ||
	    msg.inputDelay > MaxInputDelay || msg.hashEvery < 1 || msg.hashEvery > MaxHashEvery) {
		ProtocolError(peer, "unusable session parameters");
		return;
	}
	seat = msg.seat;
	seats = msg.seats;
	startTick = msg.tick;
	seed = msg.seed;
	inputDelay = msg.inputDelay;
	hashEvery = msg.hashEvery;
	peer.greeted = true;
	Log(MESSAGE, "Net", "Joined as seat {} of {}: input delay {} ticks, hash every {} ticks, seed {:#x}.",
	    seat, seats, inputDelay, hashEvery, seed);
	if (onWelcome) onWelcome(*this);
	CheckReady();

	std::vector<NetMessage> pending = std::move(early);
	early.clear();
	for (NetMessage& m : pending) {
		if (peer.left) break;
		Handle(peer, m);
	}
}

void NetSession::CheckReady()
{
	if (state != State::Connecting) return;
	size_t greeted = 0;
	for (const auto& peer : peers) {
		if (peer->greeted && !peer->left) ++greeted;
	}
	if (greeted + 1 >= seats) {
		state = State::Ready;
		Log(MESSAGE, "Net", "Every seat is taken; waiting for the game.");
	}
}

void NetSession::HandleTickCommands(Peer& peer, NetMessage& msg)
{
	if (state == State::Desynced || state == State::Closed) return;
	if (sim && msg.tick < sim->NextTick()) {
		ProtocolError(peer, "commands for the past tick " + std::to_string(msg.tick));
		return;
	}
	for (const Command& cmd : msg.commands) {
		if (cmd.tick != msg.tick || cmd.seat != peer.seat) {
			ProtocolError(peer, "a command stamped for another tick or seat: " + cmd.dump());
			return;
		}
	}
	auto& bySeat = batches[msg.tick];
	if (bySeat.count(peer.seat)) {
		ProtocolError(peer, "commands for tick " + std::to_string(msg.tick) + " twice");
		return;
	}
	if (batchCount >= MaxPendingBatches) {
		ProtocolError(peer, "too many ticks ahead");
		return;
	}
	bySeat[peer.seat] = std::move(msg.commands);
	++batchCount;
}

void NetSession::HandleHash(Peer& peer, const NetMessage& msg)
{
	if (remoteHashes.size() >= MaxRemoteHashes) {
		ProtocolError(peer, "too many unmatched hashes");
		return;
	}
	if (!remoteHashes.emplace(std::make_pair(msg.tick, peer.seat), msg.hash).second) {
		ProtocolError(peer, "hash for tick " + std::to_string(msg.tick) + " twice");
		return;
	}
	CompareHashes();
}

void NetSession::HandleHashSections(Peer& peer, NetMessage& msg)
{
	auto key = std::make_pair(msg.tick, peer.seat);
	if (remoteSections.count(key) || remoteSections.size() >= 4) {
		ProtocolError(peer, "unexpected hash sections");
		return;
	}
	remoteSections[key] = std::move(msg.sections);
	Stop(State::Desynced, "seat " + std::to_string(peer.seat) + " reports a desync at tick " + std::to_string(msg.tick));
	if (desyncSeat == NetAnySeat) {
		desyncTick = msg.tick;
		desyncSeat = peer.seat;
	}
	// it may have seen our hash before we saw its: answer with ours
	SendSections(msg.tick);
	DiffSections(msg.tick, peer.seat);
}

bool NetSession::Attach(LockstepSimulation& simulation)
{
	if (state != State::Ready) return false;
	uint32_t next = simulation.NextTick();
	if (startTick && startTick != next) {
		Stop(State::Closed, "the host started at tick " + std::to_string(startTick) + ", this game is at " + std::to_string(next) + ": load the same game");
		return false;
	}
	if (!batches.empty() && batches.begin()->first < next) {
		Stop(State::Closed, "a peer started at tick " + std::to_string(batches.begin()->first) + ", this game is at " + std::to_string(next) + ": load the same game");
		return false;
	}
	sim = &simulation;
	startTick = next;
	sim->SetLocalSeat(seat, inputDelay);
	state = State::Running;
	Log(MESSAGE, "Net", "Lockstep from tick {} as seat {}.", startTick, seat);
	// the first D ticks have no earlier tick to send their commands after
	for (uint32_t tick = next; tick < next + inputDelay; ++tick) {
		SendLocalCommands(tick);
	}
	TakeCheckpoint(next);
	return true;
}

void NetSession::SendLocalCommands(uint32_t tick)
{
	SendAll(NetMessage::TickCommands(tick, seat, sim->LocalCommands(tick)));
}

bool NetSession::ReadyForTick()
{
	Poll();
	if (state != State::Running || !sim) return false;
	uint32_t tick = sim->NextTick();
	auto it = batches.find(tick);
	for (const auto& peer : peers) {
		if (!peer->greeted) continue;
		if (it == batches.end() || !it->second.count(peer->seat)) return false;
	}
	if (it == batches.end()) return true; // nobody else (cannot happen with two seats)
	for (auto& entry : it->second) {
		for (const Command& cmd : entry.second) {
			sim->InsertCommand(cmd);
		}
		--batchCount;
	}
	batches.erase(it);
	return true;
}

void NetSession::TickDone()
{
	if (!sim || state != State::Running) return;
	uint32_t next = sim->NextTick();
	// local commands stamped for (the tick that ran) + D are final now: they were submitted
	// while it was the next tick, between the end of the previous tick and the end of this one
	SendLocalCommands(next - 1 + inputDelay);
	if (next % hashEvery == 0) {
		TakeCheckpoint(next);
	}
	for (auto& peer : peers) {
		peer->transport->Pump();
	}
}

void NetSession::TakeCheckpoint(uint32_t tick)
{
	Checkpoint& cp = checkpoints[tick];
	cp.hash = sim->StateHash(&cp.sections);
	SendAll(NetMessage::Hash(tick, seat, cp.hash));
	CompareHashes();
}

void NetSession::CompareHashes()
{
	for (auto it = checkpoints.begin(); it != checkpoints.end();) {
		Checkpoint& cp = it->second;
		uint32_t tick = it->first;
		bool diverged = false;
		for (const auto& peer : peers) {
			if (!peer->greeted) continue;
			auto remote = remoteHashes.find(std::make_pair(tick, peer->seat));
			if (remote == remoteHashes.end()) continue;
			if (remote->second != cp.hash) {
				Diverged(tick, cp.hash, remote->second, peer->seat);
				diverged = true;
				break;
			}
			cp.confirmedBy.insert(peer->seat);
			remoteHashes.erase(remote);
		}
		size_t needed = 0;
		for (const auto& peer : peers) {
			if (peer->greeted) ++needed;
		}
		if (!diverged && cp.confirmedBy.size() >= needed) {
			++confirmed;
			it = checkpoints.erase(it);
		} else {
			++it;
		}
	}
}

void NetSession::Diverged(uint32_t tick, uint64_t local, uint64_t remote, uint8_t remoteSeat)
{
	Stop(State::Desynced, fmt::format("desync at tick {}: seat {} has state hash {:016x}, seat {} has {:016x}", tick, seat, local, remoteSeat, remote));
	if (desyncSeat == NetAnySeat) {
		desyncTick = tick;
		desyncSeat = remoteSeat;
	}
	SendSections(tick);
	DiffSections(tick, remoteSeat);
}

void NetSession::SendSections(uint32_t tick)
{
	// a future resync would send the host's save sidecar here; for now both sides show where they differ
	auto local = checkpoints.find(tick);
	if (local == checkpoints.end() || !sectionsSent.insert(tick).second) return;
	SendAll(NetMessage::HashSections(tick, seat, local->second.sections));
}

void NetSession::DiffSections(uint32_t tick, uint8_t remoteSeat)
{
	auto local = checkpoints.find(tick);
	auto remote = remoteSections.find(std::make_pair(tick, remoteSeat));
	if (local == checkpoints.end() || remote == remoteSections.end()) return; // the other half is still to come
	if (!divergedSections.empty()) return;

	std::unordered_map<std::string, uint64_t> theirs;
	for (const StateHashSection& section : remote->second) {
		theirs.emplace(section.name, section.hash);
	}
	std::set<std::string> ours;
	Log(ERROR, "Net", "State hash sections that differ at tick {} (seat {} vs seat {}):", tick, seat, remoteSeat);
	for (const StateHashSection& section : local->second.sections) {
		ours.insert(section.name);
		auto other = theirs.find(section.name);
		if (other == theirs.end()) {
			divergedSections.push_back(section.name);
			Log(ERROR, "Net", "  {}: {:016x} here, missing there", section.name, section.hash);
		} else if (other->second != section.hash) {
			divergedSections.push_back(section.name);
			Log(ERROR, "Net", "  {}: {:016x} here, {:016x} there", section.name, section.hash, other->second);
		}
	}
	for (const StateHashSection& section : remote->second) {
		if (ours.count(section.name)) continue;
		divergedSections.push_back(section.name);
		Log(ERROR, "Net", "  {}: missing here, {:016x} there", section.name, section.hash);
	}
	if (divergedSections.empty()) {
		// equal sections but different totals: a part outside the named ones
		divergedSections.emplace_back("(unnamed)");
		Log(ERROR, "Net", "  every named section is equal");
	}
}

void NetSession::Leave(const std::string& reason)
{
	for (auto& peer : peers) {
		if (peer->greeted || !isHost) SendTo(*peer, NetMessage::Bye(reason));
		peer->transport->Pump();
	}
	Stop(State::Closed, "left: " + reason);
}

}
