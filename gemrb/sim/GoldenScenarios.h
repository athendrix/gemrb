// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The two scenarios with recorded ("golden") state hashes (fork/ARCHITECTURE.md, S4): the party
// and combat runs on the demo game, 450 ticks each, a checkpoint every 25 ticks. The tests
// (DeterminismTest.GoldenHashes) and the headless runner (gemrb-sim) both check against these.
//
// Regenerating: when the simulation changes on purpose (rules, movement, the state hash's
// coverage, the demo data, the harness), run DeterminismTest.GoldenHashes or gemrb-sim, check that
// only the intended change explains the difference, and paste the hashes printed into the tables
// below. Never regenerate them to make a platform pass.

#ifndef SIM_GOLDENSCENARIOS_H
#define SIM_GOLDENSCENARIOS_H

#include "ie_stats.h"

#include "SimHarness.h"

#include <cstdint>
#include <fmt/format.h>
#include <vector>

namespace GemRB {
namespace GoldenScenarios {

	constexpr unsigned int Ticks = 450;
	constexpr unsigned int CheckpointEvery = 25;

	// both protagonists walk about, one goes for a rabbit, the other wanders off at random
	inline std::vector<SimHarness::Command> PartyCommands()
	{
		return {
			{ 5, 0, "MoveToPoint([1200.950])" },
			{ 10, 1, "MoveToPoint([700.800])" },
			{ 90, 0, "MoveToPoint([900.760])" },
			{ 150, 1, "RandomWalk()" },
			{ 200, 0, "Attack(\"rabbit1\")" },
			{ 320, 1, "MoveToPoint([400.900])" },
			{ 330, 0, "MoveToPoint([1300.1000])" },
		};
	}

	// both protagonists go for a rabbit and keep at it
	inline std::vector<SimHarness::Command> CombatCommands()
	{
		return {
			{ 2, 0, "NIDSpecial3()", "rabbit1" },
			{ 3, 1, "NIDSpecial3()", "rabbit1" },
		};
	}

	inline void CombatSetup(Game* game)
	{
		// the demo's rabbits have no scripting names, so name them after their area entries
		int n = 0;
		for (Actor* actor : game->GetCurrentArea()->GetAllActors()) {
			if (actor->InParty || !actor->GetScriptName().IsEmpty()) continue;
			actor->SetScriptName(ieVariable(fmt::format("rabbit{}", ++n)));
		}
		// the demo protagonists are unskilled brawlers who only ever land critical hits:
		// give them a fighting chance (THAC0 0), so that attacks land within the run
		for (int i = 0; i < game->GetPartySize(false); ++i) {
			Actor* pc = game->GetPC(i, false);
			pc->SetBase(IE_TOHIT, 0);
		}
	}

	inline const std::vector<uint64_t>& PartyGolden()
	{
		static const std::vector<uint64_t> golden = {
			0xAD28D6923CFF6429ULL, // tick 0
			0xD81DF38DCF44BFE5ULL, // tick 25
			0xB0B60BB0E85DCB84ULL, // tick 50
			0x4D1EC2FE314341C0ULL, // tick 75
			0x9BF5C67E8C8203B6ULL, // tick 100
			0xA6A7CE56D4F67D63ULL, // tick 125
			0x0E8DF1F2383976F7ULL, // tick 150
			0xC4521FB07A35FA5EULL, // tick 175
			0x3F2C97AC4D3AC8D9ULL, // tick 200
			0x20CF179AA1CEC0B1ULL, // tick 225
			0xF7A099597ABEE11FULL, // tick 250
			0xA74E3D38EC3BE1F1ULL, // tick 275
			0x3284F2F8536E9373ULL, // tick 300
			0xACC35F13B2733C82ULL, // tick 325
			0x03D93F8AF1889CA0ULL, // tick 350
			0x07A8524CA0C4E649ULL, // tick 375
			0x6F77546F6D925649ULL, // tick 400
			0xD683C2C6656A5342ULL, // tick 425
			0xD92D084EEBE731EBULL, // tick 450
		};
		return golden;
	}

	inline const std::vector<uint64_t>& CombatGolden()
	{
		static const std::vector<uint64_t> golden = {
			0x3FD35C8D96581E84ULL, // tick 0
			0xDBEB04CAB6142698ULL, // tick 25
			0xF12871325B51510EULL, // tick 50
			0x023F84B37CB33C5AULL, // tick 75
			0x1E6A8DC03F47478DULL, // tick 100
			0x22B9C70C6427F472ULL, // tick 125
			0x7417D723CBF6D4A3ULL, // tick 150
			0x1BEF9477125D87F0ULL, // tick 175
			0x20973CEDBC8E507DULL, // tick 200
			0xB1D03A0C40C8E5DFULL, // tick 225
			0xB27C31130C929339ULL, // tick 250
			0x7BC15D9A4BBD6E9BULL, // tick 275
			0x575DE43976378FFBULL, // tick 300
			0xE4F581E9571AA73BULL, // tick 325
			0x8C4DC3A8201FA813ULL, // tick 350
			0xE94114094B13D70AULL, // tick 375
			0xF41E1C9465BAC423ULL, // tick 400
			0xC062912D52EFD488ULL, // tick 425
			0x1A117E4853BBC1CAULL, // tick 450
		};
		return golden;
	}

}
}

#endif
