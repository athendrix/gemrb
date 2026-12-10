// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Net/NetPlay.h"

#include "Game.h"
#include "Interface.h"
#include "InterfaceConfig.h"

#include "Logging/Logging.h"
#include "Net/SocketTransport.h"

#include <cstdlib>

namespace GemRB {

bool NetPlay::ParseAddress(const std::string& address, std::string& host, uint16_t& port)
{
	size_t colon = address.rfind(':');
	if (colon == std::string::npos || colon == 0 || colon + 1 >= address.size()) return false;
	host = address.substr(0, colon);
	if (host.size() > 2 && host.front() == '[' && host.back() == ']') {
		host = host.substr(1, host.size() - 2);
	}
	const std::string digits = address.substr(colon + 1);
	if (digits.size() > 5 || digits.find_first_not_of("0123456789") != std::string::npos) return false;
	unsigned long value = std::strtoul(digits.c_str(), nullptr, 10);
	if (value == 0 || value > 65535) return false;
	port = uint16_t(value);
	return true;
}

std::unique_ptr<NetPlay> NetPlay::FromConfig(const CoreSettings& config, std::string& error)
{
	error.clear();
	bool host = config.NetHost != 0;
	bool join = !config.NetJoin.empty();
	if (!host && !join) return nullptr;
	if (host && join) {
		error = "NetHost and NetJoin are both set; pick one";
		return nullptr;
	}

	NetSessionConfig sessionConfig;
	sessionConfig.inputDelay = unsigned(std::max(1, std::min(config.NetInputDelay, int(NetSession::MaxInputDelay))));
	sessionConfig.hashEvery = unsigned(std::max(1, std::min(config.NetHashEvery, int(NetSession::MaxHashEvery))));
	sessionConfig.seed = config.DeterministicSeed;
	sessionConfig.requestedSeat = config.NetSeat >= 0 && config.NetSeat < NetAnySeat ? uint8_t(config.NetSeat) : NetAnySeat;

	std::unique_ptr<NetSession> session;
	if (host) {
		if (config.NetHost < 0 || config.NetHost > 65535) {
			error = "NetHost must be a TCP port number";
			return nullptr;
		}
		auto listener = SocketListener::Listen(uint16_t(config.NetHost), error);
		if (!listener) return nullptr;
		Log(MESSAGE, "Net", "Listening on TCP port {}.", listener->Port());
		session = NetSession::Host(sessionConfig);
		session->SetListener(std::move(listener));
		// the host's seed is the session's
		core->SetDeterministicMode(true, sessionConfig.seed);
	} else {
		std::string address;
		uint16_t port = 0;
		if (!ParseAddress(config.NetJoin, address, port)) {
			error = "NetJoin must be host:port, not " + config.NetJoin;
			return nullptr;
		}
		auto transport = SocketTransport::Connect(address, port, error);
		if (!transport) return nullptr;
		session = NetSession::Join(sessionConfig, std::move(transport));
		// deterministic at once (no wall-clock-seeded game may start), with the host's seed on Welcome
		core->SetDeterministicMode(true, sessionConfig.seed);
		session->onWelcome = [](NetSession& welcomed) {
			core->SetDeterministicMode(true, welcomed.Seed());
		};
	}
	return std::make_unique<NetPlay>(std::move(session));
}

NetPlay::NetPlay(std::unique_ptr<NetSession> newSession)
	: session(std::move(newSession))
{
}

NetPlay::~NetPlay()
{
	session->Leave("quit");
}

void NetPlay::ReportState()
{
	if (session->GetState() == reported) return;
	reported = session->GetState();
	Log(MESSAGE, "Net", "Session {}{}{}.", NetSession::StateName(reported), session->StopReason().empty() ? "" : ": ", session->StopReason());
}

void NetPlay::Poll(Game* game)
{
	session->Poll();
	if (attached && game != attached) {
		// the session covers one game; loading another would need a new handshake
		session->Leave("the game was replaced");
		attached = nullptr;
		simulation.reset();
	}
	if (game && !attached && session->GetState() == NetSession::State::Ready) {
		simulation = std::make_unique<GameSimulation>(*game);
		if (session->Attach(*simulation)) {
			attached = game;
		} else {
			simulation.reset();
		}
	}
	ReportState();
}

bool NetPlay::BeforeTick(Game* game)
{
	Poll(game);
	if (!attached) {
		if (!waitingReported) {
			Log(MESSAGE, "Net", "The game waits for the other player.");
			waitingReported = true;
		}
		return false;
	}
	bool ready = session->ReadyForTick();
	ReportState();
	return ready;
}

void NetPlay::AfterTick()
{
	session->TickDone();
	ReportState();
}

}
