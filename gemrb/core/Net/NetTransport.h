// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Transports of the lockstep prototype (fork/NETPLAY.md): a NetTransport is a reliable,
// message-oriented connection to one peer. Implementations: an in-process loopback pair (tests),
// a TCP socket (SocketTransport.h) and a decorator that delays and reorders what arrives
// (tests: the session must cope with any arrival order).

#ifndef NET_NETTRANSPORT_H
#define NET_NETTRANSPORT_H

#include "exports.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace GemRB {

class GEM_EXPORT NetTransport {
public:
	virtual ~NetTransport() = default;

	/** Queues one message for the peer; false if the connection is gone or the message too big. */
	virtual bool Send(const std::vector<uint8_t>& message) = 0;
	/** Takes the next message that arrived, if any; never blocks. */
	virtual bool Receive(std::vector<uint8_t>& message) = 0;
	/** Moves queued data (sends what is waiting, reads what arrived); never blocks. */
	virtual void Pump() {}
	/** False once the connection is closed or broken; messages already received can still be taken. */
	virtual bool IsOpen() const = 0;
	virtual void Close() = 0;
	virtual std::string Describe() const = 0;
};

/** Where a host gets incoming connections from. */
class GEM_EXPORT NetListener {
public:
	virtual ~NetListener() = default;
	/** A new connection, if one is waiting; never blocks. */
	virtual std::unique_ptr<NetTransport> Accept() = 0;
};

/** Two connected in-process endpoints: what one sends, the other receives, in order. */
class GEM_EXPORT LoopbackTransport : public NetTransport {
public:
	static std::pair<std::unique_ptr<LoopbackTransport>, std::unique_ptr<LoopbackTransport>> CreatePair();

	bool Send(const std::vector<uint8_t>& message) override;
	bool Receive(std::vector<uint8_t>& message) override;
	bool IsOpen() const override;
	void Close() override;
	std::string Describe() const override { return "loopback"; }

private:
	struct Link {
		std::deque<std::vector<uint8_t>> queue[2];
		bool closed = false;
	};
	LoopbackTransport(std::shared_ptr<Link> link, int side)
		: link(std::move(link)), side(side) {}

	std::shared_ptr<Link> link;
	int side;
};

/**
 * Wraps a transport and holds every received message for a random delay in [minDelay,
 * maxDelay] (clock units, milliseconds by default) before handing it out; messages with
 * different delays overtake each other. Seeded, so a test run is reproducible with a manual
 * clock. Sending is not affected.
 */
class GEM_EXPORT ChaosTransport : public NetTransport {
public:
	using Clock = std::function<uint64_t()>;

	ChaosTransport(std::unique_ptr<NetTransport> inner, uint64_t seed, unsigned int minDelay, unsigned int maxDelay, Clock clock = nullptr);

	bool Send(const std::vector<uint8_t>& message) override;
	bool Receive(std::vector<uint8_t>& message) override;
	void Pump() override;
	bool IsOpen() const override;
	void Close() override;
	std::string Describe() const override;

	/** Messages handed out in another order than they arrived in. */
	unsigned int Reordered() const noexcept { return reordered; }

private:
	struct Held {
		uint64_t releaseAt;
		uint64_t arrival;
		uint64_t order; // random tie-breaker
		std::vector<uint8_t> message;
	};
	uint64_t NextRandom() noexcept;

	std::unique_ptr<NetTransport> inner;
	uint64_t rng;
	unsigned int minDelay;
	unsigned int maxDelay;
	Clock clock;
	std::vector<Held> held;
	uint64_t arrivals = 0;
	uint64_t lastHandedOut = 0;
	bool handedOutAny = false;
	unsigned int reordered = 0;
};

}

#endif
