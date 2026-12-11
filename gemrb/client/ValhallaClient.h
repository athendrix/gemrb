// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The Valhalla client module's engine side (fork/CLIENT.md §2, M5): the headless engine, the
// client world and the presenter, driven per host tick (views, events in; commands out) and
// per render (interpolation and drawing). The wasm exports (ValhallaClientExports.cpp) and
// the smoke driver (ValhallaClientSmoke.cpp) share it.
//
// Drawing goes through the engine's video driver; in the headless build that is NullVideo, so
// a render does all the engine's work for a frame (map, animations, fog, actors in order)
// except the pixel blits.

#ifndef CLIENT_VALHALLACLIENT_H
#define CLIENT_VALHALLACLIENT_H

#include "ClientPresenter.h"
#include "ClientWorld.h"
#include "InterfaceConfig.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace GemRB {

class FogRenderer;

class ValhallaClient {
public:
	ValhallaClient();
	~ValhallaClient();
	/** Starts the engine (once per process) and takes its game as the mirror. */
	bool Start(InterfaceConfig settings, std::string* error);
	bool Started() const noexcept { return started; }

	/** A new view (host tick ms for interpolation); false if it does not decode. */
	bool ApplyView(const uint8_t* data, size_t size, uint64_t nowMs);
	bool ApplyEvent(const uint8_t* data, size_t size) { return world.ApplyEvent(data, size); }
	/** Draws a frame at local time nowMs. */
	void Render(uint64_t nowMs);
	/** The commands the mirror's GUI queued, as one list of at most maxBytes (the rest waits). */
	std::vector<uint8_t> TakeCommands(size_t maxBytes);
	/** Empty if the mirror holds the latest view. */
	std::string Check() const;

	const ClientWorld& World() const noexcept { return world; }
	const ClientPresenter& Presenter() const noexcept { return presenter; }
	unsigned int tickMs = 1000 / 15;

private:
	ClientWorld world;
	ClientPresenter presenter;
	bool started = false;
	std::unique_ptr<FogRenderer> fog; // the headless engine makes none
};

}

#endif
