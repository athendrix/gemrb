// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Input/HostInput.h"

#include "Interface.h"

#include "GUI/EventMgr.h"
#include "Input/ControllerMode.h"

namespace GemRB {

namespace {

	constexpr int UsageLeftCtrl = 224;
	constexpr int UsageLeftShift = 225;
	constexpr int UsageLeftAlt = 226;
	constexpr int UsageRightCtrl = 228;
	constexpr int UsageRightShift = 229;
	constexpr int UsageRightAlt = 230;
	// SDL's key repeat as GemRB's SDL 1 driver asks for it (SDL_EnableKeyRepeat(500, 50))
	constexpr tick_t RepeatDelay = 500;
	constexpr tick_t RepeatInterval = 50;
	static_assert(size_t(PadAxis::count) == 6, "HostInputMapper keeps six axes");

	bool Held(const std::array<uint8_t, 32>& keys, int usage)
	{
		return usage >= 0 && usage < 256 && ((keys[size_t(usage) >> 3] >> (usage & 7)) & 1);
	}

	bool IsModifier(int usage)
	{
		return usage >= UsageLeftCtrl && usage <= 231;
	}

	// as the SDL drivers: in cutscenes only pointer motion, modified keys and the console get through
	bool BlocksEvents(bool motion, int mods)
	{
		if (!core || motion || mods != 0) return false;
		if (core->GetDictionary().Get("AskAndExit", 2) == 1) return false; // asking to quit
		if (!core->InCutSceneMode(false)) return false;
		if (core->IsConsoleWindowOpen() || core->PlayingMovie()) return false;
		return !core->IsFreezed();
	}

	// Valhalla's pad bits in PadButton order (A, B, X, Y, Back, Guide, Start, sticks, shoulders, D-pad)
	constexpr std::array<uint32_t, size_t(PadButton::LeftTrigger)> PadBits = {
		HostPadA, HostPadB, HostPadX, HostPadY, HostPadSelect, HostPadGuide, HostPadStart, HostPadL3, HostPadR3,
		HostPadL1, HostPadR1, HostPadUp, HostPadDown, HostPadLeft, HostPadRight
	};

}

int HostInputMapper::CharacterForUsage(int usage, bool shift)
{
	if (usage >= 4 && usage <= 29) return (shift ? 'A' : 'a') + (usage - 4);
	if (usage >= 30 && usage <= 39) {
		static const char plain[] = "1234567890";
		static const char shifted[] = "!@#$%^&*()";
		return (shift ? shifted : plain)[usage - 30];
	}
	switch (usage) {
		case 44:
			return ' ';
		case 45:
			return shift ? '_' : '-';
		case 46:
			return shift ? '+' : '=';
		case 47:
			return shift ? '{' : '[';
		case 48:
			return shift ? '}' : ']';
		case 49:
			return shift ? '|' : '\\';
		case 51:
			return shift ? ':' : ';';
		case 52:
			return shift ? '"' : '\'';
		case 53:
			return shift ? '~' : '`';
		case 54:
			return shift ? '<' : ',';
		case 55:
			return shift ? '>' : '.';
		case 56:
			return shift ? '?' : '/';
		case 84:
			return '/';
		case 85:
			return '*';
		case 86:
			return '-';
		case 87:
			return '+';
		case 99:
			return '.';
		default:
			break;
	}
	if (usage >= 89 && usage <= 97) return '1' + (usage - 89); // keypad, as with num lock
	if (usage == 98) return '0';
	return 0;
}

int HostInputMapper::KeyForUsage(int usage, bool shift)
{
	if (usage >= 58 && usage <= 69) return GEM_FUNCTIONX(1) + (usage - 58);
	switch (usage) {
		case 40:
		case 88:
			return GEM_RETURN;
		case 41:
			return GEM_ESCAPE;
		case 42:
			return GEM_BACKSP;
		case 43:
			return GEM_TAB;
		case 71:
			return GEM_GRAB;
		case 74:
			return GEM_HOME;
		case 75:
			return GEM_PGUP;
		case 76:
			return GEM_DELETE;
		case 77:
			return GEM_END;
		case 78:
			return GEM_PGDOWN;
		case 79:
			return GEM_RIGHT;
		case 80:
			return GEM_LEFT;
		case 81:
			return GEM_DOWN;
		case 82:
			return GEM_UP;
		case UsageLeftAlt:
		case UsageRightAlt:
			return GEM_ALT;
		default:
			break;
	}
	// printable keys: the unshifted character (as SDL's key symbols), letters lowercase
	const int c = CharacterForUsage(usage, false);
	(void) shift;
	return c;
}

void HostInputMapper::SetState(const HostInputState& state)
{
	// wheel steps of states that were never dispatched are kept
	const int wheel = fresh ? next.wheel : 0;
	const int wheelX = fresh ? next.wheelX : 0;
	next = state;
	next.wheel += wheel;
	next.wheelX += wheelX;
	fresh = true;
}

int HostInputMapper::Mods() const
{
	int mods = 0;
	if (Held(current.keys, UsageLeftShift) || Held(current.keys, UsageRightShift)) mods |= GEM_MOD_SHIFT;
	if (Held(current.keys, UsageLeftCtrl) || Held(current.keys, UsageRightCtrl)) mods |= GEM_MOD_CTRL;
	if (Held(current.keys, UsageLeftAlt) || Held(current.keys, UsageRightAlt)) mods |= GEM_MOD_ALT;
	return mods;
}

void HostInputMapper::Dispatch(tick_t now, const Size& screen, bool textInput, const Dispatcher& dispatch)
{
	if (fresh) {
		const HostInputState previous = current;
		current = next;
		fresh = false;
		if (!current.keyboard) current.keys.fill(0);
		const int mods = Mods();

		// the pointer: motion first, so a click lands where the pointer is now
		if (current.pointer) {
			current.position.x = Clamp(current.position.x, 0, std::max(screen.w - 1, 0));
			current.position.y = Clamp(current.position.y, 0, std::max(screen.h - 1, 0));
			if (!previous.pointer || current.position != previous.position) {
				if (ControllerMode* pads = ControllerMode::Get()) pads->MouseMoved(current.position);
				dispatch(EventMgr::CreateMouseMotionEvent(current.position, mods));
			}
			// Valhalla: 1 left, 2 right, 4 middle; GemRB: 1 action, 2 middle, 4 menu
			static const std::array<std::pair<uint8_t, EventButton>, 3> buttons = { { { 1, GEM_MB_ACTION }, { 2, GEM_MB_MENU }, { 4, GEM_MB_MIDDLE } } };
			const uint8_t was = previous.pointer ? previous.mouseButtons : 0;
			for (const auto& button : buttons) {
				const bool down = current.mouseButtons & button.first;
				if (down == bool(was & button.first)) continue;
				if (BlocksEvents(false, mods)) continue;
				dispatch(EventMgr::CreateMouseBtnEvent(current.position, button.second, down, mods));
			}
			if ((current.wheel || current.wheelX) && !BlocksEvents(false, mods)) {
				const int speed = core ? core->GetMouseScrollSpeed() : 1;
				const Point wheel(current.wheelX * speed, current.wheel * speed);
				dispatch(EventMgr::CreateMouseWheelEvent((mods & GEM_MOD_SHIFT) ? Point(wheel.y, wheel.x) : wheel));
			}
		} else if (previous.pointer && previous.mouseButtons) {
			// the mouse went away with buttons held
			for (const auto& button : { std::make_pair(uint8_t(1), EventButton(GEM_MB_ACTION)), std::make_pair(uint8_t(2), EventButton(GEM_MB_MENU)), std::make_pair(uint8_t(4), EventButton(GEM_MB_MIDDLE)) }) {
				if (previous.mouseButtons & button.first) dispatch(EventMgr::CreateMouseBtnEvent(previous.position, button.second, false, mods));
			}
		}
		current.wheel = 0;
		current.wheelX = 0;

		// keys, modifiers first (GemRB reads the modifier state from the events)
		for (int pass = 0; pass < 2; ++pass) {
			for (int usage = 4; usage < 256; ++usage) {
				const bool down = Held(current.keys, usage);
				if (down == Held(previous.keys, usage) || IsModifier(usage) != (pass == 0)) continue;
				const int key = KeyForUsage(usage, mods & GEM_MOD_SHIFT);
				if (down) {
					repeatUsage = IsModifier(usage) ? repeatUsage : usage;
					repeatAt = now + RepeatDelay;
				} else if (usage == repeatUsage) {
					repeatUsage = -1;
				}
				if (!key) continue;
				if (BlocksEvents(false, mods)) continue;
				const int character = CharacterForUsage(usage, mods & GEM_MOD_SHIFT);
				if (down && character && textInput) {
					// SDL sends typed text as text, and the key only with a modifier held
					if (mods == 0 || mods == GEM_MOD_SHIFT) {
						const char text[2] = { char(character), 0 };
						dispatch(EventMgr::CreateTextEvent(text));
					}
					if (mods == 0) continue;
				}
				dispatch(EventMgr::CreateKeyEvent(KeyboardKey(key), down, mods));
			}
		}
	}
	Keys(now, textInput, dispatch);
	Pad(now, screen, dispatch);
}

void HostInputMapper::Keys(tick_t now, bool textInput, const Dispatcher& dispatch)
{
	// held keys repeat (backspace in a text field, arrows scrolling)
	if (repeatUsage < 0 || !Held(current.keys, repeatUsage) || now < repeatAt) return;
	const int mods = Mods();
	repeatAt = std::max(repeatAt + RepeatInterval, now);
	const int key = KeyForUsage(repeatUsage, mods & GEM_MOD_SHIFT);
	if (!key || BlocksEvents(false, mods)) return;
	const int character = CharacterForUsage(repeatUsage, mods & GEM_MOD_SHIFT);
	if (character && textInput && (mods == 0 || mods == GEM_MOD_SHIFT)) {
		const char text[2] = { char(character), 0 };
		dispatch(EventMgr::CreateTextEvent(text));
		if (mods == 0) return;
	}
	dispatch(EventMgr::CreateKeyEvent(KeyboardKey(key), true, mods));
}

void HostInputMapper::Pad(tick_t now, const Size& screen, const Dispatcher& dispatch)
{
	if (!core || !core->config.ControllerMode) return; // pads drive the GUI through controller mode only
	ControllerMode* pads = ControllerMode::Get();
	if (!pads) {
		pads = ControllerMode::Create(ControllerMode::SettingsFromConfig(core->config), dispatch);
		if (!pads) return;
	}
	constexpr InputDeviceId device = 0;
	if (current.pad && !padAdded) {
		pads->DeviceAdded(device, "valhalla");
		padAdded = true;
	} else if (!current.pad && padAdded) {
		pads->DeviceRemoved(device);
		padAdded = false;
		padButtons = 0;
		padAxes.fill(0);
	}
	if (padAdded) {
		for (size_t i = 0; i < PadBits.size(); ++i) {
			const bool down = current.buttons & PadBits[i];
			if (down != bool(padButtons & PadBits[i])) pads->ButtonEvent(device, PadButton(i), down);
		}
		padButtons = current.buttons;
		// triggers: analog travel, or full travel for a pad with digital ones
		const auto trigger = [](uint8_t analog, bool digital) {
			return int16_t(analog ? int(analog) * 32767 / 255 : (digital ? 32767 : 0));
		};
		const std::array<int16_t, 6> axes = {
			current.lx, current.ly, current.rx, current.ry,
			trigger(current.lt, current.buttons & HostPadL2), trigger(current.rt, current.buttons & HostPadR2)
		};
		for (size_t i = 0; i < axes.size(); ++i) {
			if (axes[i] != padAxes[i]) pads->AxisMotion(device, PadAxis(i), axes[i]);
		}
		padAxes = axes;
	}
	pads->Update(now, screen);
}

}
