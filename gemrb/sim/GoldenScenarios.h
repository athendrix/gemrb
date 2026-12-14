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
			0x2696088A7F0A0F0FULL, // tick 0
			0xDF9DBCD1FF51C145ULL, // tick 25
			0x71F147DF70260F81ULL, // tick 50
			0x7EE26E05BF739450ULL, // tick 75
			0xA4809E766896589BULL, // tick 100
			0xB085B84E26DED11BULL, // tick 125
			0xEFA9E8679C7E83CBULL, // tick 150
			0x062614C2E4906042ULL, // tick 175
			0x0CA6D6C06C089074ULL, // tick 200
			0x890BA13E4C1A8E2BULL, // tick 225
			0xD516496F35298720ULL, // tick 250
			0xCAF4443EC18A414EULL, // tick 275
			0xD053F9A667F9981AULL, // tick 300
			0xE6FFD24E4750AF7DULL, // tick 325
			0x9931AC70182B43C5ULL, // tick 350
			0x99979C149BCC9377ULL, // tick 375
			0x3D4D9EADD20CFD4BULL, // tick 400
			0x5761BEDA6D15B057ULL, // tick 425
			0x1F61FA1C1DA9C27CULL, // tick 450
		};
		return golden;
	}

	inline const std::vector<uint64_t>& CombatGolden()
	{
		static const std::vector<uint64_t> golden = {
			0x7A2F70169E998412ULL, // tick 0
			0x617F4E71F3CAC651ULL, // tick 25
			0x323916DC8EE6E515ULL, // tick 50
			0xFC388216F6C3DEF8ULL, // tick 75
			0x6F7CC233AE4608C6ULL, // tick 100
			0x6437EDA58880BDB1ULL, // tick 125
			0xC6F842397459B6B3ULL, // tick 150
			0x7934A5C8F66B216BULL, // tick 175
			0x9E82B6850C61FAC4ULL, // tick 200
			0xDE9A232557E0CA59ULL, // tick 225
			0x2597C2C9C0F50469ULL, // tick 250
			0xCC4132C8CCD2592AULL, // tick 275
			0xF6EF65219262E07EULL, // tick 300
			0x0879209E221B3508ULL, // tick 325
			0x3BE31AFB29D6EEA0ULL, // tick 350
			0xFDFF9B0558BA61C4ULL, // tick 375
			0x684A1C5F39F0C0B4ULL, // tick 400
			0x071282F5DF29C702ULL, // tick 425
			0xD53D58757FF761BEULL, // tick 450
		};
		return golden;
	}

	/**
	 * The combat scenario as two seats of a session server play it (fork/CLIENT.md §10a): the host
	 * (seat 0) owns the party and hands the second protagonist to seat 1 on tick 1 with this
	 * command, then each seat commands its own. Only the assignment (game/seats) differs from the
	 * single-player run, so these hashes differ from CombatGolden() from tick 1 on; the test
	 * (ValhallaServerTest.GoldenScenariosThroughSeatCommands) checks that, without the assignment,
	 * each checkpoint's state hashes to CombatGolden()'s.
	 */
	inline GemRB::Command HandOverSecond(const Game* game, uint8_t seat = 1)
	{
		GemRB::Command cmd(CommandVerb::AssignSeat);
		cmd.actors.push_back(game->GetPC(1, false)->GetGlobalID());
		cmd.ints[0] = seat;
		return cmd;
	}

	inline const std::vector<uint64_t>& CombatSeatsGolden()
	{
		static const std::vector<uint64_t> golden = {
			0x7A2F70169E998412ULL, // tick 0
			0x81C03FE70154B79DULL, // tick 25
			0xD83BE11821A2A8FDULL, // tick 50
			0xB3B0C69016A1D9F6ULL, // tick 75
			0x264A3C7209FEA8D3ULL, // tick 100
			0x989D462F95B5DB0CULL, // tick 125
			0xA3F7F9C1E4BEC96CULL, // tick 150
			0xACDF0E23181EEAC1ULL, // tick 175
			0xA5BED5F789B82E60ULL, // tick 200
			0x3DFB6C80A5FCBFC3ULL, // tick 225
			0xC87F55CBE5017C93ULL, // tick 250
			0xE07CF6655A8B25E2ULL, // tick 275
			0x9F0FC968B43BAFB1ULL, // tick 300
			0x27EB2D9C16F57A4AULL, // tick 325
			0xA75115B308E4753BULL, // tick 350
			0x16EBA0A188A3205CULL, // tick 375
			0x0A7C2C54F74C3B0FULL, // tick 400
			0x9CBA53892A860E36ULL, // tick 425
			0x8D800341AAAE5DE4ULL, // tick 450
		};
		return golden;
	}
}
}

#endif
