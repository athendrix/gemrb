// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Connects a lockstep NetSession to the running engine (fork/NETPLAY.md): made from the
// NetHost / NetJoin options, polled every frame, attached to the current game once every seat
// is taken, and asked by Interface::GameLoop() before every simulation tick. Without these
// options the Interface has no NetPlay and nothing changes.

#ifndef NET_NETPLAY_H
#define NET_NETPLAY_H

#include "exports.h"

#include "Net/NetSession.h"

#include <memory>
#include <string>

namespace GemRB {

class Game;
struct CoreSettings;

class GEM_EXPORT NetPlay {
public:
	/** A session from the NetHost / NetJoin options; null (and error empty) if neither is set. */
	static std::unique_ptr<NetPlay> FromConfig(const CoreSettings& config, std::string& error);
	/** Splits "host:port" ("[v6 address]:port" too); false if malformed. */
	static bool ParseAddress(const std::string& address, std::string& host, uint16_t& port);

	explicit NetPlay(std::unique_ptr<NetSession> session);
	~NetPlay();
	NetPlay(const NetPlay&) = delete;
	NetPlay& operator=(const NetPlay&) = delete;

	/** Every frame: network traffic; attaches game once the session is ready. */
	void Poll(Game* game);
	/** Before a simulation tick of game: false holds the tick (waiting for a peer, or stopped). */
	bool BeforeTick(Game* game);
	/** After the tick ran. */
	void AfterTick();

	NetSession& Session() noexcept { return *session; }

private:
	void ReportState();

	std::unique_ptr<NetSession> session;
	std::unique_ptr<GameSimulation> simulation;
	const Game* attached = nullptr;
	NetSession::State reported = NetSession::State::Connecting;
	bool waitingReported = false;
};

}

#endif
