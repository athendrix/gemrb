// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "SimulationSave.h"

#include "Determinism.h"
#include "Game.h"
#include "Interface.h"
#include "RNG.h"

#include "Logging/Logging.h"
#include "Streams/FileStream.h"

#include <array>
#include <cstring>
#include <vector>

namespace GemRB {
namespace SimulationSave {

	namespace {

		constexpr size_t V1Size = 76;
		constexpr uint32_t FlagDeterministic = 1;

		class Writer {
		public:
			void U32(uint32_t value)
			{
				for (int i = 0; i < 4; ++i) {
					bytes.push_back(uint8_t(value >> (8 * i)));
				}
			}
			void U64(uint64_t value)
			{
				U32(uint32_t(value));
				U32(uint32_t(value >> 32));
			}
			std::vector<uint8_t> bytes;
		};

		// the RNG state Apply() restored, waiting for Commit()
		struct Pending {
			const Game* game = nullptr;
			RNG::State state {};
		};
		Pending pending;

		class Reader {
		public:
			explicit Reader(const uint8_t* data) noexcept
				: data(data) {}
			uint32_t U32() noexcept
			{
				uint32_t value = 0;
				for (int i = 0; i < 4; ++i) {
					value |= uint32_t(data[pos++]) << (8 * i);
				}
				return value;
			}
			uint64_t U64() noexcept
			{
				uint64_t low = U32();
				return low | (uint64_t(U32()) << 32);
			}

		private:
			const uint8_t* data;
			size_t pos = 0;
		};

	}

	bool Write(const path_t& folder, const Game& game)
	{
		Writer w;
		w.bytes.insert(w.bytes.end(), { 'G', 'S', 'I', 'M' });
		w.U32(FormatVersion);
		w.U32(Determinism::IsEnabled() ? FlagDeterministic : 0);
		w.U64(Determinism::IsEnabled() ? Determinism::GetSeed() : 0);
		for (const uint64_t word : game.GetSimRNG().GetState()) {
			w.U64(word);
		}
		w.U32(game.GameTime);
		w.U32(game.RealTime);
		w.U32(game.Ticks);
		w.U32(game.AdjustedTicks);
		w.U32(game.ScriptTicks);
		w.U32(game.IdleTicks);

		FileStream str;
		const path_t path = PathJoin(folder, FileName);
		if (!str.Create(path) || str.Write(w.bytes.data(), w.bytes.size()) != static_cast<strret_t>(w.bytes.size())) {
			Log(ERROR, "SimulationSave", "Could not write {}", path);
			return false;
		}
		return true;
	}

	LoadResult Apply(const path_t& folder, Game& game)
	{
		pending = Pending();
		if (!Determinism::IsEnabled()) {
			return LoadResult::Disabled;
		}

		if (folder.empty()) {
			return LoadResult::Missing; // a new game
		}
		const path_t path = PathJoin(folder, FileName);
		if (!FileExists(path)) {
			Log(MESSAGE, "SimulationSave", "No {} in the save, the simulation RNG keeps its fresh seed", FileName);
			return LoadResult::Missing;
		}

		FileStream str;
		std::array<uint8_t, V1Size> data {};
		if (!str.Open(path) || str.Size() < V1Size || str.Read(data.data(), V1Size) != static_cast<strret_t>(V1Size)) {
			Log(WARNING, "SimulationSave", "{} is unreadable or truncated, ignoring it", path);
			return LoadResult::Invalid;
		}
		if (std::memcmp(data.data(), "GSIM", 4) != 0) {
			Log(WARNING, "SimulationSave", "{} is not a simulation state file, ignoring it", path);
			return LoadResult::Invalid;
		}

		Reader r(data.data() + 4);
		const uint32_t version = r.U32();
		if (version < 1) {
			Log(WARNING, "SimulationSave", "{} has an unknown version {}, ignoring it", path, version);
			return LoadResult::Invalid;
		}
		r.U32(); // flags, informational
		r.U64(); // seed, informational
		RNG::State state;
		for (auto& word : state) {
			word = r.U64();
		}
		const uint32_t gameTime = r.U32();
		const uint32_t realTime = r.U32();
		const uint32_t ticks = r.U32();
		const uint32_t adjustedTicks = r.U32();
		const uint32_t scriptTicks = r.U32();
		const uint32_t idleTicks = r.U32();

		// the GAM keeps game time in whole seconds
		const ieDword tps = core->Time.defaultTicksPerSec;
		if (gameTime / tps != game.GameTime / tps || realTime != game.RealTime) {
			Log(WARNING, "SimulationSave", "{} does not match the saved game (game time {} vs {}), ignoring it", path, gameTime, game.GameTime);
			return LoadResult::Stale;
		}

		game.GetSimRNG().SetState(state);
		game.GameTime = gameTime;
		game.Ticks = ticks;
		game.AdjustedTicks = adjustedTicks;
		game.ScriptTicks = scriptTicks;
		game.IdleTicks = idleTicks;
		pending.game = &game;
		pending.state = state;
		return LoadResult::Applied;
	}

	bool Commit(Game& game)
	{
		if (pending.game != &game) {
			return false;
		}
		game.GetSimRNG().SetState(pending.state);
		pending = Pending();
		return true;
	}

}
}
