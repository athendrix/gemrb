// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Net/NetMessage.h"

#include <algorithm>

namespace GemRB {

NetMessage NetMessage::Hello(uint8_t requestedSeat)
{
	NetMessage msg;
	msg.type = NetMessageType::Hello;
	msg.seat = requestedSeat;
	return msg;
}

NetMessage NetMessage::Welcome(uint8_t seat, uint8_t seats, uint32_t startTick, uint64_t seed, uint8_t inputDelay, uint16_t hashEvery)
{
	NetMessage msg;
	msg.type = NetMessageType::Welcome;
	msg.seat = seat;
	msg.seats = seats;
	msg.tick = startTick;
	msg.seed = seed;
	msg.inputDelay = inputDelay;
	msg.hashEvery = hashEvery;
	return msg;
}

NetMessage NetMessage::TickCommands(uint32_t tick, uint8_t seat, std::vector<Command> commands)
{
	NetMessage msg;
	msg.type = NetMessageType::TickCommands;
	msg.tick = tick;
	msg.seat = seat;
	msg.commands = std::move(commands);
	return msg;
}

NetMessage NetMessage::Hash(uint32_t tick, uint8_t seat, uint64_t hash)
{
	NetMessage msg;
	msg.type = NetMessageType::Hash;
	msg.tick = tick;
	msg.seat = seat;
	msg.hash = hash;
	return msg;
}

NetMessage NetMessage::HashSections(uint32_t tick, uint8_t seat, std::vector<StateHashSection> sections)
{
	NetMessage msg;
	msg.type = NetMessageType::HashSections;
	msg.tick = tick;
	msg.seat = seat;
	msg.sections = std::move(sections);
	return msg;
}

NetMessage NetMessage::Bye(std::string reason)
{
	NetMessage msg;
	msg.type = NetMessageType::Bye;
	msg.reason = std::move(reason);
	return msg;
}

const char* NetMessageTypeName(NetMessageType type)
{
	switch (type) {
		case NetMessageType::Hello:
			return "Hello";
		case NetMessageType::Welcome:
			return "Welcome";
		case NetMessageType::TickCommands:
			return "TickCommands";
		case NetMessageType::Hash:
			return "Hash";
		case NetMessageType::HashSections:
			return "HashSections";
		case NetMessageType::Bye:
			return "Bye";
		default:
			return "?";
	}
}

namespace {

	class Writer {
	public:
		explicit Writer(std::vector<uint8_t>& out)
			: out(out) {}

		void U8(uint8_t value) { out.push_back(value); }
		void U16(uint16_t value) { Fixed(value, 2); }
		void U32(uint32_t value) { Fixed(value, 4); }
		void U64(uint64_t value) { Fixed(value, 8); }

		void Bytes(const uint8_t* data, size_t length)
		{
			U32(uint32_t(length));
			out.insert(out.end(), data, data + length);
		}

		void String(const std::string& str, size_t maxLength)
		{
			size_t length = std::min(str.size(), maxLength);
			Bytes(reinterpret_cast<const uint8_t*>(str.data()), length);
		}

	private:
		void Fixed(uint64_t value, int bytes)
		{
			for (int i = 0; i < bytes; ++i) {
				out.push_back(uint8_t(value >> (8 * i)));
			}
		}

		std::vector<uint8_t>& out;
	};

	class Reader {
	public:
		explicit Reader(const std::vector<uint8_t>& in)
			: in(in) {}

		bool U8(uint8_t& value)
		{
			uint64_t raw;
			if (!Fixed(raw, 1)) return false;
			value = uint8_t(raw);
			return true;
		}
		bool U16(uint16_t& value)
		{
			uint64_t raw;
			if (!Fixed(raw, 2)) return false;
			value = uint16_t(raw);
			return true;
		}
		bool U32(uint32_t& value)
		{
			uint64_t raw;
			if (!Fixed(raw, 4)) return false;
			value = uint32_t(raw);
			return true;
		}
		bool U64(uint64_t& value) { return Fixed(value, 8); }

		bool Bytes(std::vector<uint8_t>& value, size_t maxLength)
		{
			uint32_t length;
			if (!U32(length) || length > maxLength || length > Remaining()) return false;
			value.assign(in.begin() + pos, in.begin() + pos + length);
			pos += length;
			return true;
		}

		bool String(std::string& value, size_t maxLength)
		{
			uint32_t length;
			if (!U32(length) || length > maxLength || length > Remaining()) return false;
			value.assign(reinterpret_cast<const char*>(in.data()) + pos, length);
			pos += length;
			return true;
		}

		size_t Remaining() const { return in.size() - pos; }

	private:
		bool Fixed(uint64_t& value, size_t bytes)
		{
			if (Remaining() < bytes) return false;
			value = 0;
			for (size_t i = 0; i < bytes; ++i) {
				value |= uint64_t(in[pos + i]) << (8 * i);
			}
			pos += bytes;
			return true;
		}

		const std::vector<uint8_t>& in;
		size_t pos = 0;
	};

	// the smallest encoded section: an empty name and the hash
	constexpr size_t MinSectionSize = 4 + 8;
}

std::vector<uint8_t> EncodeNetMessage(const NetMessage& msg)
{
	std::vector<uint8_t> out;
	Writer w(out);
	w.U8(uint8_t(msg.type));
	switch (msg.type) {
		case NetMessageType::Hello:
			w.U32(NetProtocolMagic);
			w.U16(msg.version);
			w.U8(msg.seat);
			break;
		case NetMessageType::Welcome:
			w.U32(NetProtocolMagic);
			w.U16(msg.version);
			w.U8(msg.seat);
			w.U8(msg.seats);
			w.U32(msg.tick);
			w.U64(msg.seed);
			w.U8(msg.inputDelay);
			w.U16(msg.hashEvery);
			break;
		case NetMessageType::TickCommands:
			{
				w.U32(msg.tick);
				w.U8(msg.seat);
				std::vector<uint8_t> list = SerializeCommands(msg.commands);
				w.Bytes(list.data(), list.size());
				break;
			}
		case NetMessageType::Hash:
			w.U32(msg.tick);
			w.U8(msg.seat);
			w.U64(msg.hash);
			break;
		case NetMessageType::HashSections:
			{
				w.U32(msg.tick);
				w.U8(msg.seat);
				size_t count = std::min(msg.sections.size(), NetMaxSections);
				w.U32(uint32_t(count));
				for (size_t i = 0; i < count; ++i) {
					w.String(msg.sections[i].name, NetMaxSectionName);
					w.U64(msg.sections[i].hash);
				}
				break;
			}
		case NetMessageType::Bye:
			w.String(msg.reason, NetMaxReason);
			break;
		default:
			break;
	}
	return out;
}

bool DecodeNetMessage(const std::vector<uint8_t>& bytes, NetMessage& msg)
{
	if (bytes.size() > NetMaxMessageSize) return false;
	Reader r(bytes);
	uint8_t type;
	if (!r.U8(type) || type == uint8_t(NetMessageType::None) || type >= uint8_t(NetMessageType::Count)) {
		return false;
	}
	msg = NetMessage();
	msg.type = NetMessageType(type);
	uint32_t magic = 0;
	switch (msg.type) {
		case NetMessageType::Hello:
			if (!r.U32(magic) || magic != NetProtocolMagic || !r.U16(msg.version) || !r.U8(msg.seat)) return false;
			break;
		case NetMessageType::Welcome:
			if (!r.U32(magic) || magic != NetProtocolMagic || !r.U16(msg.version) || !r.U8(msg.seat) ||
			    !r.U8(msg.seats) || !r.U32(msg.tick) || !r.U64(msg.seed) || !r.U8(msg.inputDelay) ||
			    !r.U16(msg.hashEvery)) {
				return false;
			}
			break;
		case NetMessageType::TickCommands:
			{
				std::vector<uint8_t> list;
				if (!r.U32(msg.tick) || !r.U8(msg.seat) || !r.Bytes(list, NetMaxMessageSize)) return false;
				if (!DeserializeCommands(list, msg.commands)) return false;
				break;
			}
		case NetMessageType::Hash:
			if (!r.U32(msg.tick) || !r.U8(msg.seat) || !r.U64(msg.hash)) return false;
			break;
		case NetMessageType::HashSections:
			{
				uint32_t count;
				if (!r.U32(msg.tick) || !r.U8(msg.seat) || !r.U32(count)) return false;
				if (count > NetMaxSections || count > r.Remaining() / MinSectionSize) return false;
				msg.sections.resize(count);
				for (StateHashSection& section : msg.sections) {
					if (!r.String(section.name, NetMaxSectionName) || !r.U64(section.hash)) return false;
				}
				break;
			}
		case NetMessageType::Bye:
			if (!r.String(msg.reason, NetMaxReason)) return false;
			break;
		default:
			return false;
	}
	// exactly one message
	return r.Remaining() == 0;
}

}
