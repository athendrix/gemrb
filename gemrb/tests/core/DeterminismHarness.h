// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The headless determinism harness (fork/ARCHITECTURE.md, stage S1): load the demo game afresh,
// apply a tick-stamped command stream, advance the simulation tick by tick and record the state
// hash at checkpoints. Two runs of the same scenario must give the same hashes. Loading and
// ticking are shared with the headless runner (sim/SimHarness.h).

#ifndef TESTS_DETERMINISMHARNESS_H
#define TESTS_DETERMINISMHARNESS_H

#include "LiveGameFixture.h"

#include "../../core/Command.h"
#include "../../core/Game.h"
#include "../../core/StateHash.h"
#include "../../sim/SimHarness.h"

#include <chrono>
#include <functional>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <vector>

namespace GemRB {
namespace DeterminismHarness {

	using SimHarness::Command;
	using SimHarness::InsertNow;
	using SimHarness::LoadDemoGame;
	using SimHarness::PresentFrame;
	using SimHarness::Tick;

	struct Scenario {
		std::vector<Command> commands;
		unsigned int ticks = 300;
		unsigned int checkpointEvery = 25;
		// hash after every tick too, to show hashing has no side effects
		bool hashEveryTick = false;
		// presentation updates ("frames") between two ticks: none at all is a headless server
		unsigned int framesPerTick = 0;
		// real time spent before each frame, so frames see wall-clock time pass
		unsigned int msPerFrame = 0;
		// runs on the freshly loaded game, before the first tick
		std::function<void(Game*)> setup;
		// player input between two ticks (after the frames of the previous one): submits
		// commands like the GUI does; tick is the one that just ran (0 before the first)
		std::function<void(Game*, unsigned int tick)> input;
		// already stamped commands inserted after loading (a replay of a recorded run)
		std::vector<GemRB::Command> replay;
		// receives every command as the game applies it (record)
		std::vector<GemRB::Command>* record = nullptr;
		// S3: the state must not change between ticks (frames and input only submit commands):
		// the hash after a tick must equal the hash right before the next one
		bool verifyBetweenTicks = false;
	};

	struct Checkpoint {
		unsigned int tick;
		uint64_t hash;
		std::vector<StateHashSection> sections;
	};

	/** Runs scenario on a fresh demo game; afterTick, if given, sees every tick's end. */
	inline std::vector<Checkpoint> Run(const Scenario& scenario, const std::function<void(unsigned int)>& afterTickFn = nullptr)
	{
		std::vector<Checkpoint> checkpoints;
		Game* game = LoadDemoGame();
		if (!game) {
			ADD_FAILURE() << "could not load the demo game";
			return checkpoints;
		}

		if (scenario.setup) {
			scenario.setup(game);
		}

		auto record = [&](unsigned int tick) {
			Checkpoint cp { tick, 0, {} };
			cp.hash = ComputeStateHash(*game, &cp.sections);
			checkpoints.push_back(std::move(cp));
		};

		CommandQueue& queue = game->GetCommandQueue();
		for (const GemRB::Command& cmd : scenario.replay) {
			queue.Insert(cmd);
		}
		if (scenario.record) {
			queue.recorder = [&scenario](const GemRB::Command& cmd) {
				scenario.record->push_back(cmd);
			};
		}

		record(0);
		uint64_t afterTick = 0;
		auto verify = [&](unsigned int tick) {
			if (!scenario.verifyBetweenTicks || tick == 1) return;
			uint64_t before = ComputeStateHash(*game);
			if (before != afterTick) {
				ADD_FAILURE() << "the state changed between ticks " << tick - 1 << " and " << tick;
			}
		};
		if (scenario.input) {
			scenario.input(game, 0);
		}
		for (unsigned int tick = 1; tick <= scenario.ticks; ++tick) {
			verify(tick);
			SimHarness::QueueScripted(game, scenario.commands, tick, [](const std::string& error) {
				ADD_FAILURE() << error;
			});

			Tick(game);
			if (scenario.verifyBetweenTicks) {
				afterTick = ComputeStateHash(*game);
			}

			for (unsigned int frame = 0; frame < scenario.framesPerTick; ++frame) {
				if (scenario.msPerFrame) {
					std::this_thread::sleep_for(std::chrono::milliseconds(scenario.msPerFrame));
				}
				PresentFrame(game);
			}

			if (afterTickFn) {
				afterTickFn(tick);
			}
			if (scenario.hashEveryTick) {
				ComputeStateHash(*game);
			}
			// the state the tick left, before the player's input: a GUI-synchronous command
			// applied at once by the input belongs to the coming tick (CommandQueue::ApplyNow)
			if (tick % scenario.checkpointEvery == 0 || tick == scenario.ticks) {
				record(tick);
			}
			if (scenario.input) {
				scenario.input(game, tick);
			}
		}
		return checkpoints;
	}

	/** Compares two runs; reports the first diverging checkpoint and which sections differ. */
	inline ::testing::AssertionResult SameRuns(const std::vector<Checkpoint>& a, const std::vector<Checkpoint>& b)
	{
		if (a.size() != b.size()) {
			return ::testing::AssertionFailure() << "runs have " << a.size() << " and " << b.size() << " checkpoints";
		}
		for (size_t i = 0; i < a.size(); ++i) {
			if (a[i].hash == b[i].hash) continue;
			auto failure = ::testing::AssertionFailure();
			failure << "first divergence at tick " << a[i].tick << ": " << std::hex << a[i].hash << " != " << b[i].hash << std::dec;
			const auto& sa = a[i].sections;
			const auto& sb = b[i].sections;
			for (size_t s = 0; s < std::max(sa.size(), sb.size()); ++s) {
				if (s >= sa.size() || s >= sb.size()) {
					failure << "\n  section counts differ: " << sa.size() << " vs " << sb.size();
					break;
				}
				if (sa[s].name != sb[s].name || sa[s].hash != sb[s].hash) {
					failure << "\n  " << sa[s].name << " vs " << sb[s].name;
				}
			}
			return failure;
		}
		return ::testing::AssertionSuccess();
	}

}
}

#endif
