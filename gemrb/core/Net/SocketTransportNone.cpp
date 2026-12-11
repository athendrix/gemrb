// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The TCP transport where there are no sockets (WASI preview 1, the headless simulation in
// platforms/wasm): connecting and listening fail with an explanation, as for an unreachable peer.

#include "Net/SocketTransport.h"

namespace GemRB {

std::unique_ptr<SocketTransport> SocketTransport::Connect(const std::string&, uint16_t, std::string& error)
{
	error = "no TCP sockets on this platform";
	return nullptr;
}

SocketTransport::SocketTransport(NetSocketHandle socket, std::string peerName, bool connecting)
	: sock(socket), peerName(std::move(peerName)), open(false), connecting(connecting)
{}

SocketTransport::~SocketTransport() = default;

bool SocketTransport::Send(const std::vector<uint8_t>&)
{
	return false;
}

bool SocketTransport::Receive(std::vector<uint8_t>&)
{
	return false;
}

void SocketTransport::Pump()
{
	if (open && connecting) Fail("no TCP sockets on this platform");
}

void SocketTransport::Close()
{
	(void) sock; // never a real socket here
	open = false;
}

void SocketTransport::Fail(const std::string& why)
{
	error = why;
	open = false;
}

void SocketTransport::Flush()
{}

void SocketTransport::Read()
{}

std::unique_ptr<SocketListener> SocketListener::Listen(uint16_t, std::string& error, bool)
{
	error = "no TCP sockets on this platform";
	return nullptr;
}

SocketListener::~SocketListener()
{
	(void) sock;
}

std::unique_ptr<NetTransport> SocketListener::Accept()
{
	return nullptr;
}

}
