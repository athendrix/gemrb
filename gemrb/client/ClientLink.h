// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Both ends of the native client link (fork/CLIENT.md §3) over a NetTransport: LinkServer
// serves a Valhalla::Server's per-seat views (as deltas against what each client acknowledged)
// and events to connected clients and feeds their command lists to Server::Submit();
// LinkClient applies what arrives to a ClientWorld and sends commands and acknowledgements.
//
// Neither trusts the other: messages are decoded bounds-checked, a malformed one ends the
// connection, and command lists go through Server::Submit()'s checks like Valhalla's.

#ifndef CLIENT_CLIENTLINK_H
#define CLIENT_CLIENTLINK_H

#include "ClientProtocol.h"
#include "ClientWorld.h"

#include "Net/NetTransport.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace GemRB {

namespace Valhalla {
	class Server;
}

class LinkServer {
public:
	explicit LinkServer(Valhalla::Server& server, std::unique_ptr<NetListener> listener = nullptr);

	/** A connected client (tests: one end of a loopback pair). */
	void AddClient(std::unique_ptr<NetTransport> transport);
	/** Accepts connections, reads every client's messages (hello, commands, acks). Never blocks. */
	void Poll();
	/** Sends every welcomed client its seat's view and events of the last tick. */
	void Publish();

	size_t Clients() const noexcept { return clients.size(); }
	size_t Welcomed() const;
	/** Every welcomed client has acknowledged the last published view (lockstep runs). */
	bool AllAcknowledged() const;

	/** Sees every command list a client sent, before Server::Submit() (recording a session). */
	std::function<void(uint8_t seat, const std::vector<uint8_t>& list)> commandObserver;

	// measurements
	uint64_t ViewBytes() const noexcept { return viewBytes; }
	uint64_t RawViewBytes() const noexcept { return rawViewBytes; }
	uint64_t KeyViews() const noexcept { return keyViews; }
	uint64_t EventBytes() const noexcept { return eventBytes; }

private:
	struct Client {
		std::unique_ptr<NetTransport> transport;
		bool welcomed = false;
		bool joined = false; // took its seat in the session (until its connection closes)
		uint8_t seat = 0;
		uint32_t acked = 0; // newest view tick the client holds, 0 none
		bool ackedAny = false;
		std::deque<std::pair<uint32_t, std::vector<uint8_t>>> history; // views sent, oldest first
		uint32_t lastSent = 0;
	};
	void Handle(Client& client, const ClientNet::Message& message);
	void SendView(Client& client);
	void Drop(Client& client, const std::string& why);

	Valhalla::Server& server;
	std::unique_ptr<NetListener> listener;
	std::vector<Client> clients;
	std::vector<uint8_t> delta; // reused
	uint64_t viewBytes = 0;
	uint64_t rawViewBytes = 0;
	uint64_t keyViews = 0;
	uint64_t eventBytes = 0;
};

class LinkClient {
public:
	LinkClient(std::unique_ptr<NetTransport> transport, uint8_t seat = ClientNet::AnySeat);

	/** Reads what arrived and applies it to world (views, events); acknowledges views. */
	void Poll(ClientWorld& world, uint64_t nowMs);
	/** This frame's commands (a SerializeCommands() list); false if not connected. */
	bool SendCommands(const std::vector<uint8_t>& list);
	/**
	 * Views are acknowledged as they arrive unless deferred: then Acknowledge() does it, after
	 * the commands a view led to were sent (a lockstep server then has them before its next tick).
	 */
	void DeferAcknowledgements(bool defer) noexcept { deferAcks = defer; }
	void Acknowledge();

	bool Open() const { return transport && transport->IsOpen() && !failed; }
	bool Welcomed() const noexcept { return welcomed; }
	const ClientNet::Message& Welcome() const noexcept { return welcome; }
	const std::string& Error() const noexcept { return error; }
	uint64_t BytesReceived() const noexcept { return bytesReceived; }
	uint64_t ViewsMissed() const noexcept { return viewsMissed; }

private:
	void Fail(const std::string& why);
	bool Handle(const ClientNet::Message& message, ClientWorld& world, uint64_t nowMs);

	std::unique_ptr<NetTransport> transport;
	bool welcomed = false;
	bool failed = false;
	ClientNet::Message welcome;
	std::string error;
	std::deque<std::pair<uint32_t, std::vector<uint8_t>>> history; // views by tick
	std::vector<uint8_t> rebuilt;
	uint64_t bytesReceived = 0;
	uint64_t viewsMissed = 0;
	bool deferAcks = false;
	bool ackPending = false;
	uint32_t ackTick = 0;
};

}

#endif
