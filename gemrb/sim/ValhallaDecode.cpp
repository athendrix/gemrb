// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Reference decoders for the Valhalla session server's views and events (fork/VALHALLA.md).
// Everything they read is untrusted: every field is bounds-checked against the input, every
// count against what is left of it, and nothing is allocated before it is known to fit.

#include "ValhallaServer.h"

namespace GemRB {
namespace Valhalla {

	namespace {

		class Reader {
		public:
			Reader(const uint8_t* data, size_t size)
				: data(data), size(data ? size : 0) {}

			bool Has(size_t n) const noexcept { return n <= size - pos; }
			size_t Left() const noexcept { return size - pos; }

			bool U8(uint8_t& v)
			{
				if (!Has(1)) return false;
				v = data[pos++];
				return true;
			}
			bool U16(uint16_t& v)
			{
				if (!Has(2)) return false;
				v = uint16_t(data[pos] | data[pos + 1] << 8);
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
			bool I32(int32_t& v)
			{
				uint32_t u;
				if (!U32(u)) return false;
				v = int32_t(u);
				return true;
			}
			bool Name8(std::string& name)
			{
				if (!Has(8)) return false;
				size_t n = 0;
				while (n < 8 && data[pos + n]) {
					++n;
				}
				name.assign(reinterpret_cast<const char*>(data + pos), n);
				pos += 8;
				return true;
			}
			bool Text(std::string& text, bool shortLength = false)
			{
				size_t n;
				if (shortLength) {
					uint8_t len;
					if (!U8(len)) return false;
					n = len;
				} else {
					uint16_t len;
					if (!U16(len)) return false;
					n = len;
				}
				if (!Has(n)) return false;
				text.assign(reinterpret_cast<const char*>(data + pos), n);
				pos += n;
				return true;
			}
			bool Skip(size_t n)
			{
				if (!Has(n)) return false;
				pos += n;
				return true;
			}

		private:
			const uint8_t* data;
			size_t size;
			size_t pos = 0;
		};

	}

	bool DecodeView(const uint8_t* data, size_t size, ViewData& out)
	{
		Reader r(data, size);
		ViewData view;
		uint32_t magic;
		uint16_t headerSize;
		uint32_t length;
		uint8_t areaCount;
		uint8_t partySize;
		if (!r.U32(magic) || magic != ViewMagic || !r.U16(view.version) || view.version != ViewVersion) return false;
		if (!r.U16(headerSize) || headerSize != ViewHeaderSize || !r.U32(length) || length != size) return false;
		if (!r.U32(view.tick) || !r.U32(view.gameTime) || !r.U64(view.hash) || !r.U8(view.seat) || !r.U8(view.flags)) return false;
		if (!r.U8(areaCount) || !r.U8(partySize) || !r.U32(view.partyGold) || !r.U8(view.hostTicksPerSimTick) || !r.U8(view.seats)) return false;
		if (!r.Skip(2)) return false;

		if (!r.Has(size_t(partySize) * ViewPartySize)) return false;
		view.party.resize(partySize);
		for (ViewPartyMember& pc : view.party) {
			if (!r.U32(pc.id) || !r.U8(pc.slot) || !r.U8(pc.owner) || !r.U8(pc.flags) || !r.U8(pc.area) || !r.Name8(pc.areaName)) return false;
			if (pc.area != 255 && pc.area >= areaCount) return false;
		}

		if (!r.Has(size_t(areaCount) * ViewAreaHeaderSize)) return false;
		view.areas.resize(areaCount);
		for (ViewArea& area : view.areas) {
			uint16_t actors;
			uint16_t doors;
			uint16_t containers;
			uint16_t projectiles;
			if (!r.Name8(area.name) || !r.U16(actors) || !r.U16(doors) || !r.U16(containers) || !r.U16(projectiles)) return false;
			const size_t bytes = size_t(actors) * ViewActorSize + size_t(doors) * ViewDoorSize + size_t(containers) * ViewContainerSize + size_t(projectiles) * ViewProjectileSize;
			if (!r.Has(bytes)) return false;
			area.actors.resize(actors);
			for (ViewActor& a : area.actors) {
				uint8_t reserved;
				if (!r.U32(a.id) || !r.I32(a.x) || !r.I32(a.y) || !r.U8(a.orientation) || !r.U8(a.stance) || !r.U16(a.animation)) return false;
				if (!r.I32(a.hp) || !r.I32(a.maxHp) || !r.U32(a.state) || !r.U32(a.name) || !r.U8(a.ea) || !r.U8(a.partySlot)) return false;
				if (!r.U8(a.flags) || !r.U8(reserved) || !r.U32(a.stanceTicks)) return false;
			}
			area.doors.resize(doors);
			for (ViewDoor& d : area.doors) {
				uint8_t open;
				if (!r.U32(d.id) || !r.U16(d.index) || !r.U8(open) || !r.Skip(1) || !r.U32(d.flags)) return false;
				d.open = open != 0;
			}
			area.containers.resize(containers);
			for (ViewContainer& c : area.containers) {
				if (!r.U32(c.id) || !r.U16(c.index) || !r.U16(c.type) || !r.I32(c.x) || !r.I32(c.y) || !r.U32(c.flags)) return false;
				if (!r.U16(c.items) || !r.Skip(2)) return false;
			}
			area.projectiles.resize(projectiles);
			for (ViewProjectile& p : area.projectiles) {
				if (!r.Name8(p.name) || !r.U16(p.type) || !r.U8(p.orientation) || !r.Skip(1) || !r.U32(p.caster) || !r.U32(p.target)) return false;
				if (!r.I32(p.x) || !r.I32(p.y) || !r.I32(p.z) || !r.I32(p.destX) || !r.I32(p.destY)) return false;
			}
		}
		if (r.Left() != 0) return false;
		out = std::move(view);
		return true;
	}

	bool DecodeEvent(const uint8_t* data, size_t size, EventData& out)
	{
		if (size > MaxEventSize) return false;
		Reader r(data, size);
		EventData event;
		uint8_t type;
		uint8_t version;
		if (!r.U8(type) || !r.U8(version) || version != EventVersion || !r.U32(event.tick)) return false;
		event.type = EventType(type);
		switch (event.type) {
			case EventType::Sound:
			case EventType::Speech:
				{
					uint8_t flags;
					if (!r.U8(flags) || !r.I32(event.x) || !r.I32(event.y) || !r.Text(event.resource, true)) return false;
					event.spatial = flags & 1;
					break;
				}
			case EventType::Text:
				if (!r.U32(event.color) || !r.U32(event.speaker) || !r.Text(event.text)) return false;
				break;
			case EventType::OverheadText:
				if (!r.U32(event.color) || !r.U32(event.speaker) || !r.I32(event.x) || !r.I32(event.y) || !r.Text(event.text)) return false;
				break;
			case EventType::DialogOpen:
				if (!r.U32(event.speaker) || !r.U32(event.target) || !r.Text(event.resource, true)) return false;
				break;
			case EventType::DialogState:
				{
					uint16_t count;
					if (!r.U32(event.serial) || !r.U32(event.speaker) || !r.U32(event.target) || !r.U32(event.strref)) return false;
					if (!r.Text(event.text) || !r.U16(count)) return false;
					// each choice takes at least 6 bytes: no allocation beyond what the input holds
					if (!r.Has(size_t(count) * 6)) return false;
					event.choices.resize(count);
					for (auto& choice : event.choices) {
						if (!r.I32(choice.first) || !r.Text(choice.second)) return false;
					}
					break;
				}
			case EventType::DialogClose:
				break;
			case EventType::AreaChange:
				if (!r.Name8(event.fromArea) || !r.Name8(event.toArea)) return false;
				break;
			case EventType::CommandRejected:
				{
					uint8_t reason;
					if (!r.U16(event.index) || !r.U8(reason) || !r.Text(event.text)) return false;
					if (reason < uint8_t(RejectReason::Malformed) || reason > uint8_t(RejectReason::NoSeat)) return false;
					event.reason = RejectReason(reason);
					break;
				}
			case EventType::EventsDropped:
				if (!r.U32(event.dropped)) return false;
				break;
			default:
				return false;
		}
		if (r.Left() != 0) return false;
		out = std::move(event);
		return true;
	}

}
}
