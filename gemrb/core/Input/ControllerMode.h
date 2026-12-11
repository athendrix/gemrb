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
#include "Input/RadialMenu.h"
#include "Input/SeatMap.h"

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace GemRB {

struct Event;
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

/** What the pad asks of the radial quick menu (GUIScripts/RadialMenu.py), see ControllerMode::RadialHandler. */
enum class RadialEvent : uint8_t {
	Open, // the menu button went down while the menu was closed
	Release, // the menu button that opened the menu was released (arg: highlighted wedge or -1)
	Highlight, // the stick or D-pad highlighted a wedge (arg: wedge)
	Activate, // confirm the highlighted wedge (A)
	Back, // previous ring, or close at the top (B)
	Page, // turn the page of a long ring (arg: -1 / +1; LB / RB)
	Close // close without picking (menu button pressed again, Escape)
};

class GEM_EXPORT ControllerMode {
public:
	using Dispatcher = std::function<void(Event&&)>;
	/**
	 * Receives the radial menu requests. The default runs the RadialMenu.py functions; the script answers
	 * through SetRadialWedges() / SetRadialSelection() (GemRB.SetRadialMenu*). Tests replace it.
	 */
	using RadialHandler = std::function<void(RadialEvent, int arg)>;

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

	// radial quick menu
	void SetRadialHandler(RadialHandler h) { radialHandler = std::move(h); }
	/** The script opened a ring with `count` wedges (0 = the menu is closed). While open the pad drives the menu. */
	void SetRadialWedges(int count);
	/** The script highlighted a wedge itself (pointer hover), so D-pad steps continue from there. */
	void SetRadialSelection(int index);
	const RadialSelector& Radial() const { return radial; }
	bool RadialOpen() const { return radial.IsOpen(); }
	/** Where to centre the menu: the first selected party member on screen, else the middle of the game view. */
	static Point RadialAnchor();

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
	/** A button pressed while the menu is open: steers the menu by its base-layer binding (A, B, LB/RB, D-pad). */
	void RadialButton(const PadBinding& base, const PadBinding& pressed);
	void NotifyRadial(RadialEvent, int arg = 0);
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
	RadialSelector radial;
	RadialHandler radialHandler;
	bool radialPressOpened = false; // the menu button currently held opened the menu (its release picks)
};

}

#endif
