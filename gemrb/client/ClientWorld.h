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

	std::deque<Valhalla::EventData> pending;
	Valhalla::DetailAssembler assembler;
	std::map<uint32_t, Valhalla::DetailBlob> details;
	std::vector<uint32_t> changedDetails;
	uint64_t detailGeneration = 0;
};

}

#endif
