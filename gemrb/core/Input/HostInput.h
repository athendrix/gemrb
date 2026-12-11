// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Input that arrives as device states instead of events (fork/CLIENT.md, M5): Valhalla hands a
// client its seat's pad, pointer and held keys once per tick (SPEC §7). HostInputMapper turns
// the differences between two states into the GUI's events, as the SDL drivers do for SDL's:
// pointer motion and buttons, the wheel, keys (USB HID usages) with modifiers, key repeat and
// text input, and the pad through controller mode (fork/CONTROLLER.md).

#ifndef HOSTINPUT_H
#define HOSTINPUT_H

#include "exports.h"
#include "globals.h"

#include "Region.h"

#include <array>
#include <functional>

namespace GemRB {

struct Event;

struct HostInputState {
	// the pad (Valhalla's: buttons by position, sticks with +y down, analog triggers)
	bool pad = false;
	uint32_t buttons = 0;
	int16_t lx = 0;
	int16_t ly = 0;
	int16_t rx = 0;
	int16_t ry = 0;
	uint8_t lt = 0;
	uint8_t rt = 0;
	// the mouse, in screen pixels
	bool pointer = false;
	Point position;
	uint8_t mouseButtons = 0; // 1 left, 2 right, 4 middle
	int wheel = 0; // steps away from the user since the last state
	int wheelX = 0;
	// held keys by USB HID usage
	bool keyboard = false;
	std::array<uint8_t, 32> keys {};
};

// pad bits, as Valhalla numbers them (SPEC §7.2)
enum HostPadButton : uint32_t {
	HostPadA = 1u << 0,
	HostPadB = 1u << 1,
	HostPadX = 1u << 2,
	HostPadY = 1u << 3,
	HostPadL1 = 1u << 4,
	HostPadR1 = 1u << 5,
	HostPadL2 = 1u << 6,
	HostPadR2 = 1u << 7,
	HostPadSelect = 1u << 8,
	HostPadStart = 1u << 9,
	HostPadL3 = 1u << 10,
	HostPadR3 = 1u << 11,
	HostPadUp = 1u << 12,
	HostPadDown = 1u << 13,
	HostPadLeft = 1u << 14,
	HostPadRight = 1u << 15,
	HostPadGuide = 1u << 16
};

class GEM_EXPORT HostInputMapper {
public:
	using Dispatcher = std::function<void(Event&&)>;

	/** The devices' state of a new tick (taken by the next Dispatch()). */
	void SetState(const HostInputState& state);
	/** The events since the last call (and key repeat, the pad's cursor, which move with time). */
	void Dispatch(tick_t now, const Size& screen, bool textInput, const Dispatcher& dispatch);

	/** GemRB's key for a HID usage (0: none); shift picks the shifted character. */
	static int KeyForUsage(int usage, bool shift);
	/** The printable character of a HID usage (0: none). */
	static int CharacterForUsage(int usage, bool shift);

private:
	int Mods() const;
	void Keys(tick_t now, bool textInput, const Dispatcher& dispatch);
	void Pad(tick_t now, const Size& screen, const Dispatcher& dispatch);

	HostInputState next;
	HostInputState current;
	bool fresh = false;
	bool padAdded = false;
	uint32_t padButtons = 0;
	std::array<int16_t, 6> padAxes {};
	int repeatUsage = -1;
	tick_t repeatAt = 0;
};

}

#endif
