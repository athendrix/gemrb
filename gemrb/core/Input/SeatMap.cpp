// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Input/SeatMap.h"

namespace GemRB {

SeatMap::SeatMap(int count, bool share)
	: seatCount(count < 1 ? 1 : count), shareWhenFull(share)
{
}

SeatId SeatMap::Attach(InputDeviceId device, const std::string& guid)
{
	auto existing = devices.find(device);
	if (existing != devices.end()) {
		return existing->second.seat;
	}

	SeatId seat = NoSeat;
	if (!guid.empty()) {
		auto remembered = lastSeatOfGuid.find(guid);
		if (remembered != lastSeatOfGuid.end() && remembered->second < seatCount && !SeatHasDevice(remembered->second)) {
			seat = remembered->second;
		}
	}
	for (SeatId s = 0; seat == NoSeat && s < seatCount; ++s) {
		if (!SeatHasDevice(s)) seat = s;
	}
	if (seat == NoSeat && shareWhenFull) {
		seat = 0;
	}
	if (seat == NoSeat) {
		return NoSeat;
	}

	devices[device] = Entry { seat, guid };
	if (!guid.empty()) {
		lastSeatOfGuid[guid] = seat;
	}
	return seat;
}

void SeatMap::Detach(InputDeviceId device)
{
	devices.erase(device);
}

bool SeatMap::Assign(InputDeviceId device, SeatId seat)
{
	if (seat < 0 || seat >= seatCount) return false;
	auto it = devices.find(device);
	if (it == devices.end()) return false;
	it->second.seat = seat;
	if (!it->second.guid.empty()) {
		lastSeatOfGuid[it->second.guid] = seat;
	}
	return true;
}

SeatId SeatMap::SeatOf(InputDeviceId device) const
{
	auto it = devices.find(device);
	return it == devices.end() ? NoSeat : it->second.seat;
}

std::vector<InputDeviceId> SeatMap::DevicesOf(SeatId seat) const
{
	std::vector<InputDeviceId> result;
	for (const auto& dev : devices) {
		if (dev.second.seat == seat) result.push_back(dev.first);
	}
	return result;
}

bool SeatMap::SeatHasDevice(SeatId seat) const
{
	for (const auto& dev : devices) {
		if (dev.second.seat == seat) return true;
	}
	return false;
}

}
