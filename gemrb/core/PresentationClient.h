// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The client of the presentation split (fork/CLIENT.md §6): when the Interface has one, the
// game it shows is a mirror the client fills from a server's views. The Interface then never
// runs a simulation tick; it calls Frame() every frame instead, and the client sends the
// commands the GUI queued to the server.

#ifndef PRESENTATIONCLIENT_H
#define PRESENTATIONCLIENT_H

#include "exports.h"
#include "globals.h"

namespace GemRB {

class Game;
struct Command;

class GEM_EXPORT PresentationClient {
public:
	virtual ~PresentationClient() = default;
	/** Every frame before drawing: network traffic, views into game (may be null), commands out. */
	virtual void Frame(Game* game, tick_t now) = 0;
	/** The game was entered (a new game or a loaded one): it becomes the mirror. */
	virtual void GameEntered(Game& game) = 0;
	/** False once the client should quit (the server left, the check finished...). */
	virtual bool Running() const = 0;
	/**
	 * A command for the session rather than the game (saving, loading: fork/VALHALLA.md
	 * "Saves"): sent to the server with the next commands, whether a game runs here or not.
	 * False if this client cannot send it (the GUI then does nothing).
	 */
	virtual bool SendSessionCommand(const Command& /*cmd*/) { return false; }
};

}

#endif
