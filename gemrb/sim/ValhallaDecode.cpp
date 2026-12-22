// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Reference decoders for the Valhalla session server's views and events (fork/VALHALLA.md).
// Everything they read is untrusted: every field is bounds-checked against the input, every
// count against what is left of it, and nothing is allocated before it is known to fit.

#include "Game.h"
#include "ValhallaServer.h"

#include <algorithm>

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
			bool I16(int16_t& v)
			{
				uint16_t u;
				if (!U16(u)) return false;
				v = int16_t(u);
				return true;
			}
			// a u16 widened (version 2's quantised coordinates)
			bool U16To32(int32_t& v)
			{
				uint16_t u;
				if (!U16(u)) return false;
				v = u;
				return true;
			}
			bool Bytes(void* dst, size_t n)
			{
				if (!Has(n)) return false;
				std::copy(data + pos, data + pos + n, static_cast<uint8_t*>(dst));
				pos += n;
				return true;
			}
			const uint8_t* Here() const noexcept { return data + pos; }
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

	namespace {

		bool DecodeViewV2(Reader& r, size_t size, ViewData& view)
		{
			uint16_t headerSize;
			uint32_t length;
			uint8_t areaCount;
			uint8_t partySize;
			if (!r.U16(headerSize) || headerSize != ViewHeaderSize2 || !r.U32(length) || length != size) return false;
			if (!r.U32(view.tick) || !r.U32(view.gameTime) || !r.U64(view.hash) || !r.U8(view.seat) || !r.U8(view.flags)) return false;
			if (!r.U8(areaCount) || !r.U8(partySize) || !r.U32(view.partyGold) || !r.U8(view.hostTicksPerSimTick) || !r.U8(view.seats)) return false;
			if (!r.U16(view.sections) || !r.U32(view.lastSequence) || !r.I16(view.reputation) || !r.U16(view.activeSeats)) return false;
			if (view.sections & ~ViewSectionFog) return false;

			if (!r.Has(size_t(partySize) * ViewPartySize)) return false;
			view.party.resize(partySize);
			for (ViewPartyMember& pc : view.party) {
				if (!r.U32(pc.id) || !r.U8(pc.slot) || !r.U8(pc.owner) || !r.U8(pc.flags) || !r.U8(pc.area) || !r.Name8(pc.areaName)) return false;
				if (pc.area != 255 && pc.area >= areaCount) return false;
			}

			if (!r.Has(size_t(areaCount) * ViewAreaHeaderSize2)) return false;
			view.areas.resize(areaCount);
			for (ViewArea& area : view.areas) {
				uint16_t actors;
				uint16_t doors;
				uint16_t containers;
				uint16_t projectiles;
				uint16_t vfx;
				uint16_t animations;
				if (!r.Name8(area.name) || !r.U16(actors) || !r.U16(doors) || !r.U16(containers) || !r.U16(projectiles)) return false;
				if (!r.U16(vfx) || !r.U16(animations) || !r.Skip(4)) return false;
				const size_t bytes = size_t(actors) * ViewActorSize2 + size_t(doors) * ViewDoorSize + size_t(containers) * ViewContainerSize2 +
					size_t(projectiles) * ViewProjectileSize2 + size_t(vfx) * ViewVfxSize2 + size_t(animations) * ViewAnimationSize2;
				if (!r.Has(bytes)) return false;
				area.actors.resize(actors);
				for (ViewActor& a : area.actors) {
					uint16_t ticks;
					if (!r.U32(a.id) || !r.U16To32(a.x) || !r.U16To32(a.y) || !r.U8(a.orientation) || !r.U8(a.stance) || !r.U16(a.animation)) return false;
					int16_t hp;
					int16_t maxHp;
					if (!r.I16(hp) || !r.I16(maxHp) || !r.U32(a.state) || !r.U32(a.name) || !r.U8(a.ea) || !r.U8(a.partySlot)) return false;
					a.hp = hp;
					a.maxHp = maxHp;
					if (!r.U8(a.flags) || !r.U8(a.armourLevel) || !r.U16(ticks) || !r.Bytes(a.colors, 7) || !r.U8(a.translucency)) return false;
					a.stanceTicks = ticks;
					if (!r.Bytes(a.weaponRef, 2) || !r.Bytes(a.offhandRef, 2) || !r.Bytes(a.helmetRef, 2) || !r.U8(a.weaponType) || !r.U8(a.visual)) return false;
					if (!r.Skip(2)) return false;
				}
				area.doors.resize(doors);
				for (ViewDoor& d : area.doors) {
					uint8_t open;
					if (!r.U32(d.id) || !r.U16(d.index) || !r.U8(open) || !r.Skip(1) || !r.U32(d.flags)) return false;
					d.open = open != 0;
				}
				area.containers.resize(containers);
				for (ViewContainer& c : area.containers) {
					if (!r.U32(c.id) || !r.U16(c.index) || !r.U16(c.type) || !r.U16To32(c.x) || !r.U16To32(c.y) || !r.U32(c.flags)) return false;
					if (!r.U16(c.items) || !r.Skip(2)) return false;
					for (std::string& item : c.groundItems) {
						if (!r.Name8(item)) return false;
					}
				}
				area.projectiles.resize(projectiles);
				for (ViewProjectile& p : area.projectiles) {
					int16_t z;
					if (!r.Name8(p.name) || !r.U16(p.type) || !r.U8(p.orientation) || !r.U8(p.phase) || !r.U32(p.caster) || !r.U32(p.target)) return false;
					if (!r.U16To32(p.x) || !r.U16To32(p.y) || !r.I16(z) || !r.U16To32(p.destX) || !r.U16To32(p.destY) || !r.U16(p.travelTicks)) return false;
					p.z = z;
				}
				area.vfx.resize(vfx);
				for (ViewVfx& v : area.vfx) {
					int16_t z;
					if (!r.U32(v.owner) || !r.Name8(v.resource) || !r.U16To32(v.x) || !r.U16To32(v.y) || !r.I16(z) || !r.U8(v.phase)) return false;
					if (!r.U8(v.flags) || !r.U16(v.phaseTicks) || !r.U16(v.delayTicks)) return false;
					v.z = z;
				}
				area.animations.resize(animations);
				for (uint16_t& flags : area.animations) {
					if (!r.U16(flags)) return false;
				}
			}
			if (view.sections & ViewSectionFog) {
				if (areaCount == 0) return false;
				if (!r.U16(view.fog.width) || !r.U16(view.fog.height)) return false;
				const size_t bytes = (size_t(view.fog.width) * view.fog.height + 7) / 8;
				if (!r.Has(2 * bytes)) return false;
				view.fog.explored.resize(bytes);
				view.fog.visible.resize(bytes);
				if (!r.Bytes(view.fog.explored.data(), bytes) || !r.Bytes(view.fog.visible.data(), bytes)) return false;
			}
			return r.Left() == 0;
		}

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
		if (!r.U32(magic) || magic != ViewMagic || !r.U16(view.version)) return false;
		if (view.version == ViewVersion2) {
			if (!DecodeViewV2(r, size, view)) return false;
			out = std::move(view);
			return true;
		}
		if (view.version != ViewVersion) return false;
		if (!r.U16(headerSize) || headerSize != ViewHeaderSize || !r.U32(length) || length != size) return false;
		if (!r.U32(view.tick) || !r.U32(view.gameTime) || !r.U64(view.hash) || !r.U8(view.seat) || !r.U8(view.flags)) return false;
		if (!r.U8(areaCount) || !r.U8(partySize) || !r.U32(view.partyGold) || !r.U8(view.hostTicksPerSimTick) || !r.U8(view.seats)) return false;
		if (!r.U16(view.activeSeats)) return false;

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
			case EventType::AttackRoll:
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
					// each choice takes at least 10 bytes: no allocation beyond what the input holds
					if (!r.Has(size_t(count) * 10)) return false;
					event.choices.resize(count);
					event.choiceRefs.resize(count);
					for (size_t i = 0; i < count; ++i) {
						if (!r.I32(event.choices[i].first) || !r.U32(event.choiceRefs[i]) || !r.Text(event.choices[i].second)) return false;
					}
					if (!r.U8(event.button) || event.button > 2 || !r.I32(event.buttonChoice)) return false;
					break;
				}
			case EventType::DialogClose:
				break;
			case EventType::TextScreen:
				if (!r.U32(event.chapter) || !r.Text(event.resource, true) || !r.U32(event.serial)) return false;
				break;
			case EventType::AreaChange:
				if (!r.Name8(event.fromArea) || !r.Name8(event.toArea)) return false;
				break;
			case EventType::CommandRejected:
				{
					uint8_t reason;
					if (!r.U16(event.index) || !r.U8(reason) || !r.Text(event.text)) return false;
					if (reason < uint8_t(RejectReason::Malformed) || reason > uint8_t(RejectReason::NotPermitted)) return false;
					event.reason = RejectReason(reason);
					break;
				}
			case EventType::EventsDropped:
				if (!r.U32(event.dropped)) return false;
				break;
			case EventType::SequencerOffer:
				if (!r.U32(event.actor) || !r.U32(event.level) || !r.U32(event.param2) || !r.Name8(event.resource)) return false;
				break;
			case EventType::Detail:
				{
					if (!r.U32(event.subject) || !r.U32(event.version) || !r.U16(event.chunk) || !r.U16(event.chunks)) return false;
					if (!r.U32(event.total) || !r.U8(event.kind)) return false;
					if (event.chunks == 0 || event.chunks > MaxDetailChunks || event.chunk >= event.chunks) return false;
					if (event.total > MaxDetailSize || event.total > size_t(event.chunks) * DetailChunkPayload) return false;
					const size_t n = r.Left();
					if (n > DetailChunkPayload) return false;
					event.payload.assign(r.Here(), r.Here() + n);
					r.Skip(n);
					break;
				}
			case EventType::SaveFile:
				{
					uint16_t index = 0;
					uint16_t count = 0;
					std::string name;
					if (!r.U32(event.subject) || !r.U16(index) || !r.U16(count) || !r.U32(event.total) || !r.U32(event.serial)) return false;
					if (!r.Text(name, true)) return false;
					if (count == 0 || count > MaxSaveFiles || index >= count || name.empty() || name.size() > MaxSaveNameSize) return false;
					if (event.total > MaxSaveTransfer || event.serial > event.total) return false;
					const size_t n = r.Left();
					if (n > SaveChunkPayload || n > event.total - event.serial) return false;
					event.chunk = index;
					event.chunks = count;
					event.resource = std::move(name);
					event.payload.assign(r.Here(), r.Here() + n);
					r.Skip(n);
					break;
				}
			case EventType::SaveReady:
				if (!r.U32(event.subject) || !r.U8(event.kind) || !r.Text(event.text, true) || !r.Text(event.resource, true)) return false;
				if (!r.U16(event.chunks) || !r.U32(event.total)) return false;
				if (event.kind < uint8_t(SaveAction::Join) || event.kind > uint8_t(SaveAction::Assets)) return false;
				if (event.text.empty() || event.text.size() > MaxSaveFolderName || event.chunks > MaxSaveFiles || event.total > MaxSaveTransfer) return false;
				break;
			case EventType::Session:
				{
					uint8_t phase = 0;
					uint8_t campaign = 0;
					uint8_t count = 0;
					if (!r.U8(phase) || !r.U8(campaign) || !r.U8(event.hostSeat) || !r.U8(event.partySize) || !r.U8(event.partyMax)) return false;
					if (!r.U16(event.owners) || !r.U16(event.pendingSeats) || !r.U32(event.serial) || !r.U8(count)) return false;
					if (phase > uint8_t(SessionPhase::CharGen) || campaign > uint8_t(SessionCampaign::SiegeOfDragonspear) || count > MaxSessionSaves) return false;
					event.phase = SessionPhase(phase);
					event.campaign = SessionCampaign(campaign);
					for (uint8_t i = 0; i < count; ++i) {
						std::string name;
						if (!r.Text(name, true) || name.empty() || name.size() > MaxSaveFolderName) return false;
						event.saves.push_back(std::move(name));
					}
					if (!r.U16(event.convertedSeats)) return false;
					break;
				}
			case EventType::AbilityRoll:
				if (!r.U32(event.serial)) return false;
				for (uint8_t& score : event.scores) {
					if (!r.U8(score)) return false;
				}
				if (!r.U8(event.strExtra) || !r.U16(event.rollTotal)) return false;
				break;
			case EventType::ImportConversion:
				{
					if (!r.U32(event.serial) || !r.U8(event.kind) || event.kind > 2) return false;
					if (!r.Text(event.importName, true) || event.importName.size() > 8 || !r.Text(event.race, true) || event.race.size() > 32) return false;
					if (!r.U16(event.kit)) return false;
					for (uint8_t& score : event.scores) {
						if (!r.U8(score) || score > 25) return false;
					}
					if (!r.U8(event.strExtra) || event.strExtra > 100 || !r.Text(event.background, true) || event.background.size() > 64) return false;
					if (!r.Text(event.text) || event.text.size() > 600) return false;
					break;
				}
			case EventType::Permissions:
				{
					// u8 count (1 .. MaxSeats), then each seat's SeatPermission bits; the host's seat has them all
					uint8_t count = 0;
					if (!r.U8(count) || count == 0 || count > MaxSeats || !r.Has(count)) return false;
					event.permissions.resize(count);
					for (uint8_t& bits : event.permissions) {
						if (!r.U8(bits) || bits > SeatPermission::All) return false;
					}
					if (event.permissions[0] != SeatPermission::All) return false;
					break;
				}
			default:
				return false;
		}
		if (r.Left() != 0) return false;
		out = std::move(event);
		return true;
	}

	// --- details -------------------------------------------------------------------------------

	bool DetailAssembler::Add(const EventData& event, DetailBlob& done)
	{
		if (event.type != EventType::Detail) return false;
		auto it = partials.find(event.subject);
		if (event.chunk == 0) {
			// a new version replaces whatever was in progress for this subject
			if (it == partials.end()) {
				if (partials.size() >= MaxPartials) return false;
				it = partials.emplace(event.subject, Partial()).first;
			}
			Partial& p = it->second;
			p.version = event.version;
			p.next = 0;
			p.chunks = event.chunks;
			p.total = event.total;
			p.kind = event.kind;
			p.bytes.clear();
			p.bytes.reserve(event.total); // ≤ MaxDetailSize, checked when decoded
		} else if (it == partials.end()) {
			return false;
		}
		Partial& p = it->second;
		if (event.version != p.version || event.chunk != p.next || event.chunks != p.chunks || event.total != p.total || event.kind != p.kind) {
			partials.erase(it);
			return false;
		}
		const bool last = event.chunk + 1 == p.chunks;
		// every chunk but the last is full, the last one completes the total exactly
		if (last ? p.bytes.size() + event.payload.size() != p.total : event.payload.size() != DetailChunkPayload) {
			partials.erase(it);
			return false;
		}
		if (p.bytes.size() + event.payload.size() > p.total) {
			partials.erase(it);
			return false;
		}
		p.bytes.insert(p.bytes.end(), event.payload.begin(), event.payload.end());
		++p.next;
		if (!last) return false;
		done.subject = event.subject;
		done.version = p.version;
		done.kind = p.kind;
		done.bytes = std::move(p.bytes);
		partials.erase(it);
		return true;
	}

	bool DecodeActorDetail(const std::vector<uint8_t>& bytes, ActorDetail& out)
	{
		Reader r(bytes.data(), bytes.size());
		uint8_t format;
		uint32_t chrLength;
		uint16_t stats;
		if (!r.U8(format) || format != 1 || !r.U32(chrLength) || !r.Has(chrLength)) return false;
		ActorDetail detail;
		detail.chr.assign(r.Here(), r.Here() + chrLength);
		r.Skip(chrLength);
		if (!r.U16(stats) || stats != ModifiedStatCount || !r.Has(size_t(stats) * 4)) return false;
		detail.modified.resize(stats);
		for (uint32_t& v : detail.modified) {
			r.U32(v);
		}
		if (r.Left() != 0) {
			// the 5e reaction settings
			uint8_t count;
			// none only when the class feature section follows
			if (!r.U8(count) || count > MaxReactionSettings || (count == 0 && r.Left() == 0)) return false;
			for (uint8_t i = 0; i < count; ++i) {
				std::string key;
				uint8_t setting;
				if (!r.Name8(key) || key.empty() || !r.U8(setting) || setting > 2) return false;
				if (!detail.reactionSettings.emplace(std::move(key), setting).second) return false;
			}
		}
		if (r.Left() != 0) {
			// the 5e class feature state: metamagic, spent pools
			uint8_t count;
			if (!r.U8(detail.metamagic) || !r.U8(count) || count > MaxPools5e) return false;
			if (!detail.metamagic && !count) return false;
			for (uint8_t i = 0; i < count; ++i) {
				std::string key;
				uint8_t used;
				if (!r.Name8(key) || key.empty() || !r.U8(used) || used == 0) return false;
				if (!detail.poolsUsed.emplace(std::move(key), used).second) return false;
			}
		}
		if (r.Left() != 0) return false;
		out = std::move(detail);
		return true;
	}

	bool DecodeGameDetail(const std::vector<uint8_t>& bytes, GameDetail& out)
	{
		Reader r(bytes.data(), bytes.size());
		uint8_t format;
		uint16_t count;
		GameDetail detail;
		if (!r.U8(format) || format != 1 || !r.I32(detail.reputation) || !r.U8(detail.formation) || !r.U16(count)) return false;
		if (!r.Has(size_t(count) * 11)) return false;
		detail.journal.resize(count);
		for (JournalDetail& j : detail.journal) {
			if (!r.U32(j.strref) || !r.U32(j.gameTime) || !r.U8(j.chapter) || !r.U8(j.section) || !r.U8(j.group)) return false;
		}
		if (r.Left() != 0) {
			uint16_t notes;
			if (!r.U16(notes) || notes > Game::MaxPlayerNotes) return false;
			for (uint16_t i = 0; i < notes; ++i) {
				uint32_t strref;
				std::string text;
				if (!r.U32(strref) || !r.Text(text) || !Game::ValidPlayerNote(text)) return false;
				if (strref < Game::PlayerNoteBase || strref >= Game::PlayerNoteBase + Game::PlayerNoteRange) return false;
				if (!detail.notes.emplace(strref, std::move(text)).second) return false;
			}
			// no notes: the section is there for the text screen after it
			if (notes == 0 && r.Left() == 0) return false;
		}
		if (r.Left() != 0) {
			// the open text screen (fork/CLIENT.md §8a): a serial, the chapter, a plain table name
			if (!r.U32(detail.textScreen) || !r.U32(detail.textScreenChapter)) return false;
			if (!r.Text(detail.textScreenResource) || detail.textScreenResource.size() > 8) return false;
			// serial 0: no screen open, the section is there for the reaction prompts after it
			if (detail.textScreen == 0 && (detail.textScreenChapter != 0 || !detail.textScreenResource.empty() || r.Left() == 0)) return false;
		}
		if (r.Left() != 0) {
			// the 5e reaction prompts (none: the section is there for the turn-based fight after it)
			uint16_t count;
			if (!r.U16(count) || count > MaxReactionPrompts) return false;
			if (count == 0 && r.Left() == 0) return false;
			detail.reactionPrompts.resize(count);
			for (GameDetail::ReactionPrompt& prompt : detail.reactionPrompts) {
				if (!r.U32(prompt.id) || !r.U32(prompt.actor) || !r.U32(prompt.source) || !r.U32(prompt.tick)) return false;
				if (!r.Name8(prompt.reaction) || prompt.reaction.empty() || prompt.id == 0) return false;
			}
		}
		if (r.Left() != 0) {
			// the 5e turn-based fight
			GameDetail::TurnBased& tb = detail.turnBased;
			uint8_t suspended;
			uint16_t count;
			if (!r.U8(suspended) || suspended > 1 || !r.U32(tb.round) || !r.U32(tb.roundBase) || !r.U32(tb.turnSerial) || !r.U32(tb.turnStart)) return false;
			if (!r.U8(tb.flags) || !r.U32(tb.moved) || !r.U32(tb.moveBudget) || !r.U16(count) || !r.U16(tb.current)) return false;
			if (count == 0 || count > MaxTurnCombatants || tb.current >= count || !r.Has(size_t(count) * 9)) return false;
			tb.order.resize(count);
			for (GameDetail::TurnBased::Combatant& c : tb.order) {
				if (!r.U32(c.id) || !r.I32(c.initiative) || !r.U8(c.dex) || c.id == 0 || c.initiative < -100 || c.initiative > 100) return false;
			}
			tb.suspended = suspended != 0;
			tb.active = true;
		}
		if (r.Left() != 0) return false;
		out = std::move(detail);
		return true;
	}

	bool DecodeContainerDetail(const std::vector<uint8_t>& bytes, ContainerDetail& out)
	{
		Reader r(bytes.data(), bytes.size());
		uint8_t format;
		uint16_t count;
		ContainerDetail detail;
		if (!r.U8(format) || format != 1 || !r.U32(detail.opener) || !r.U32(detail.container) || !r.U16(detail.index)) return false;
		if (!r.Name8(detail.area) || !r.U16(detail.type) || !r.U32(detail.flags) || !r.U16(count)) return false;
		if (!r.Has(size_t(count) * ContainerItemSize)) return false;
		if (detail.container == 0 && count != 0) return false;
		detail.items.resize(count);
		for (ContainerItemDetail& item : detail.items) {
			if (!r.Name8(item.resref) || !r.U16(item.expired)) return false;
			for (uint16_t& usage : item.usages) {
				if (!r.U16(usage)) return false;
			}
			if (!r.U32(item.flags)) return false;
		}
		if (r.Left() != 0) return false;
		out = std::move(detail);
		return true;
	}

	bool DecodeStoreDetail(const std::vector<uint8_t>& bytes, StoreDetail& out)
	{
		Reader r(bytes.data(), bytes.size());
		uint8_t format;
		uint32_t length;
		uint16_t count;
		StoreDetail detail;
		if (!r.U8(format) || format != 1 || !r.U32(detail.owner) || !r.Name8(detail.name) || !r.U32(length) || !r.Has(length)) return false;
		detail.sto.assign(r.Here(), r.Here() + length);
		r.Skip(length);
		if (!r.U16(count) || !r.Has((size_t(count) + 7) / 8)) return false;
		// a store without a name has nothing; one with a name has its STO
		if (detail.name.empty() != detail.sto.empty() || (detail.name.empty() && count)) return false;
		detail.available.resize(count);
		const uint8_t* bits = r.Here();
		for (size_t i = 0; i < count; ++i) {
			detail.available[i] = bits[i / 8] & (1u << (i % 8));
		}
		r.Skip((size_t(count) + 7) / 8);
		if (!r.Has(size_t(count) * 3)) return false;
		detail.purchased.resize(count);
		detail.selected.resize(count);
		for (size_t i = 0; i < count; ++i) {
			uint8_t selected;
			if (!r.U16(detail.purchased[i]) || !r.U8(selected) || selected > 1) return false;
			detail.selected[i] = selected;
		}
		if (r.Left() != 0) return false;
		out = std::move(detail);
		return true;
	}

	// --- view deltas -----------------------------------------------------------------------------

	namespace {

		void PutVarint(std::vector<uint8_t>& out, size_t v)
		{
			while (v >= 0x80) {
				out.push_back(uint8_t(v | 0x80));
				v >>= 7;
			}
			out.push_back(uint8_t(v));
		}

		bool GetVarint(Reader& r, size_t& v)
		{
			v = 0;
			for (unsigned int shift = 0; shift < 35; shift += 7) {
				uint8_t b;
				if (!r.U8(b)) return false;
				v |= size_t(b & 0x7F) << shift;
				if (!(b & 0x80)) return true;
			}
			return false; // more than 5 bytes: not a length we produce
		}

	}

	void EncodeViewDelta(const uint8_t* base, size_t baseSize, const uint8_t* view, size_t size, std::vector<uint8_t>& out)
	{
		out.clear();
		const auto put32 = [&out](uint32_t v) {
			for (int i = 0; i < 4; ++i) {
				out.push_back(uint8_t(v >> (8 * i)));
			}
		};
		put32(uint32_t(size));
		put32(uint32_t(baseSize));
		const auto x = [&](size_t i) { return uint8_t(view[i] ^ (i < baseSize ? base[i] : 0)); };
		size_t i = 0;
		while (i < size) {
			size_t zeros = 0;
			while (i + zeros < size && x(i + zeros) == 0) {
				++zeros;
			}
			i += zeros;
			// literals up to the next run of at least 4 zeros (shorter runs are cheaper inline)
			size_t end = i;
			while (end < size) {
				if (x(end) == 0) {
					size_t run = 1;
					while (end + run < size && run < 4 && x(end + run) == 0) {
						++run;
					}
					if (run >= 4 || end + run == size) break;
					end += run;
				} else {
					++end;
				}
			}
			PutVarint(out, zeros);
			PutVarint(out, end - i);
			for (; i < end; ++i) {
				out.push_back(x(i));
			}
		}
	}

	bool ApplyViewDelta(const uint8_t* base, size_t baseSize, const uint8_t* delta, size_t deltaSize, std::vector<uint8_t>& out, size_t maxSize)
	{
		Reader r(delta, deltaSize);
		uint32_t size;
		uint32_t claimedBase;
		if (!r.U32(size) || !r.U32(claimedBase) || claimedBase != baseSize || size > maxSize) return false;
		if (!base && baseSize) return false;
		out.resize(size);
		size_t i = 0;
		const auto b = [&](size_t at) { return at < baseSize ? base[at] : uint8_t(0); };
		while (i < size) {
			size_t zeros;
			size_t literals;
			if (!GetVarint(r, zeros) || !GetVarint(r, literals)) return false;
			if (zeros > size - i) return false;
			for (size_t end = i + zeros; i < end; ++i) {
				out[i] = b(i);
			}
			if (literals > size - i || !r.Has(literals)) return false;
			if (zeros == 0 && literals == 0) return false; // no progress
			const uint8_t* lit = r.Here();
			for (size_t k = 0; k < literals; ++k, ++i) {
				out[i] = uint8_t(lit[k] ^ b(i));
			}
			r.Skip(literals);
		}
		return r.Left() == 0;
	}
}
}
