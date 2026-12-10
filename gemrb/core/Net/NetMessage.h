// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The lockstep protocol's messages (fork/NETPLAY.md). A message is a type byte and a body of
// fixed-width little-endian fields; transports carry whole messages (the socket transport adds
// a length prefix). Decoding checks every length and count against the input: peers are
// untrusted.

#ifndef NET_NETMESSAGE_H
#define NET_NETMESSAGE_H

#include "exports.h"

#include "Command.h"
#include "StateHash.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace GemRB {

enum class NetMessageType : uint8_t {
	None = 0,
	/** joiner → host: protocol magic and version, the seat asked for (NetAnySeat for any) */
	Hello = 1,
	/** host → joiner: the seat given, seat count, start tick (0: the loaded game's), seed, input delay, hash interval */
	Welcome = 2,
	/** the commands of seat for tick, possibly none ("no commands for tick T" counts) */
	TickCommands = 3,
	/** seat's state hash at the start of tick */
	Hash = 4,
	/** seat's per-section state hashes at the start of tick, sent once a mismatch is seen */
	HashSections = 5,
	/** the peer leaves; reason is for the log */
	Bye = 6,

	Count
};

constexpr uint32_t NetProtocolMagic = 0x504D5247; // "GRMP" in little-endian bytes
constexpr uint16_t NetProtocolVersion = 1;
constexpr uint8_t NetAnySeat = 0xFF;
/** Upper bound of one encoded message, checked by transports before buffering a message. */
constexpr size_t NetMaxMessageSize = 1 << 20;
constexpr size_t NetMaxSections = 1 << 16;
constexpr size_t NetMaxSectionName = 512;
constexpr size_t NetMaxReason = 1024;

/** One message; only the fields of its type are encoded. */
struct GEM_EXPORT NetMessage {
	NetMessageType type = NetMessageType::None;
	// Hello, Welcome
	uint16_t version = NetProtocolVersion;
	// Hello: the seat asked for; Welcome: the seat given; TickCommands, Hash, HashSections: the sender's
	uint8_t seat = NetAnySeat;
	// Welcome
	uint8_t seats = 0;
	uint64_t seed = 0;
	uint8_t inputDelay = 0;
	uint16_t hashEvery = 0;
	// Welcome (start tick), TickCommands, Hash, HashSections
	uint32_t tick = 0;
	// TickCommands
	std::vector<Command> commands;
	// Hash
	uint64_t hash = 0;
	// HashSections
	std::vector<StateHashSection> sections;
	// Bye
	std::string reason;

	static NetMessage Hello(uint8_t requestedSeat);
	static NetMessage Welcome(uint8_t seat, uint8_t seats, uint32_t startTick, uint64_t seed, uint8_t inputDelay, uint16_t hashEvery);
	static NetMessage TickCommands(uint32_t tick, uint8_t seat, std::vector<Command> commands);
	static NetMessage Hash(uint32_t tick, uint8_t seat, uint64_t hash);
	static NetMessage HashSections(uint32_t tick, uint8_t seat, std::vector<StateHashSection> sections);
	static NetMessage Bye(std::string reason);
};

GEM_EXPORT std::vector<uint8_t> EncodeNetMessage(const NetMessage& msg);
/** False (msg unspecified) if the bytes are not exactly one well-formed message. */
GEM_EXPORT bool DecodeNetMessage(const std::vector<uint8_t>& bytes, NetMessage& msg);
GEM_EXPORT const char* NetMessageTypeName(NetMessageType type);

}

#endif
