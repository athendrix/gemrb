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

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace GemRB {

class Game;
struct Command;

/**
 * What a session client knows of its session (fork/VALHALLA.md, "A new game"): the server's
 * Session and AbilityRoll events, for the start screen and character creation.
 */
struct SessionInfo {
	bool known = false; // a Session event came
	uint8_t phase = 0; // Valhalla::SessionPhase: 0 playing, 1 lobby, 2 character creation
	uint8_t campaign = 0; // Valhalla::SessionCampaign: 0 none, 1 Shadows of Amn, 2 Throne of Bhaal, 3 Baldur's Gate, 4 Siege of Dragonspear
	uint8_t hostSeat = 0;
	uint8_t partySize = 0;
	uint8_t partyMax = 0;
	uint16_t owners = 0; // seats commanding party members, a bit each
	uint16_t pendingSeats = 0; // seats whose characters wait for the protagonist
	uint16_t convertedSeats = 0; // seats whose characters were converted from ones made elsewhere
	uint32_t serial = 0;
	int seat = -1; // this client's seat
	std::vector<std::string> saves; // the newest first
	uint32_t rollSerial = 0; // this seat's latest ability roll
	std::array<int, 6> roll {};
	int rollStrExtra = 0;
	int rollTotal = 0;
	// this seat's latest import conversion (ImportConversion): 0 converted, 1 needs none, 2 refused
	uint32_t conversionSerial = 0;
	int conversionKind = 0;
	std::string conversionFile;
	std::string conversionRace;
	int conversionKit = 0;
	std::array<int, 6> conversionScores {};
	int conversionStrExtra = 0;
	std::string conversionBackground; // Chargen5e::EncodeChoice
	std::string conversionText; // the preview, or why it was refused
	bool joinWaiting = false; // the server's game arrived and waits for SessionJoin()
	std::string rejection; // why the server refused this seat's last command
	uint32_t rejections = 0;
	// this seat's portrait and voice set going to the server (SessionAssets): parts left, and of
	uint32_t uploadLeft = 0;
	uint32_t uploadTotal = 0;
};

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
	/**
	 * The CharacterAsset commands of a file (SessionAssets::Chunks), sent one per tick before the
	 * session's other commands, so that a character sent after them finds them at the server.
	 * False if this client cannot send them (or too much waits already).
	 */
	virtual bool SendSessionUpload(const std::vector<Command>& /*chunks*/) { return false; }
	/** The session's state, nullptr where there is no session (single player, the native client). */
	virtual const SessionInfo* GetSessionInfo() const { return nullptr; }
	/**
	 * While held, the game the server sends (a Join on the save channel) waits, so the start
	 * screen or character creation stays up; releasing it loads a game that came meanwhile.
	 */
	virtual void HoldJoin(bool /*hold*/) {}

	/** A file the player picked on their own machine (Valhalla's players' own files, SPEC §20.11). */
	struct PickedFile {
		enum class State { None,
				   Waiting,
				   Picked,
				   Cancelled,
				   Failed };
		State state = State::None;
		std::string kind; // the manifest's kind asked for
		std::string name; // the file's base name, for this player's screen only
		std::vector<uint8_t> bytes; // Picked: the whole file (at most the kind's max_kb)
		std::string why; // Failed: why
	};
	/**
	 * Asks the host to let the player pick a file of a kind of the ROM's manifest
	 * ([[session.player_files]]: character, portrait, voice); false where the host has no such
	 * files (then the ROM's own characters/, portraits/ and sounds/ folders are all there is).
	 */
	virtual bool RequestPlayerFile(const std::string& /*kind*/) { return false; }
	/** The last request's state; once Picked, Cancelled or Failed it is reported once, then None. */
	virtual PickedFile TakePlayerFile() { return PickedFile(); }

	/**
	 * Exports party member globalID as a .chr file named name (and its portraits) to the player's
	 * own device (Valhalla's file_save, SPEC §6.5): the server's copy of the character (its
	 * details), never the mirror's. Only this seat's own characters. False, with why set, where it
	 * cannot (then the GUI writes the character locally as in single player, if why is empty).
	 */
	virtual bool ExportCharacter(ieDword /*globalID*/, const std::string& /*name*/, std::string* /*why*/) { return false; }
};

}

#endif
