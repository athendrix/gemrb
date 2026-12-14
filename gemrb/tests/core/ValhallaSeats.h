// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Session tests with several seats: the host owns the whole party until it hands party
// members to seats (CommandVerb::AssignSeat, fork/CLIENT.md §10a). Most tests want each seat to
// play one protagonist, as the host would set it up: party member i to seat i mod seats.

#ifndef TESTS_CORE_VALHALLASEATS_H
#define TESTS_CORE_VALHALLASEATS_H

#include "../../core/Game.h"
#include "../../sim/ValhallaServer.h"

namespace GemRB {

inline void HandOutParty(Valhalla::Server& server)
{
	Game* game = server.GetGame();
	if (!game) return;
	const uint8_t seats = server.Config().seats;
	for (int i = 0; i < game->GetPartySize(false); ++i) {
		server.SetOwner(game->GetPC(size_t(i), false), uint8_t(unsigned(i) % seats));
	}
}

}

#endif
