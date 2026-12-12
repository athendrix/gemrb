// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The client world (fork/CLIENT.md §6): the decoded mirror of one seat's views, events and
// details, with no engine dependency. ClientPresenter turns it into engine objects; tests
// compare it with the server's views tick for tick.
//
// Everything applied is untrusted: a view or event that does not decode leaves the world as it
// was.

#ifndef CLIENT_CLIENTWORLD_H
#define CLIENT_CLIENTWORLD_H

#include "ValhallaServer.h"

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace GemRB {

class ClientWorld {
public:
	/** Where an actor is drawn: interpolated position and its latest record. */
	struct Pose {
		int x = 0;
		int y = 0;
		const Valhalla::ViewActor* actor = nullptr;
		size_t area = 0; // index into the latest view's areas
	};

	/** A view's bytes; nowMs is the local clock when it arrived (interpolation). */
	bool ApplyView(std::vector<uint8_t> bytes, uint64_t nowMs);
	/** One event; details are reassembled, the others queued for TakeEvents(). */
	bool ApplyEvent(const uint8_t* data, size_t size);

	bool HasView() const noexcept { return hasView; }
	const Valhalla::ViewData& Latest() const noexcept { return latest; }
	const std::vector<uint8_t>& LatestBytes() const noexcept { return latestBytes; }
	uint64_t LatestArrival() const noexcept { return latestArrival; }
	/** Views applied so far. */
	uint64_t Views() const noexcept { return views; }

	/** The latest record of actor id, or nullptr. */
	const Valhalla::ViewActor* Actor(uint32_t id) const;
	/**
	 * Actor id at render fraction alpha (0: the previous view, 1: the latest) between the last
	 * two views; snaps when the actor was not in the previous view, changed area, moved further
	 * than JumpDistance or the game is paused. False if the actor is not in the latest view.
	 */
	bool Interpolate(uint32_t id, float alpha, Pose& pose) const;
	/** The render fraction for a local time: elapsed since the latest view over one tick, clamped. */
	float Alpha(uint64_t nowMs, unsigned int tickMs) const;

	/**
	 * The dialogue the server shows (events 5–7; fork/CLIENT.md §8): who talks, the state's
	 * text and the options whose conditions the server evaluated, and the button (continue or
	 * end) with the transition it picks. Choices name the serial (DialogChoose commands).
	 */
	struct Dialogue {
		bool open = false;
		std::string resource;
		uint32_t initiator = 0; // the party member who started it (DialogOpen's speaker)
		uint32_t partner = 0; // whom it talks to (DialogOpen's target)
		bool shown = false; // a state arrived since it opened
		uint32_t serial = 0;
		uint32_t speaker = 0; // the state's speaker (the partner, or a linked dialogue's owner)
		uint32_t strref = 0xFFFFFFFF;
		std::string text;
		std::vector<std::pair<int32_t, std::string>> choices; // transition index, text
		std::vector<uint32_t> choiceRefs;
		uint8_t button = 0; // 0 none, 1 continue, 2 end
		int32_t buttonChoice = -1;
	};
	const Dialogue& CurrentDialogue() const noexcept { return dialogue; }

	/**
	 * The text screens the server started (event 8, fork/CLIENT.md §8a): the game stays paused
	 * until a player closes one, which the client's GUI does with its own text screen. Kept as
	 * state, not only as a queued event, so one that arrives while the client is still in its
	 * start screens is shown once it enters the game.
	 */
	struct TextScreen {
		uint32_t count = 0; // text screens started so far
		uint32_t serial = 0; // the server's serial (DismissTextScreen names it)
		bool open = false; // still open on the server (the game detail says when it closed)
		uint32_t tick = 0;
		uint32_t chapter = 0;
		std::string resource; // the text screen's table (empty: the chapter's)
	};
	const TextScreen& LatestTextScreen() const noexcept { return textScreen; }

	/** Events (other than details) in arrival order since the last call. */
	std::vector<Valhalla::EventData> TakeEvents();
	/** The newest complete detail of subject (actor ID, 0 the game), or nullptr. */
	const Valhalla::DetailBlob* Detail(uint32_t subject) const;
	/** Bumped whenever a detail completes. */
	uint64_t DetailGeneration() const noexcept { return detailGeneration; }
	/** Subjects whose detail completed since the last call. */
	std::vector<uint32_t> TakeChangedDetails();

	/** A step larger than this (pixels per view) is a jump: no interpolation. */
	static constexpr int JumpDistance = 64;
	/** Events kept for TakeEvents() at most (Valhalla's client limit); older ones are dropped. */
	static constexpr size_t MaxPendingEvents = 1024;
	/** Complete details kept (party members and the game need a handful). */
	static constexpr size_t MaxDetails = 256;

private:
	void NoteTextScreen(uint32_t serial, uint32_t tick, uint32_t chapter, const std::string& resource);
	void NoteGameDetail(const std::vector<uint8_t>& bytes, uint32_t tick);
	void Index(const Valhalla::ViewData& view, std::unordered_map<uint32_t, std::pair<size_t, size_t>>& index) const;

	Valhalla::ViewData latest;
	Valhalla::ViewData previous;
	std::vector<uint8_t> latestBytes;
	std::unordered_map<uint32_t, std::pair<size_t, size_t>> latestIndex; // id → (area, actor)
	std::unordered_map<uint32_t, std::pair<size_t, size_t>> previousIndex;
	bool hasView = false;
	bool hasPrevious = false;
	uint64_t latestArrival = 0;
	uint64_t views = 0;

	Dialogue dialogue;
	TextScreen textScreen;
	std::deque<Valhalla::EventData> pending;
	Valhalla::DetailAssembler assembler;
	std::map<uint32_t, Valhalla::DetailBlob> details;
	std::vector<uint32_t> changedDetails;
	uint64_t detailGeneration = 0;
};

}

#endif
