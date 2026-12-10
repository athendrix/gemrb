// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Controller mode: turns pad input into GUI events and party/camera commands, per seat.
// Enabled with ControllerMode=1 in GemRB.cfg; the SDL2 video driver forwards raw pad input here instead of using
// the legacy GamepadControl path. See fork/CONTROLLER.md for the bindings and design.

#ifndef CONTROLLERMODE_H
#define CONTROLLERMODE_H

#include "exports.h"
#include "globals.h"

#include "Region.h"

#include "Input/ControllerBindings.h"
#include "Input/PadNavigation.h"
#include "Input/SeatMap.h"

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace GemRB {

class Event;
class GameControl;
struct CoreSettings;

enum class PadAxis : uint8_t {
	LeftX,
	LeftY,
	RightX,
	RightY,
	TriggerLeft,
	TriggerRight,
	count
};

class GEM_EXPORT ControllerMode {
public:
	using Dispatcher = std::function<void(Event&&)>;

	struct Settings {
		float deadZoneL = 0.15f; // fractions of full deflection
		float deadZoneR = 0.15f;
		float cursorSpeed = 900.0f; // px/s
		float cameraSpeed = 1200.0f; // px/s
		bool snap = true;
		bool followSelection = true;
		int seats = 1;
	};

	static Settings SettingsFromConfig(const CoreSettings&);

	/** The running instance, or nullptr when controller mode is off. */
	static ControllerMode* Get();
	static ControllerMode* Create(const Settings&, Dispatcher);
	static void Destroy();

	ControllerMode(const Settings&, Dispatcher);

	// raw input, from the video driver
	void DeviceAdded(InputDeviceId, const std::string& guid = std::string());
	void DeviceRemoved(InputDeviceId);
	void AxisMotion(InputDeviceId, PadAxis, int16_t value);
	void ButtonEvent(InputDeviceId, PadButton, bool down);
	/** The real mouse moved: seat 0's cursor follows it. */
	void MouseMoved(const Point& screenPos);
	/** Per frame: cursor and camera sticks. */
	void Update(tick_t now, const Size& screen);

	const ControllerBindings& Bindings() const { return bindings; }
	void SetBindings(ControllerBindings b)
	{
		bindings = std::move(b);
		bindingsLoaded = true;
	}
	/** Loads ctlbind.2da (game override or unhardcoded/shared). Returns false and keeps the defaults if missing. */
	bool LoadBindingsTable();

	const SeatMap& Seats() const { return seatMap; }
	Point CursorPosition(SeatId) const;
	void SetCursorPosition(SeatId, const Point&);
	bool ModifierHeld(SeatId) const;

	/** Interactive objects of the current area that are on screen, in screen coordinates (actors, doors, containers, regions). */
	static std::vector<SnapTarget> CollectWorldTargets(const GameControl&);
	/** Party slots (0-based) that LB/RB may select: alive members in the current area. */
	static std::vector<bool> SelectableParty();

private:
	struct DeviceState {
		SeatId seat = NoSeat;
		std::array<int16_t, static_cast<size_t>(PadAxis::count)> axes {};
		std::array<bool, PadButtonCount> held {};
		std::array<PadBinding, PadButtonCount> pressedWith {}; // released with the binding it was pressed with
	};

	struct SeatState {
		VirtualCursor cursor;
		bool cursorInitialised = false;
		int modifierCount = 0;
		tick_t settleUntil = 0;
		Vec2f cameraRemainder;
	};

	void RunAction(SeatId seat, const PadBinding&, bool down);
	void Dispatch(Event&& e) const;
	void DispatchClick(SeatId seat, unsigned char mouseButton, bool down, int mod) const;
	void DispatchKey(unsigned short key, bool down) const;
	void Navigate(SeatId seat, NavDirection dir);
	void CycleSelection(int dir) const;
	void RunKeyMapFunction(const std::string& name) const;
	Vec2f SeatStick(SeatId seat, PadAxis xAxis, PadAxis yAxis, float deadZone) const;
	SeatState& SeatAt(SeatId seat);
	void EnsureCursor(SeatState&) const;

	Settings settings;
	Dispatcher dispatcher;
	ControllerBindings bindings = ControllerBindings::Defaults();
	bool bindingsLoaded = false;
	SeatMap seatMap;
	std::map<InputDeviceId, DeviceState> devices;
	std::vector<SeatState> seats;
	tick_t lastUpdate = 0;
};

}

#endif
