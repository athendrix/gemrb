// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ClientProtocol.h"

#include "ValhallaServer.h"

#include <utility>

namespace GemRB {
namespace ClientNet {

	namespace {

		void Put8(std::vector<uint8_t>& out, uint8_t v)
		{
			out.push_back(v);
		}
		void Put16(std::vector<uint8_t>& out, uint16_t v)
		{
			out.push_back(uint8_t(v));
			out.push_back(uint8_t(v >> 8));
		}
		void Put32(std::vector<uint8_t>& out, uint32_t v)
		{
			Put16(out, uint16_t(v));
			Put16(out, uint16_t(v >> 16));
		}
		void Put64(std::vector<uint8_t>& out, uint64_t v)
		{
			Put32(out, uint32_t(v));
			Put32(out, uint32_t(v >> 32));
		}

		class In {
		public:
			explicit In(const std::vector<uint8_t>& bytes)
				: bytes(bytes) {}
			bool Has(size_t n) const noexcept { return n <= bytes.size() - pos; }
			bool U8(uint8_t& v)
			{
				if (!Has(1)) return false;
				v = bytes[pos++];
				return true;
			}
			bool U16(uint16_t& v)
			{
				if (!Has(2)) return false;
				v = uint16_t(bytes[pos] | bytes[pos + 1] << 8);
				pos += 2;
				return true;
			}
			bool U32(uint32_t& v)
			{
				uint16_t lo;
				uint16_t hi;
				if (!Has(4) || !U16(lo) || !U16(hi)) return false;
				v = uint32_t(lo) | uint32_t(hi) << 16;
				return true;
			}
			bool U64(uint64_t& v)
			{
				uint32_t lo;
				uint32_t hi;
				if (!Has(8) || !U32(lo) || !U32(hi)) return false;
				v = uint64_t(lo) | uint64_t(hi) << 32;
				return true;
			}
			bool Bytes(std::vector<uint8_t>& out, size_t n)
			{
				if (!Has(n)) return false;
				out.assign(bytes.begin() + std::ptrdiff_t(pos), bytes.begin() + std::ptrdiff_t(pos + n));
				pos += n;
				return true;
			}
			bool Done() const noexcept { return pos == bytes.size(); }

		private:
			const std::vector<uint8_t>& bytes;
			size_t pos = 0;
		};

		// a view or a delta of one: the raw view is at most MaxViewSize; a delta of it adds a
		// little (8 bytes of header, a few varints per run), never more than twice
		constexpr size_t MaxViewPayload = 2 * Valhalla::MaxViewSize + 64;

	}

	std::vector<uint8_t> Encode(const Message& m)
	{
		std::vector<uint8_t> out;
		Put8(out, uint8_t(m.type));
		switch (m.type) {
			case MessageType::Hello:
				Put32(out, HelloMagic);
				Put16(out, m.version);
				Put8(out, m.seat);
				Put8(out, m.viewVersions);
				break;
			case MessageType::Welcome:
				Put8(out, m.seat);
				Put8(out, m.seats);
				Put8(out, m.viewVersion);
				Put8(out, m.hostTicksPerSimTick);
				Put64(out, m.seed);
				break;
			case MessageType::View:
				Put32(out, m.tick);
				Put32(out, m.baseTick);
				Put32(out, uint32_t(m.payload.size()));
				out.insert(out.end(), m.payload.begin(), m.payload.end());
				break;
			case MessageType::Events:
				Put16(out, uint16_t(m.events.size()));
				for (const auto& event : m.events) {
					Put16(out, uint16_t(event.size()));
					out.insert(out.end(), event.begin(), event.end());
				}
				break;
			case MessageType::Commands:
				Put16(out, uint16_t(m.payload.size()));
				out.insert(out.end(), m.payload.begin(), m.payload.end());
				break;
			case MessageType::Ack:
				Put32(out, m.tick);
				break;
			case MessageType::Bye:
				{
					const size_t n = m.text.size() < 512 ? m.text.size() : 512;
					Put16(out, uint16_t(n));
					out.insert(out.end(), m.text.begin(), m.text.begin() + std::ptrdiff_t(n));
					break;
				}
		}
		return out;
	}

	bool Decode(const std::vector<uint8_t>& bytes, Message& out)
	{
		In in(bytes);
		Message m;
		uint8_t type;
		if (!in.U8(type)) return false;
		m.type = MessageType(type);
		switch (m.type) {
			case MessageType::Hello:
				{
					uint32_t magic;
					if (!in.U32(magic) || magic != HelloMagic || !in.U16(m.version) || !in.U8(m.seat) || !in.U8(m.viewVersions)) return false;
					break;
				}
			case MessageType::Welcome:
				if (!in.U8(m.seat) || !in.U8(m.seats) || !in.U8(m.viewVersion) || !in.U8(m.hostTicksPerSimTick) || !in.U64(m.seed)) return false;
				if (m.seats == 0 || m.seats > Valhalla::MaxSeats || m.seat >= m.seats) return false;
				break;
			case MessageType::View:
				{
					uint32_t length;
					if (!in.U32(m.tick) || !in.U32(m.baseTick) || !in.U32(length) || length > MaxViewPayload) return false;
					if (!in.Bytes(m.payload, length)) return false;
					break;
				}
			case MessageType::Events:
				{
					uint16_t count;
					if (!in.U16(count) || count > MaxEventsPerMessage || !in.Has(size_t(count) * 2)) return false;
					m.events.resize(count);
					for (auto& event : m.events) {
						uint16_t length;
						if (!in.U16(length) || length > MaxEventBytes || !in.Bytes(event, length)) return false;
					}
					break;
				}
			case MessageType::Commands:
				{
					uint16_t length;
					if (!in.U16(length) || length > MaxCommandBytes || !in.Bytes(m.payload, length)) return false;
					break;
				}
			case MessageType::Ack:
				if (!in.U32(m.tick)) return false;
				break;
			case MessageType::Bye:
				{
					uint16_t length;
					std::vector<uint8_t> text;
					if (!in.U16(length) || length > 512 || !in.Bytes(text, length)) return false;
					m.text.assign(text.begin(), text.end());
					break;
				}
			default:
				return false;
		}
		if (!in.Done()) return false;
		out = std::move(m);
		return true;
	}

	Message Hello(uint8_t seat)
	{
		Message m;
		m.type = MessageType::Hello;
		m.seat = seat;
		return m;
	}

	Message Welcome(uint8_t seat, uint8_t seats, uint8_t viewVersion, uint8_t hostTicksPerSimTick, uint64_t seed)
	{
		Message m;
		m.type = MessageType::Welcome;
		m.seat = seat;
		m.seats = seats;
		m.viewVersion = viewVersion;
		m.hostTicksPerSimTick = hostTicksPerSimTick;
		m.seed = seed;
		return m;
	}

	Message View(uint32_t tick, uint32_t baseTick, std::vector<uint8_t> payload)
	{
		Message m;
		m.type = MessageType::View;
		m.tick = tick;
		m.baseTick = baseTick;
		m.payload = std::move(payload);
		return m;
	}

	Message Events(std::vector<std::vector<uint8_t>> events)
	{
		Message m;
		m.type = MessageType::Events;
		m.events = std::move(events);
		return m;
	}

	Message Commands(std::vector<uint8_t> list)
	{
		Message m;
		m.type = MessageType::Commands;
		m.payload = std::move(list);
		return m;
	}

	Message Ack(uint32_t tick)
	{
		Message m;
		m.type = MessageType::Ack;
		m.tick = tick;
		return m;
	}

	Message Bye(std::string reason)
	{
		Message m;
		m.type = MessageType::Bye;
		m.text = std::move(reason);
		return m;
	}

}
}
