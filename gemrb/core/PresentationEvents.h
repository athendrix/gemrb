// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// One-shot presentation from the simulation (fork/ARCHITECTURE.md S5, fork/VALHALLA.md): the
// places where the simulation starts a sound, prints to the message window, shows overhead text
// or opens, advances and closes a dialogue also report it to a sink, if one is installed. A
// headless session server collects these into its per-tick event queue; the normal game has no
// sink and nothing changes for it. A sink only observes: it must not change the game.

#ifndef PRESENTATIONEVENTS_H
#define PRESENTATIONEVENTS_H

#include "RGBAColor.h"
#include "exports.h"
#include "ie_types.h"

#include "Region.h"

#include "Strings/String.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace GemRB {

enum class PresentationEventType : uint8_t {
	Sound = 1, // a sound effect (resource, point if spatial)
	Speech = 2, // a voice line on the speech channel (resource)
	Text = 3, // message window / combat log text (text, colour, speaker)
	OverheadText = 4, // text over a scriptable's head (text, colour, speaker)
	DialogOpen = 5, // a dialogue started (resource, speaker, target)
	DialogState = 6, // the dialogue shows a state: its text and the player's choices
	DialogClose = 7, // the dialogue ended
	TextScreen = 8, // the GUI's text screen (chapter, dream) starts (resource, chapter)
	AttackRoll = 9 // as Text: an attack roll (5e), which each player's own options show or hide
};

struct PresentationEvent {
	PresentationEventType type = PresentationEventType::Sound;
	std::string resource; // sound or dialogue resource name
	String text;
	Color color;
	Point point;
	bool spatial = false;
	ieDword speaker = 0; // global IDs, 0 for none
	ieDword target = 0;
	ieStrRef strref = ieStrRef::INVALID;
	uint32_t serial = 0; // dialogue choice serial (DialogChoose commands name it)
	uint32_t chapter = 0; // TextScreen: the CHAPTER global
	std::vector<std::pair<int, String>> choices; // dialogue options: transition index, text
	std::vector<ieStrRef> choiceRefs; // the options' strrefs, as choices
	// DialogState: the state's button instead of (or after) options: 0 none, 1 continue, 2 end;
	// buttonChoice is the transition it picks (what the GUI's DialogOption variable holds)
	uint8_t button = 0;
	int buttonChoice = -1;
};

class GEM_EXPORT PresentationSink {
public:
	virtual ~PresentationSink() = default;
	virtual void Emit(const PresentationEvent& event) = 0;
};

/** The installed sink (nullptr: none, the default). Not owned. */
GEM_EXPORT void SetPresentationSink(PresentationSink* sink) noexcept;
GEM_EXPORT PresentationSink* GetPresentationSink() noexcept;

}

#endif
