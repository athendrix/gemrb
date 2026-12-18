// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The engine's client of the presentation split (fork/CLIENT.md §6): a PresentationClient
// that keeps a LinkClient, a ClientWorld and a ClientPresenter. Every frame it reads the link,
// applies a new view to the mirror game, places the actors between the last two views and
// sends the commands the GUI queued. The headless check (--check) compares the mirror with
// every view; a script (--script) plays commands through the GUI's own code paths.

#ifndef CLIENT_CLIENTPLAY_H
#define CLIENT_CLIENTPLAY_H

#include "ClientLink.h"
#include "ClientPresenter.h"
#include "ClientWorld.h"
#include "PresentationClient.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace GemRB {

struct ClientOptions {
	/** Compare the mirror with every view; stop at the first difference. */
	bool check = false;
	/**
	 * "combat": the walking, attacking and pausing script of the cross-process check;
	 * "dialogue": a party member talks to the demo's riddler and answers through the
	 * dialogue window (the message window's options, the continue and end buttons);
	 * "walk": a player's tap to walk and nothing else (no pause or unpause of its own, as a
	 * player who just started the game): a party member must be seen walking, its mirror
	 * where the server has it.
	 */
	std::string script;
	/** Quit once a view this many ticks after the first one shown arrived (0: never). */
	uint32_t ticks = 0;
	/** Simulation tick length, for interpolation. */
	unsigned int tickMs = 1000 / 15;
};

class ClientPlay : public PresentationClient {
public:
	ClientPlay(std::unique_ptr<NetTransport> transport, uint8_t seat, ClientOptions options);

	void Frame(Game* game, tick_t now) override;
	void GameEntered(Game& game) override;
	bool Running() const override { return running; }

	bool Failed() const noexcept { return failed; }
	const std::string& Error() const noexcept { return error; }
	uint64_t ViewsChecked() const noexcept { return checked; }
	/** Wall time between frames once in the game, in microseconds (the whole engine frame). */
	const std::vector<uint32_t>& FrameTimes() const noexcept { return frameTimes; }
	const ClientWorld& World() const noexcept { return world; }
	const ClientPresenter& Presenter() const noexcept { return presenter; }
	/** Dialogue choices the script made through the dialogue window, and dialogues that closed. */
	size_t DialogueChoices() const noexcept { return dialogueChoices; }
	size_t DialoguesClosed() const noexcept { return dialoguesClosed; }
	/** The walk script: pixels the walker's mirror moved from where it stood when it was sent. */
	int WalkedDistance() const noexcept { return walked; }

private:
	void Script(Game& game, uint32_t tick);
	void DialogueScript(Game& game, uint32_t tick);
	void WalkScript(Game& game, uint32_t tick);
	std::string CheckDialogue() const;
	void SendCommands(Game& game);
	void Fail(const std::string& why);

	LinkClient link;
	ClientWorld world;
	ClientPresenter presenter;
	ClientOptions options;
	Game* entered = nullptr;
	uint64_t applied = 0;
	uint32_t firstTick = 0;
	uint64_t checked = 0;
	bool running = true;
	bool failed = false;
	std::string error;
	std::vector<uint32_t> frameTimes;
	bool talked = false;
	bool wasInDialogue = false;
	uint64_t dialogueMismatchAt = 0; // world.Views() when CheckDialogue first disagreed (0: it agrees)
	uint32_t answeredSerial = 0;
	size_t dialogueChoices = 0;
	size_t dialoguesClosed = 0;
	uint32_t walker = 0;
	int walkFromX = 0;
	int walkFromY = 0;
	int walked = 0;
	uint64_t lastFrameUs = 0;
};

}

#endif
