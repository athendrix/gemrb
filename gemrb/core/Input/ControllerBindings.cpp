// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Input/ControllerBindings.h"

#include <algorithm>
#include <cctype>

namespace GemRB {

static const char* const buttonNames[PadButtonCount] = {
	"a", "b", "x", "y", "back", "guide", "start", "leftstick", "rightstick", "leftshoulder", "rightshoulder",
	"dpup", "dpdown", "dpleft", "dpright", "lefttrigger", "righttrigger"
};

static const char* const actionNames[static_cast<size_t>(PadAction::count)] = {
	"none", "click", "click_add", "cancel", "escape", "pause", "party_next", "party_prev", "select_all",
	"center_camera", "nav_up", "nav_down", "nav_left", "nav_right", "highlight", "modifier", "text_input", "keymap",
	"radial_menu"
};

static std::string Lowered(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

static std::string Trimmed(const std::string& s)
{
	auto begin = s.find_first_not_of(" \t\r\n");
	if (begin == std::string::npos) return {};
	auto end = s.find_last_not_of(" \t\r\n");
	return s.substr(begin, end - begin + 1);
}

const char* PadButtonName(PadButton btn)
{
	if (btn >= PadButton::count) return "";
	return buttonNames[static_cast<size_t>(btn)];
}

PadButton PadButtonFromName(const std::string& name)
{
	std::string lname = Lowered(Trimmed(name));
	for (size_t i = 0; i < PadButtonCount; ++i) {
		if (lname == buttonNames[i]) return static_cast<PadButton>(i);
	}

	// friendly aliases, including PlayStation face buttons
	static const std::pair<const char*, PadButton> aliases[] = {
		{ "cross", PadButton::A }, { "circle", PadButton::B }, { "square", PadButton::X }, { "triangle", PadButton::Y }, { "select", PadButton::Back }, { "share", PadButton::Back }, { "options", PadButton::Start }, { "lb", PadButton::LeftShoulder }, { "rb", PadButton::RightShoulder }, { "l1", PadButton::LeftShoulder }, { "r1", PadButton::RightShoulder }, { "lt", PadButton::LeftTrigger }, { "rt", PadButton::RightTrigger }, { "l2", PadButton::LeftTrigger }, { "r2", PadButton::RightTrigger }, { "ls", PadButton::LeftStick }, { "rs", PadButton::RightStick }, { "l3", PadButton::LeftStick }, { "r3", PadButton::RightStick }
	};
	for (const auto& alias : aliases) {
		if (lname == alias.first) return alias.second;
	}
	return PadButton::count;
}

const char* PadActionName(PadAction action)
{
	if (action >= PadAction::count) return "";
	return actionNames[static_cast<size_t>(action)];
}

bool ParsePadBinding(const std::string& text, PadBinding& out)
{
	std::string t = Trimmed(text);
	std::string arg;
	auto colon = t.find(':');
	if (colon != std::string::npos) {
		arg = Trimmed(t.substr(colon + 1));
		t = Trimmed(t.substr(0, colon));
	}
	t = Lowered(t);
	if (t.empty() || t == "*") {
		t = "none";
	}

	for (size_t i = 0; i < static_cast<size_t>(PadAction::count); ++i) {
		if (t != actionNames[i]) continue;

		auto action = static_cast<PadAction>(i);
		if (action == PadAction::KeyMap) {
			if (arg.empty()) return false;
		} else if (!arg.empty()) {
			return false; // only keymap takes an argument
		}
		out.action = action;
		out.arg = arg;
		return true;
	}
	return false;
}

ControllerBindings ControllerBindings::Defaults()
{
	ControllerBindings b;
	// keep in sync with unhardcoded/shared/ctlbind.2da and fork/CONTROLLER.md
	b.SetFromRow("a", "click", "click_add");
	b.SetFromRow("b", "cancel", "escape");
	b.SetFromRow("x", "radial_menu", "keymap:Cast_Spell");
	b.SetFromRow("y", "keymap:Inventory", "keymap:Character_Record");
	b.SetFromRow("back", "keymap:Map", "keymap:Journal");
	b.SetFromRow("guide", "text_input", "*");
	b.SetFromRow("start", "pause", "keymap:Options");
	b.SetFromRow("leftstick", "select_all", "*");
	b.SetFromRow("rightstick", "center_camera", "keymap:End_Turn");
	b.SetFromRow("leftshoulder", "party_prev", "keymap:Special_Abilities");
	b.SetFromRow("rightshoulder", "party_next", "keymap:Group_Attack");
	b.SetFromRow("dpup", "nav_up", "keymap:Spell_Slot_1");
	b.SetFromRow("dpdown", "nav_down", "keymap:Item_Slot_1");
	b.SetFromRow("dpleft", "nav_left", "keymap:Weapon_Slot_1");
	b.SetFromRow("dpright", "nav_right", "keymap:Weapon_Slot_2");
	b.SetFromRow("lefttrigger", "modifier", "*");
	b.SetFromRow("righttrigger", "highlight", "*");
	return b;
}

const PadBinding& ControllerBindings::Lookup(PadButton btn, bool modifierHeld) const
{
	static const PadBinding none;
	if (btn >= PadButton::count) return none;
	size_t idx = static_cast<size_t>(btn);
	if (modifierHeld && modified[idx].action != PadAction::None) {
		return modified[idx];
	}
	return base[idx];
}

const PadBinding& ControllerBindings::Get(PadButton btn, Layer layer) const
{
	static const PadBinding none;
	if (btn >= PadButton::count) return none;
	size_t idx = static_cast<size_t>(btn);
	return layer == Layer::Base ? base[idx] : modified[idx];
}

void ControllerBindings::Set(PadButton btn, Layer layer, PadBinding binding)
{
	if (btn >= PadButton::count) return;
	size_t idx = static_cast<size_t>(btn);
	(layer == Layer::Base ? base[idx] : modified[idx]) = std::move(binding);
}

void ControllerBindings::Clear()
{
	base.fill(PadBinding());
	modified.fill(PadBinding());
}

bool ControllerBindings::SetFromRow(const std::string& button, const std::string& baseAction, const std::string& modAction)
{
	PadButton btn = PadButtonFromName(button);
	if (btn == PadButton::count) return false;

	PadBinding b;
	PadBinding m;
	if (!ParsePadBinding(baseAction, b) || !ParsePadBinding(modAction, m)) return false;
	// the modifier itself must stay held in both layers, so it can't be rebound on its own layer
	if (b.action == PadAction::Modifier) {
		m = PadBinding();
	}

	Set(btn, Layer::Base, std::move(b));
	Set(btn, Layer::Modifier, std::move(m));
	return true;
}

}
