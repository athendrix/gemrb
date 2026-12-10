// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Controller mode: pad buttons, the actions they can trigger, and the binding table.
// Pure logic, no SDL and no engine state, so it can be unit tested. See fork/CONTROLLER.md.

#ifndef CONTROLLER_BINDINGS_H
#define CONTROLLER_BINDINGS_H

#include "exports.h"

#include <array>
#include <cstdint>
#include <string>

namespace GemRB {

// Buttons of an SDL GameController-style pad (Xbox names; PlayStation: A=Cross, B=Circle, X=Square, Y=Triangle).
// The order of the first 15 matches SDL_GameControllerButton. Triggers are analog on SDL and are turned into
// buttons with a threshold by the input layer.
enum class PadButton : uint8_t {
	A,
	B,
	X,
	Y,
	Back,
	Guide,
	Start,
	LeftStick,
	RightStick,
	LeftShoulder,
	RightShoulder,
	DPadUp,
	DPadDown,
	DPadLeft,
	DPadRight,
	LeftTrigger,
	RightTrigger,
	count
};

constexpr size_t PadButtonCount = static_cast<size_t>(PadButton::count);

enum class PadAction : uint8_t {
	None,
	Click, // left click at the seat's cursor (held: drag / selection rectangle)
	ClickAdd, // shift + left click (add to selection)
	Cancel, // right click at the cursor
	Escape, // Escape key (close window / game menu)
	Pause, // toggle pause
	PartyNext, // select the next party member alone
	PartyPrev,
	SelectAll,
	CenterCamera, // center the view on the selection
	NavUp, // move the cursor to the next interactive object / control in that direction
	NavDown,
	NavLeft,
	NavRight,
	Highlight, // held: highlight interactive objects (like Alt)
	Modifier, // held: use the modifier layer of the bindings
	TextInput, // open the soft keyboard
	KeyMap, // run a keymap.2da function by name, given as the argument (e.g. "Inventory")
	RadialMenu, // hold: open the radial quick menu (GUIScripts/RadialMenu.py); release picks the highlighted wedge
	count
};

struct GEM_EXPORT PadBinding {
	PadAction action = PadAction::None;
	std::string arg; // only for PadAction::KeyMap

	bool operator==(const PadBinding& other) const { return action == other.action && arg == other.arg; }
	bool operator!=(const PadBinding& other) const { return !(*this == other); }
};

/** Names as used in the bindings table (and by SDL_GameControllerGetStringForButton): "a", "dpup", "lefttrigger" ... */
GEM_EXPORT const char* PadButtonName(PadButton);
/** Case insensitive; returns PadButton::count if unknown. Also accepts PlayStation aliases (cross, circle, ...). */
GEM_EXPORT PadButton PadButtonFromName(const std::string&);
GEM_EXPORT const char* PadActionName(PadAction);
/**
 * Parses "click", "party_next", "keymap:Inventory", "none" (case insensitive for the action name).
 * Returns false (and leaves out untouched) if the action is unknown or keymap: lacks a name.
 */
GEM_EXPORT bool ParsePadBinding(const std::string& text, PadBinding& out);

/**
 * Two layers of button -> action: the base layer, and the modifier layer used while a button bound to
 * PadAction::Modifier is held. An empty (None) modifier-layer entry falls back to the base layer.
 */
class GEM_EXPORT ControllerBindings {
public:
	enum class Layer : uint8_t { Base,
				     Modifier };

	/** The default layout, also shipped as unhardcoded/shared/ctlbind.2da. */
	static ControllerBindings Defaults();

	const PadBinding& Lookup(PadButton btn, bool modifierHeld) const;
	const PadBinding& Get(PadButton btn, Layer layer) const;
	void Set(PadButton btn, Layer layer, PadBinding binding);
	void Clear();

	/**
	 * One row of the bindings table: button name, base action, modifier action ("*" or "" = none/fallback).
	 * Returns false and changes nothing if the button or one of the actions is unknown.
	 */
	bool SetFromRow(const std::string& button, const std::string& base, const std::string& modified);

private:
	std::array<PadBinding, PadButtonCount> base {};
	std::array<PadBinding, PadButtonCount> modified {};
};

}

#endif
