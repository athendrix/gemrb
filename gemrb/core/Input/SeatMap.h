// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Controller mode: which input device drives which seat (local player).
// GemRB has one local player today, so the engine runs with one seat and every pad shares it;
// with more seats each newly attached pad takes the lowest free seat. Pure logic, unit tested.

#ifndef SEATMAP_H
#define SEATMAP_H

#include "exports.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace GemRB {

using InputDeviceId = int32_t; // SDL_JoystickID for pads; negative ids are reserved (keyboard/mouse = -1)
using SeatId = int;

constexpr InputDeviceId KeyboardMouseDevice = -1;
constexpr SeatId NoSeat = -1;

class GEM_EXPORT SeatMap {
public:
	/**
	 * seatCount: how many local seats exist (>= 1).
	 * When every seat already has a pad, an extra pad shares seat 0 (so two pads can drive one player,
	 * e.g. a pad plus a fight stick), unless shareWhenFull is false, in which case it gets no seat.
	 */
	explicit SeatMap(int seatCount = 1, bool shareWhenFull = true);

	int SeatCount() const { return seatCount; }

	/**
	 * Assigns a seat to a newly attached device and returns it (or NoSeat).
	 * guid identifies the physical pad across reconnects (SDL_JoystickGetGUIDString), so a pad that drops out
	 * and comes back gets its old seat if that seat has no other pad. Attaching an already attached id returns its seat.
	 */
	SeatId Attach(InputDeviceId device, const std::string& guid = std::string());
	void Detach(InputDeviceId device);
	/** Moves a device to another seat explicitly (e.g. from a "press A to join" screen). */
	bool Assign(InputDeviceId device, SeatId seat);

	SeatId SeatOf(InputDeviceId device) const;
	std::vector<InputDeviceId> DevicesOf(SeatId seat) const;
	bool SeatHasDevice(SeatId seat) const;

private:
	struct Entry {
		SeatId seat;
		std::string guid;
	};

	int seatCount;
	bool shareWhenFull;
	std::map<InputDeviceId, Entry> devices; // ordered, so DevicesOf is deterministic
	std::map<std::string, SeatId> lastSeatOfGuid;
};

}

#endif
