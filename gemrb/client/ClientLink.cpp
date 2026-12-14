// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ClientLink.h"

#include "Game.h"
#include "ValhallaServer.h"

#include "Logging/Logging.h"

#include <algorithm>

namespace GemRB {

using namespace ClientNet;

// --- server side ----------------------------------------------------------------------------

LinkServer::LinkServer(Valhalla::Server& server, std::unique_ptr<NetListener> listener)
	: server(server), listener(std::move(listener))
{}

void LinkServer::AddClient(std::unique_ptr<NetTransport> transport)
{
	if (!transport) return;
	Client client;
	client.transport = std::move(transport);
	clients.push_back(std::move(client));
}

size_t LinkServer::Welcomed() const
{
	return size_t(std::count_if(clients.begin(), clients.end(), [](const Client& c) { return c.welcomed; }));
}

bool LinkServer::AllAcknowledged() const
{
	for (const Client& c : clients) {
		if (c.welcomed && (!c.ackedAny || c.acked != c.lastSent)) return false;
	}
	return true;
}

void LinkServer::Drop(Client& client, const std::string& why)
{
	Log(WARNING, "Link", "Dropping client {}: {}", client.transport->Describe(), why);
	client.transport->Send(Encode(Bye(why)));
	client.transport->Pump();
	client.transport->Close();
	client.welcomed = false;
}

void LinkServer::Poll()
{
	if (listener) {
		while (auto transport = listener->Accept()) {
			AddClient(std::move(transport));
		}
	}
	for (Client& client : clients) {
		client.transport->Pump();
		std::vector<uint8_t> bytes;
		// a bounded number per poll: a flooding client cannot starve the others
		for (int i = 0; i < 256 && client.transport->IsOpen() && client.transport->Receive(bytes); ++i) {
			Message message;
			if (!Decode(bytes, message)) {
				Drop(client, "malformed message");
				break;
			}
			Handle(client, message);
		}
	}
	for (Client& client : clients) {
		// a seat whose client went away leaves the session: the host gets its party members back
		if (client.joined && !client.transport->IsOpen()) {
			client.joined = false;
			server.SetSeatActive(client.seat, false);
		}
	}
	clients.erase(std::remove_if(clients.begin(), clients.end(), [](const Client& c) { return !c.transport->IsOpen(); }), clients.end());
}

void LinkServer::Handle(Client& client, const Message& message)
{
	switch (message.type) {
		case MessageType::Hello:
			{
				if (client.welcomed) {
					Drop(client, "a second hello");
					return;
				}
				if (message.version != ProtocolVersion || !(message.viewVersions & ViewVersionsV2)) {
					Drop(client, "unsupported protocol or view version");
					return;
				}
				const uint8_t seats = server.Config().seats;
				std::vector<bool> taken(seats, false);
				for (const Client& c : clients) {
					if (c.welcomed && c.seat < seats) taken[c.seat] = true;
				}
				int seat = -1;
				if (message.seat < seats && !taken[message.seat]) {
					seat = message.seat;
				} else if (message.seat == AnySeat) {
					for (uint8_t s = 0; s < seats; ++s) {
						if (!taken[s]) {
							seat = s;
							break;
						}
					}
				}
				if (seat < 0) {
					Drop(client, "no free seat");
					return;
				}
				client.seat = uint8_t(seat);
				client.welcomed = true;
				client.joined = true;
				server.SetSeatActive(client.seat, true, false); // the details follow below
				const auto& config = server.Config();
				client.transport->Send(Encode(ClientNet::Welcome(client.seat, seats, config.viewVersion,
										 uint8_t(std::min(config.hostTicksPerSimTick, 255u)), config.seed)));
				SendView(client); // the current state at once, as a key view
				{
					// and the details sent before it joined (they go out only when they change)
					std::vector<std::vector<uint8_t>> details = server.DetailsForJoin(client.seat);
					for (size_t from = 0; from < details.size(); from += MaxEventsPerMessage) {
						const size_t to = std::min(details.size(), from + MaxEventsPerMessage);
						client.transport->Send(Encode(ClientNet::Events(std::vector<std::vector<uint8_t>>(details.begin() + std::ptrdiff_t(from), details.begin() + std::ptrdiff_t(to)))));
					}
				}
				break;
			}
		case MessageType::Commands:
			if (!client.welcomed) {
				Drop(client, "commands before hello");
				return;
			}
			// the server's checks (decoding, size, seat, ownership, peer allowlist) apply
			if (commandObserver) commandObserver(client.seat, message.payload);
			server.Submit(client.seat, message.payload.data(), message.payload.size());
			break;
		case MessageType::Ack:
			if (!client.welcomed) return;
			client.acked = message.tick;
			client.ackedAny = true;
			break;
		case MessageType::Bye:
			client.transport->Close();
			break;
		default:
			Drop(client, "unexpected message");
			break;
	}
}

void LinkServer::SendView(Client& client)
{
	const std::vector<uint8_t>& view = server.View(client.seat);
	const uint32_t tick = server.GetGame() ? server.GetGame()->RealTime : 0;
	// the base: the newest view this client said it holds, if still kept
	const std::vector<uint8_t>* base = nullptr;
	// (0 is "none": a client asking for a key view, or holding only the very first view)
	if (client.ackedAny && client.acked != 0) {
		for (const auto& entry : client.history) {
			if (entry.first == client.acked) base = &entry.second;
		}
	}
	Message message;
	if (base) {
		Valhalla::EncodeViewDelta(base->data(), base->size(), view.data(), view.size(), delta);
		message = ClientNet::View(tick, client.acked, delta);
	} else {
		message = ClientNet::View(tick, 0, view);
		++keyViews;
	}
	const std::vector<uint8_t> bytes = Encode(message);
	viewBytes += bytes.size();
	rawViewBytes += view.size();
	client.transport->Send(bytes);
	client.lastSent = tick;
	if (!client.history.empty() && client.history.back().first == tick) {
		client.history.back().second = view;
	} else {
		client.history.emplace_back(tick, view);
	}
	while (client.history.size() > ViewHistory) {
		client.history.pop_front();
	}
}

void LinkServer::Publish()
{
	for (Client& client : clients) {
		if (!client.welcomed) continue;
		SendView(client);
		std::vector<std::vector<uint8_t>> events;
		for (const Valhalla::OutEvent& event : server.Events()) {
			if (event.seat != -1 && event.seat != client.seat) continue;
			events.push_back(event.bytes);
			eventBytes += event.bytes.size();
			if (events.size() == MaxEventsPerMessage) {
				client.transport->Send(Encode(ClientNet::Events(std::move(events))));
				events.clear();
			}
		}
		if (!events.empty()) {
			client.transport->Send(Encode(ClientNet::Events(std::move(events))));
		}
		client.transport->Pump();
	}
}

// --- client side ----------------------------------------------------------------------------

LinkClient::LinkClient(std::unique_ptr<NetTransport> t, uint8_t seat)
	: transport(std::move(t))
{
	if (transport) {
		transport->Send(Encode(Hello(seat)));
		transport->Pump();
	}
}

void LinkClient::Fail(const std::string& why)
{
	if (failed) return;
	failed = true;
	error = why;
	Log(ERROR, "Link", "Disconnected: {}", why);
	if (transport) {
		transport->Send(Encode(Bye(why)));
		transport->Pump();
		transport->Close();
	}
}

bool LinkClient::SendCommands(const std::vector<uint8_t>& list)
{
	if (!Open() || !welcomed || list.size() > MaxCommandBytes) return false;
	transport->Send(Encode(Commands(list)));
	transport->Pump();
	return true;
}

void LinkClient::Acknowledge()
{
	if (!ackPending || !transport || failed) return;
	ackPending = false;
	transport->Send(Encode(Ack(ackTick)));
	transport->Pump();
}

void LinkClient::Poll(ClientWorld& world, uint64_t nowMs)
{
	if (!transport || failed) return;
	transport->Pump();
	std::vector<uint8_t> bytes;
	for (int i = 0; i < 1024 && !failed && transport->Receive(bytes); ++i) {
		bytesReceived += bytes.size();
		Message message;
		if (!Decode(bytes, message)) {
			Fail("malformed message from the server");
			return;
		}
		if (!Handle(message, world, nowMs)) return;
	}
	transport->Pump();
}

bool LinkClient::Handle(const Message& message, ClientWorld& world, uint64_t nowMs)
{
	switch (message.type) {
		case MessageType::Welcome:
			if (welcomed) {
				Fail("a second welcome");
				return false;
			}
			welcomed = true;
			welcome = message;
			return true;
		case MessageType::View:
			{
				if (!welcomed) {
					Fail("a view before the welcome");
					return false;
				}
				const std::vector<uint8_t>* base = nullptr;
				if (message.baseTick != 0) {
					for (const auto& entry : history) {
						if (entry.first == message.baseTick) base = &entry.second;
					}
					if (!base) {
						// we no longer have it: ask for a key view
						++viewsMissed;
						transport->Send(Encode(Ack(0)));
						return true;
					}
					if (!Valhalla::ApplyViewDelta(base->data(), base->size(), message.payload.data(), message.payload.size(), rebuilt)) {
						Fail("a view delta that does not apply");
						return false;
					}
				} else {
					rebuilt = message.payload;
				}
				std::vector<uint8_t> view = rebuilt;
				if (!world.ApplyView(rebuilt, nowMs)) {
					Fail("a view that does not decode");
					return false;
				}
				history.emplace_back(message.tick, std::move(view));
				while (history.size() > ViewHistory) {
					history.pop_front();
				}
				if (deferAcks) {
					ackPending = true;
					ackTick = message.tick;
				} else {
					transport->Send(Encode(Ack(message.tick)));
				}
				return true;
			}
		case MessageType::Events:
			for (const auto& event : message.events) {
				// an event that does not decode is skipped (a newer server's type): not fatal
				world.ApplyEvent(event.data(), event.size());
			}
			return true;
		case MessageType::Bye:
			Fail("the server left: " + message.text);
			return false;
		default:
			Fail("unexpected message from the server");
			return false;
	}
}

}
