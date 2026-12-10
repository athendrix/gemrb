// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Deterministic lockstep between peers (fork/NETPLAY.md). Every peer runs the whole simulation;
// only player commands travel. A peer stamps its local commands for tick T + D (D: the input
// delay), sends every tick's commands (possibly none) to the others, and may run tick T only
// once it has every seat's commands for T; all peers then apply the same commands in the
// queue's (tick, seat, sequence) order. Every N ticks the peers exchange state hashes; on a
// mismatch they exchange the per-section hashes, log which parts of the state differ and stop.

#ifndef NET_NETSESSION_H
#define NET_NETSESSION_H

#include "exports.h"

#include "Command.h"
#include "StateHash.h"

#include "Net/NetMessage.h"
#include "Net/NetTransport.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace GemRB {

class Game;

/** The simulation side of lockstep, as the session sees it. */
class GEM_EXPORT LockstepSimulation {
public:
	virtual ~LockstepSimulation() = default;
	/** The number of the next tick to run. */
	virtual uint32_t NextTick() const = 0;
	/** Local input from now on is stamped for seat, inputDelay ticks ahead. */
	virtual void SetLocalSeat(uint8_t seat, unsigned int inputDelay) = 0;
	/** The local seat's queued commands stamped for tick, in application order. */
	virtual std::vector<Command> LocalCommands(uint32_t tick) const = 0;
	/** Queues a peer's (already stamped) command. */
	virtual bool InsertCommand(const Command& cmd) = 0;
	virtual uint64_t StateHash(std::vector<StateHashSection>* sections) const = 0;
};

/** A Game as a lockstep simulation: its command queue and ComputeStateHash(). */
class GEM_EXPORT GameSimulation : public LockstepSimulation {
public:
	explicit GameSimulation(Game& game)
		: game(game) {}

	uint32_t NextTick() const override;
	void SetLocalSeat(uint8_t seat, unsigned int inputDelay) override;
	std::vector<Command> LocalCommands(uint32_t tick) const override;
	bool InsertCommand(const Command& cmd) override;
	uint64_t StateHash(std::vector<StateHashSection>* sections) const override;
	const Game& GetGame() const noexcept { return game; }

private:
	Game& game;
};

struct NetSessionConfig {
	/** Peers including the host; the prototype supports exactly 2. */
	uint8_t seats = 2;
	/** Ticks between stamping a local command and applying it (1..60; 4 is 267 ms at 15 Hz). */
	unsigned int inputDelay = 4;
	/** Ticks between state hash checks (also at the start). */
	unsigned int hashEvery = 15;
	/** Host: the deterministic seed every peer uses. */
	uint64_t seed = 0x47656D5242536D6DULL; // Determinism::DefaultSeed
	/** Joiner: the seat asked for (NetAnySeat for any). */
	uint8_t requestedSeat = NetAnySeat;
};

class GEM_EXPORT NetSession {
public:
	enum class State : uint8_t {
		Connecting, // handshake running
		Ready, // every seat is taken: attach a simulation
		Running, // in lockstep
		Desynced, // the states differed at a checkpoint: stopped
		Closed // a peer left, the connection broke or a peer broke the protocol: stopped
	};

	static constexpr unsigned int MaxInputDelay = 60;
	static constexpr unsigned int MaxHashEvery = 3600;
	static constexpr uint8_t HostSeat = 0;

	/** Host (seat 0); peers come from AddPeer() or the listener. */
	static std::unique_ptr<NetSession> Host(const NetSessionConfig& config);
	/** Joins through a connection to the host; seat, delay and seed come in its Welcome. */
	static std::unique_ptr<NetSession> Join(const NetSessionConfig& config, std::unique_ptr<NetTransport> toHost);
	~NetSession();
	NetSession(const NetSession&) = delete;
	NetSession& operator=(const NetSession&) = delete;

	/** Host: accept connections from listener while seats are free. */
	void SetListener(std::unique_ptr<NetListener> listener);
	/** Host: a new connection, expected to say Hello. */
	void AddPeer(std::unique_ptr<NetTransport> transport);

	/** Sends and receives; call often (every frame). */
	void Poll();
	/**
	 * Starts lockstep on sim from its next tick (state Ready only; false otherwise). Sends the
	 * local commands for the first D ticks (normally none) and the starting state hash, which
	 * shows at once whether the peers loaded the same game with the same seed.
	 */
	bool Attach(LockstepSimulation& sim);
	/**
	 * The gate: true if the next tick may run, i.e. every seat's commands for it arrived; they
	 * are then queued. Polls first.
	 */
	bool ReadyForTick();
	/** After running a tick: sends the local commands of tick + D and, at checkpoints, the hash. */
	void TickDone();
	/** Says Bye to every peer. */
	void Leave(const std::string& reason);

	State GetState() const noexcept { return state; }
	static const char* StateName(State state);
	bool IsAttached() const noexcept { return sim != nullptr; }
	uint8_t Seat() const noexcept { return seat; }
	uint8_t Seats() const noexcept { return seats; }
	unsigned int InputDelay() const noexcept { return inputDelay; }
	unsigned int HashEvery() const noexcept { return hashEvery; }
	uint64_t Seed() const noexcept { return seed; }
	uint32_t StartTick() const noexcept { return startTick; }
	/** Why the session stopped (Desynced, Closed). */
	const std::string& StopReason() const noexcept { return stopReason; }
	/** Every peer said Bye (or its connection is gone). */
	bool PeersLeft() const;
	/** Every local checkpoint has been compared with every peer's. */
	bool HashesConfirmed() const noexcept { return checkpoints.empty(); }
	unsigned int ConfirmedCheckpoints() const noexcept { return confirmed; }
	uint32_t DesyncTick() const noexcept { return desyncTick; }
	/** The state hash parts that differed at the desync, once a peer's sections arrived. */
	const std::vector<std::string>& DivergedSections() const noexcept { return divergedSections; }

	/** Joiner: the Welcome arrived (seat, delay and seed are known). Force deterministic mode here. */
	std::function<void(NetSession&)> onWelcome;

private:
	struct Peer {
		std::unique_ptr<NetTransport> transport;
		uint8_t seat = NetAnySeat;
		bool greeted = false; // Hello (host) or Welcome (joiner) done
		bool left = false; // dropped: nothing more is read or sent
		bool saidBye = false;
	};
	struct Checkpoint {
		uint64_t hash;
		std::vector<StateHashSection> sections;
		std::set<uint8_t> confirmedBy;
	};

	NetSession(const NetSessionConfig& config, bool host);

	void Handle(Peer& peer, NetMessage& msg);
	void HandleHello(Peer& peer, const NetMessage& msg);
	void HandleWelcome(Peer& peer, const NetMessage& msg);
	void HandleTickCommands(Peer& peer, NetMessage& msg);
	void HandleHash(Peer& peer, const NetMessage& msg);
	void HandleHashSections(Peer& peer, NetMessage& msg);
	void SendTo(Peer& peer, const NetMessage& msg);
	void SendAll(const NetMessage& msg);
	void SendLocalCommands(uint32_t tick);
	void TakeCheckpoint(uint32_t tick);
	void CompareHashes();
	void Diverged(uint32_t tick, uint64_t local, uint64_t remote, uint8_t remoteSeat);
	void SendSections(uint32_t tick);
	void DiffSections(uint32_t tick, uint8_t remoteSeat);
	void ProtocolError(Peer& peer, const std::string& why);
	void Stop(State newState, const std::string& reason);
	void CheckReady();

	bool isHost;
	State state = State::Connecting;
	uint8_t seat;
	uint8_t seats;
	unsigned int inputDelay;
	unsigned int hashEvery;
	uint64_t seed;
	uint8_t requestedSeat;
	uint32_t startTick = 0;
	std::string stopReason;

	std::unique_ptr<NetListener> listener;
	std::vector<std::unique_ptr<Peer>> peers;
	// joiner: what the host sent before its Welcome got through (reordering)
	std::vector<NetMessage> early;

	LockstepSimulation* sim = nullptr;
	// the peers' commands: tick → seat → commands
	std::map<uint32_t, std::map<uint8_t, std::vector<Command>>> batches;
	size_t batchCount = 0;

	std::map<uint32_t, Checkpoint> checkpoints; // local, until every peer confirmed them
	std::map<std::pair<uint32_t, uint8_t>, uint64_t> remoteHashes;
	std::map<std::pair<uint32_t, uint8_t>, std::vector<StateHashSection>> remoteSections;
	unsigned int confirmed = 0;
	uint32_t desyncTick = 0;
	uint8_t desyncSeat = NetAnySeat;
	std::set<uint32_t> sectionsSent;
	std::vector<std::string> divergedSections;
};

}

#endif
