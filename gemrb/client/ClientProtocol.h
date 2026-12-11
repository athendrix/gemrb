// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The native client link's messages (fork/CLIENT.md §3): what gemrb-server and gemrb-client
// exchange over a NetTransport (TCP or an in-process loopback). Valhalla's own client ABI
// carries the same views, events and command lists without this framing.
//
// Every message is untrusted: decoding checks every length and count against the input and
// accepts exactly one message with nothing left over.

#ifndef CLIENT_CLIENTPROTOCOL_H
#define CLIENT_CLIENTPROTOCOL_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace GemRB {
namespace ClientNet {

	constexpr uint32_t HelloMagic = 0x43425247; // "GRBC" little-endian
	constexpr uint16_t ProtocolVersion = 1;
	constexpr uint8_t AnySeat = 255;
	/** View versions a client takes (bit v-1 for version v). */
	constexpr uint8_t ViewVersionsV2 = 1u << 1;
	/** Events per Events message, and the size of one (Valhalla's event limit). */
	constexpr size_t MaxEventsPerMessage = 4096;
	constexpr size_t MaxEventBytes = 1024;
	/** A command list (Valhalla's largest command_max). */
	constexpr size_t MaxCommandBytes = 1024;
	/** Views kept on both sides to delta against. */
	constexpr size_t ViewHistory = 32;

	enum class MessageType : uint8_t {
		Hello = 'C', // client → server
		Welcome = 'W', // server → client
		View = 'V', // server → client
		Events = 'E', // server → client
		Commands = 'K', // client → server
		Ack = 'A', // client → server
		Bye = 'B' // either way
	};

	struct Message {
		MessageType type = MessageType::Bye;
		// Hello
		uint16_t version = ProtocolVersion;
		uint8_t seat = AnySeat; // Hello: requested; Welcome: assigned
		uint8_t viewVersions = ViewVersionsV2;
		// Welcome
		uint8_t seats = 0;
		uint8_t viewVersion = 0;
		uint8_t hostTicksPerSimTick = 0;
		uint64_t seed = 0;
		// View: tick, base tick (0: a key view), the view or a ViewDelta against the base
		uint32_t tick = 0;
		uint32_t baseTick = 0;
		std::vector<uint8_t> payload; // View, Commands
		// Events
		std::vector<std::vector<uint8_t>> events;
		// Ack: tick; Bye: text
		std::string text;
	};

	std::vector<uint8_t> Encode(const Message& message);
	/** False if bytes are not exactly one well-formed message. */
	bool Decode(const std::vector<uint8_t>& bytes, Message& message);

	Message Hello(uint8_t seat);
	Message Welcome(uint8_t seat, uint8_t seats, uint8_t viewVersion, uint8_t hostTicksPerSimTick, uint64_t seed);
	Message View(uint32_t tick, uint32_t baseTick, std::vector<uint8_t> payload);
	Message Events(std::vector<std::vector<uint8_t>> events);
	Message Commands(std::vector<uint8_t> list);
	Message Ack(uint32_t tick);
	Message Bye(std::string reason);

}
}

#endif
