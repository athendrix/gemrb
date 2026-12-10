// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// TCP transport of the lockstep prototype: plain BSD sockets (a thin Winsock shim on Windows),
// non-blocking, every message framed by a 32-bit little-endian length. TCP gives the reliable,
// ordered delivery lockstep needs without a reliability layer of our own.

#ifndef NET_SOCKETTRANSPORT_H
#define NET_SOCKETTRANSPORT_H

#include "Net/NetTransport.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace GemRB {

#ifdef _WIN32
using NetSocketHandle = uintptr_t; // SOCKET
#else
using NetSocketHandle = int;
#endif

class GEM_EXPORT SocketTransport : public NetTransport {
public:
	/**
	 * Starts connecting to host:port (name or address); the connection completes in Pump().
	 * Null, with error set, if the address cannot be resolved or no socket can be made.
	 */
	static std::unique_ptr<SocketTransport> Connect(const std::string& host, uint16_t port, std::string& error);
	/** Takes ownership of a connected socket. */
	explicit SocketTransport(NetSocketHandle socket, std::string peerName, bool connecting = false);
	~SocketTransport() override;
	SocketTransport(const SocketTransport&) = delete;
	SocketTransport& operator=(const SocketTransport&) = delete;

	bool Send(const std::vector<uint8_t>& message) override;
	bool Receive(std::vector<uint8_t>& message) override;
	void Pump() override;
	bool IsOpen() const override { return open; }
	void Close() override;
	std::string Describe() const override { return "tcp " + peerName; }
	/** Why the connection closed, if it did on its own. */
	const std::string& Error() const noexcept { return error; }

private:
	void Fail(const std::string& why);
	void Flush();
	void Read();

	NetSocketHandle sock;
	std::string peerName;
	bool open = true;
	bool connecting;
	std::vector<uint8_t> outgoing;
	std::vector<uint8_t> incoming;
	std::string error;
};

class GEM_EXPORT SocketListener : public NetListener {
public:
	/** Listens on every IPv4 interface at port (0: any free port, see Port()). */
	static std::unique_ptr<SocketListener> Listen(uint16_t port, std::string& error, bool loopbackOnly = false);
	~SocketListener() override;
	SocketListener(const SocketListener&) = delete;
	SocketListener& operator=(const SocketListener&) = delete;

	std::unique_ptr<NetTransport> Accept() override;
	uint16_t Port() const noexcept { return port; }

private:
	SocketListener(NetSocketHandle sock, uint16_t port)
		: sock(sock), port(port) {}

	NetSocketHandle sock;
	uint16_t port;
};

}

#endif
