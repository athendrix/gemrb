// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Net/SocketTransport.h"

#include "Net/NetMessage.h"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
	#ifndef WIN32_LEAN_AND_MEAN
		#define WIN32_LEAN_AND_MEAN
	#endif
	#ifndef NOMINMAX
		#define NOMINMAX
	#endif
	#include <winsock2.h>
	#include <ws2tcpip.h>
#else
	#include <arpa/inet.h>
	#include <cerrno>
	#include <fcntl.h>
	#include <netdb.h>
	#include <netinet/in.h>
	#include <netinet/tcp.h>
	#include <poll.h>
	#include <sys/socket.h>
	#include <unistd.h>
#endif

namespace GemRB {

// --- the platform shim ---------------------------------------------------------------------

namespace {

#ifdef _WIN32
	const NetSocketHandle InvalidSocket = NetSocketHandle(INVALID_SOCKET);
	constexpr int SendFlags = 0;
	using SockLen = int;

	bool StartSockets()
	{
		static const bool started = []() {
			WSADATA data;
			return WSAStartup(MAKEWORD(2, 2), &data) == 0;
		}();
		return started;
	}
	int LastError()
	{
		return WSAGetLastError();
	}
	bool WouldBlock(int err)
	{
		return err == WSAEWOULDBLOCK;
	}
	bool ConnectPending(int err)
	{
		return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS;
	}
	void CloseSocket(NetSocketHandle sock)
	{
		closesocket(SOCKET(sock));
	}
	bool SetNonBlocking(NetSocketHandle sock)
	{
		u_long on = 1;
		return ioctlsocket(SOCKET(sock), FIONBIO, &on) == 0;
	}
	int PollOne(NetSocketHandle sock, short events, short& revents)
	{
		WSAPOLLFD fd {};
		fd.fd = SOCKET(sock);
		fd.events = events;
		int result = WSAPoll(&fd, 1, 0);
		revents = fd.revents;
		return result;
	}
#else
	const NetSocketHandle InvalidSocket = -1;
	#ifdef MSG_NOSIGNAL
	constexpr int SendFlags = MSG_NOSIGNAL;
	#else
	constexpr int SendFlags = 0; // SO_NOSIGPIPE is set on the socket instead
	#endif
	using SockLen = socklen_t;

	bool StartSockets()
	{
		return true;
	}
	int LastError()
	{
		return errno;
	}
	bool WouldBlock(int err)
	{
		return err == EAGAIN || err == EWOULDBLOCK || err == EINTR;
	}
	bool ConnectPending(int err)
	{
		return err == EINPROGRESS || err == EINTR;
	}
	void CloseSocket(NetSocketHandle sock)
	{
		close(sock);
	}
	bool SetNonBlocking(NetSocketHandle sock)
	{
		int flags = fcntl(sock, F_GETFL, 0);
		return flags >= 0 && fcntl(sock, F_SETFL, flags | O_NONBLOCK) == 0;
	}
	int PollOne(NetSocketHandle sock, short events, short& revents)
	{
		pollfd fd {};
		fd.fd = sock;
		fd.events = events;
		int result = poll(&fd, 1, 0);
		revents = fd.revents;
		return result;
	}
#endif

	void Configure(NetSocketHandle sock)
	{
		int on = 1;
		// lockstep messages are small and latency bound
		setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof(on));
#if !defined(_WIN32) && defined(SO_NOSIGPIPE)
		setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
	}

	std::string ErrorText(int err)
	{
#ifdef _WIN32
		return "socket error " + std::to_string(err);
#else
		return std::strerror(err);
#endif
	}

	// a peer that stops reading must not make us buffer without bound
	constexpr size_t MaxOutgoing = 16 * NetMaxMessageSize;
	constexpr size_t FrameHeader = 4;
}

// --- connection ----------------------------------------------------------------------------

SocketTransport::SocketTransport(NetSocketHandle socket, std::string peerName, bool connecting)
	: sock(socket), peerName(std::move(peerName)), connecting(connecting)
{
	Configure(sock);
}

SocketTransport::~SocketTransport()
{
	Close();
}

std::unique_ptr<SocketTransport> SocketTransport::Connect(const std::string& host, uint16_t port, std::string& error)
{
	if (!StartSockets()) {
		error = "cannot start the socket library";
		return nullptr;
	}
	addrinfo hints {};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	addrinfo* found = nullptr;
	std::string service = std::to_string(port);
	if (getaddrinfo(host.c_str(), service.c_str(), &hints, &found) != 0 || !found) {
		error = "cannot resolve " + host;
		return nullptr;
	}
	std::unique_ptr<SocketTransport> transport;
	error = "no usable address for " + host;
	for (const addrinfo* ai = found; ai && !transport; ai = ai->ai_next) {
		NetSocketHandle sock = NetSocketHandle(socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol));
		if (sock == InvalidSocket) continue;
		if (!SetNonBlocking(sock)) {
			CloseSocket(sock);
			continue;
		}
		int result = connect(sock, ai->ai_addr, SockLen(ai->ai_addrlen));
		if (result != 0 && !ConnectPending(LastError())) {
			error = "cannot connect to " + host + ": " + ErrorText(LastError());
			CloseSocket(sock);
			continue;
		}
		transport = std::make_unique<SocketTransport>(sock, host + ":" + service, result != 0);
	}
	freeaddrinfo(found);
	if (transport) error.clear();
	return transport;
}

void SocketTransport::Fail(const std::string& why)
{
	if (open && error.empty()) error = why;
	Close();
}

void SocketTransport::Close()
{
	if (sock != InvalidSocket) {
		CloseSocket(sock);
		sock = InvalidSocket;
	}
	open = false;
	outgoing.clear();
}

bool SocketTransport::Send(const std::vector<uint8_t>& message)
{
	if (!open || message.size() > NetMaxMessageSize) return false;
	if (outgoing.size() + message.size() + FrameHeader > MaxOutgoing) {
		Fail("the peer is not reading");
		return false;
	}
	uint32_t length = uint32_t(message.size());
	for (int i = 0; i < 4; ++i) {
		outgoing.push_back(uint8_t(length >> (8 * i)));
	}
	outgoing.insert(outgoing.end(), message.begin(), message.end());
	Flush();
	return open;
}

void SocketTransport::Flush()
{
	if (!open || connecting) return;
	size_t sent = 0;
	while (sent < outgoing.size()) {
		size_t chunk = std::min<size_t>(outgoing.size() - sent, 1 << 16);
		auto result = send(sock, reinterpret_cast<const char*>(outgoing.data() + sent), int(chunk), SendFlags);
		if (result < 0) {
			int err = LastError();
			if (WouldBlock(err)) break;
			Fail("send: " + ErrorText(err));
			return;
		}
		sent += size_t(result);
	}
	outgoing.erase(outgoing.begin(), outgoing.begin() + sent);
}

void SocketTransport::Read()
{
	if (!open || connecting) return;
	uint8_t buffer[1 << 16];
	// stop reading while plenty waits to be taken (Receive() frees it)
	while (incoming.size() < 4 * NetMaxMessageSize) {
		auto result = recv(sock, reinterpret_cast<char*>(buffer), int(sizeof(buffer)), 0);
		if (result == 0) {
			// closed by the peer: what arrived can still be taken
			if (sock != InvalidSocket) {
				CloseSocket(sock);
				sock = InvalidSocket;
			}
			open = false;
			if (error.empty()) error = "closed by the peer";
			return;
		}
		if (result < 0) {
			int err = LastError();
			if (WouldBlock(err)) return;
			// keep what arrived; the connection is gone
			std::vector<uint8_t> keep = std::move(incoming);
			Fail("recv: " + ErrorText(err));
			incoming = std::move(keep);
			return;
		}
		incoming.insert(incoming.end(), buffer, buffer + result);
	}
}

void SocketTransport::Pump()
{
	if (open && connecting) {
		short revents = 0;
		int ready = PollOne(sock, POLLOUT, revents);
		if (ready < 0) {
			Fail("poll: " + ErrorText(LastError()));
			return;
		}
		if (ready == 0) return; // still connecting
		int err = 0;
		SockLen length = sizeof(err);
		if (getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &length) != 0 || err != 0 ||
		    (revents & (POLLERR | POLLHUP))) {
			Fail("cannot connect to " + peerName + (err ? ": " + ErrorText(err) : std::string()));
			return;
		}
		connecting = false;
	}
	Flush();
	Read();
}

bool SocketTransport::Receive(std::vector<uint8_t>& message)
{
	Pump();
	if (incoming.size() < FrameHeader) return false;
	uint32_t length = 0;
	for (int i = 0; i < 4; ++i) {
		length |= uint32_t(incoming[i]) << (8 * i);
	}
	if (length > NetMaxMessageSize) {
		// untrusted input: an absurd length ends the connection, nothing is buffered for it
		incoming.clear();
		Fail("oversized message from " + peerName);
		return false;
	}
	if (incoming.size() < FrameHeader + length) return false;
	message.assign(incoming.begin() + FrameHeader, incoming.begin() + FrameHeader + length);
	incoming.erase(incoming.begin(), incoming.begin() + FrameHeader + length);
	return true;
}

// --- listener ------------------------------------------------------------------------------

std::unique_ptr<SocketListener> SocketListener::Listen(uint16_t port, std::string& error, bool loopbackOnly)
{
	if (!StartSockets()) {
		error = "cannot start the socket library";
		return nullptr;
	}
	NetSocketHandle sock = NetSocketHandle(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
	if (sock == InvalidSocket) {
		error = "socket: " + ErrorText(LastError());
		return nullptr;
	}
	int on = 1;
	setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof(on));
	sockaddr_in addr {};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = htonl(loopbackOnly ? INADDR_LOOPBACK : INADDR_ANY);
	if (bind(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 || listen(sock, 4) != 0 ||
	    !SetNonBlocking(sock)) {
		error = "cannot listen on port " + std::to_string(port) + ": " + ErrorText(LastError());
		CloseSocket(sock);
		return nullptr;
	}
	SockLen length = sizeof(addr);
	if (getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &length) != 0) {
		error = "getsockname: " + ErrorText(LastError());
		CloseSocket(sock);
		return nullptr;
	}
	return std::unique_ptr<SocketListener>(new SocketListener(sock, ntohs(addr.sin_port)));
}

SocketListener::~SocketListener()
{
	CloseSocket(sock);
}

std::unique_ptr<NetTransport> SocketListener::Accept()
{
	sockaddr_storage addr {};
	SockLen length = sizeof(addr);
	NetSocketHandle client = NetSocketHandle(accept(sock, reinterpret_cast<sockaddr*>(&addr), &length));
	if (client == InvalidSocket) return nullptr;
	if (!SetNonBlocking(client)) {
		CloseSocket(client);
		return nullptr;
	}
	char name[128] = "?";
	getnameinfo(reinterpret_cast<const sockaddr*>(&addr), length, name, sizeof(name), nullptr, 0, NI_NUMERICHOST);
	return std::make_unique<SocketTransport>(client, name);
}

}
