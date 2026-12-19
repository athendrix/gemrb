// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Saving and loading in deterministic mode (fork/ARCHITECTURE.md, stage S1), and the coverage of
// the state hash: every hashed part must notice a change to the state it covers.

// FIXME: remove once fixed, this is excluding non-linux build bots (as the other live tests)
#if defined(USE_OPENGL_BACKEND) || (!defined(__APPLE__) && !defined(WIN32))

	#include "DeterminismHarness.h"

	#include "../../core/CacheDir.h"
	#include "../../core/Determinism.h"
	#include "../../core/FogRenderer.h"
	#include "../../core/GameScript/GSUtils.h"
	#include "../../core/GlobalTimer.h"
	#include "../../core/Interface.h"
	#include "../../core/PluginMgr.h"
	#include "../../core/Projectile.h"
	#include "../../core/SaveGame.h"
	#include "../../core/SaveGameIterator.h"
	#include "../../core/ScriptedAnimation.h"
	#include "../../core/SimulationSave.h"
	#include "../../core/Spellbook.h"
	#include "../../core/Store.h"
	#include "../../core/StoreMgr.h"
	#include "../../core/Streams/FileStream.h"
	#include "../../core/TileMap.h"
	#include "../../core/Scriptable/InfoPoint.h"
	#include "../../core/System/VFS.h"

	#include <gtest/gtest.h>
	#include <iostream>
	#include <map>
	#include <set>
	#include <string>
	#include <unistd.h>
	#include <vector>

	// GCC 12 and 13 at -O2 see a copied Command's one-element actors vector as copied out of
	// bounds (a false -Warray-bounds in libstdc++'s inlined memmove, GCC bug 107852)
	#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12 && __GNUC__ <= 13
		#pragma GCC diagnostic ignored "-Warray-bounds"
	#endif

namespace GemRB {

using SectionMap = std::map<std::string, uint64_t>;

static SectionMap Sections(const Game& game)
{
	std::vector<StateHashSection> list;
	ComputeStateHash(game, &list);
	SectionMap sections;
	for (const auto& section : list) {
		sections[section.name] = section.hash;
	}
	return sections;
}

/** The names of the sections that differ between a and b (or exist in only one of them). */
static std::set<std::string> Differences(const SectionMap& a, const SectionMap& b)
{
	std::set<std::string> diff;
	for (const auto& entry : a) {
		auto it = b.find(entry.first);
		if (it == b.end() || it->second != entry.second) diff.insert(entry.first);
	}
	for (const auto& entry : b) {
		if (!a.count(entry.first)) diff.insert(entry.first);
	}
	return diff;
}

static std::string Join(const std::set<std::string>& names)
{
	std::string joined;
	for (const auto& name : names) {
		joined += "\n  " + name;
	}
	return joined.empty() ? " (none)" : joined;
}

/** Removes path with everything in it (DelTree() only removes the files directly in it). */
static void RemoveTree(const path_t& path)
{
	std::vector<path_t> subdirs;
	{
		DirectoryIterator dir(path);
		dir.SetFlags(DirectoryIterator::Directories);
		if (dir) {
			do {
				const path_t name = dir.GetName();
				if (name == "." || name == "..") continue;
				subdirs.push_back(dir.GetFullPath());
			} while (++dir);
		}
	}
	for (const auto& subdir : subdirs) {
		RemoveTree(subdir);
	}
	DelTree(path, false);
	RemoveDirectory(path);
}

static bool EndsWithPart(const std::string& name, const std::string& part)
{
	const std::string suffix = "/" + part;
	return name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
}

class SimulationSaveTest : public LiveGameTest {
public:
	static void SetUpTestSuite()
	{
		LiveGameTest::SetUpTestSuite();
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
	}

	static void TearDownTestSuite()
	{
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		LiveGameTest::TearDownTestSuite();
	}

	static std::vector<DeterminismHarness::Command> Commands()
	{
		// the determinism test's party scenario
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

	/** Runs ticks from+1 .. to, applying the commands stamped with those ticks. */
	static void RunTicks(Game* game, unsigned int from, unsigned int to)
	{
		for (unsigned int tick = from + 1; tick <= to; ++tick) {
			for (const auto& cmd : Commands()) {
				if (cmd.tick != tick) continue;
				Actor* pc = game->GetPC(cmd.pc, false);
				ASSERT_NE(pc, nullptr);
				pc->CommandActor(GenerateAction(cmd.action));
			}
			DeterminismHarness::Tick(game);
		}
	}

	/** The parts of QF_ENTERGAME the tests need, for a game just loaded by Interface::LoadGame(). */
	static Game* EnterLoadedGame()
	{
		Game* game = core->GetGame();
		if (!game) return nullptr;
		game->ConsolidateParty();
		const Actor* protagonist = game->GetPC(0, false);
		Map* area = protagonist ? game->GetMap(protagonist->AreaName, true) : nullptr;
		if (!area) return nullptr;
		// Map::InitActors() skips this with UseAsLibrary, see DeterminismHarness::LoadDemoGame()
		for (int i = 0; i < area->GetActorCount(true); ++i) {
			area->AddActor(area->GetActor(i, true), true);
		}
		// as Interface::HandleFlags() does after entering a game
		SimulationSave::Commit(*game);
		return game;
	}

	/** A fresh, empty save root for this process. */
	static path_t SaveRoot()
	{
		path_t root = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-simsave-{}", getpid()));
		RemoveTree(root);
		EXPECT_TRUE(MakeDirectories(root));
		return root;
	}

	/** Saves the current game into a new slot under root, returns the slot's folder. */
	static path_t Save(const path_t& root)
	{
		core->config.SavePath = root;
		const auto& sgi = core->GetSaveGameIterator();
		EXPECT_EQ(sgi->CreateSaveGame(Holder<SaveGame>(), StringView("simtest"), nullptr, true), GEM_OK);

		path_t saveDir = PathJoin(root, "save");
		DirectoryIterator dir(saveDir);
		dir.SetFlags(DirectoryIterator::Directories);
		if (!dir) return path_t();
		do {
			const path_t name = dir.GetName();
			if (name.find("simtest") != path_t::npos) return PathJoin(saveDir, name);
		} while (++dir);
		return path_t();
	}

	static Holder<SaveGame> SaveAt(const path_t& folder)
	{
		return std::make_shared<SaveGame>(folder, "simtest", core->GameNameResRef, "simtest", 0, 0);
	}
};

// Interface::LoadGame() needs a world map, and the fixture only loads the GAM: load the default
// game once the regular way, which also loads the world map. Later games keep it.
static void EnsureWorldMap()
{
	if (core->GetWorldMapArray()) return;
	core->LoadGame(nullptr, GAMVersion::GemRB);
	ASSERT_NE(core->GetWorldMapArray(), nullptr);
}

TEST_F(SimulationSaveTest, SidecarRoundTripsAndFallsBack)
{
	EnsureWorldMap();
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	RunTicks(game, 0, 40);
	const RNG::State state = game->GetSimRNG().GetState();
	const ieDword gameTime = game->GameTime;

	const path_t root = SaveRoot();
	const path_t folder = Save(root);
	ASSERT_FALSE(folder.empty());
	ASSERT_TRUE(FileExists(PathJoin(folder, SimulationSave::FileName)));

	// a matching game gets everything back
	game->GetSimRNG().Seed(1);
	game->GameTime = gameTime - gameTime % core->Time.defaultTicksPerSec; // as the GAM rounds it
	EXPECT_EQ(SimulationSave::Apply(folder, *game), SimulationSave::LoadResult::Applied);
	EXPECT_EQ(game->GetSimRNG().GetState(), state);
	EXPECT_EQ(game->GameTime, gameTime);

	// a sidecar from another point of the game is ignored
	game->GameTime = gameTime + 10 * core->Time.defaultTicksPerSec;
	game->GetSimRNG().Seed(1);
	const RNG::State reseeded = game->GetSimRNG().GetState();
	EXPECT_EQ(SimulationSave::Apply(folder, *game), SimulationSave::LoadResult::Stale);
	EXPECT_EQ(game->GetSimRNG().GetState(), reseeded);

	// outside deterministic mode nothing is applied
	core->SetDeterministicMode(false, Determinism::DefaultSeed);
	game->GameTime = gameTime;
	EXPECT_EQ(SimulationSave::Apply(folder, *game), SimulationSave::LoadResult::Disabled);
	core->SetDeterministicMode(true, Determinism::DefaultSeed);
	EXPECT_EQ(game->GetSimRNG().GetState(), reseeded);

	// an old save without the sidecar still loads, freshly seeded: the RNG then only depends
	// on the save (creating the party's actors draws from it), not on the game it was made in
	ASSERT_TRUE(UnlinkFile(PathJoin(folder, SimulationSave::FileName)));
	EXPECT_EQ(SimulationSave::Apply(folder, *game), SimulationSave::LoadResult::Missing);
	core->LoadGame(SaveAt(folder), GAMVersion::GemRB);
	Game* loaded = EnterLoadedGame();
	ASSERT_NE(loaded, nullptr);
	const RNG::State fallback = loaded->GetSimRNG().GetState();
	EXPECT_NE(fallback, state);
	EXPECT_EQ(loaded->GameTime, gameTime - gameTime % core->Time.defaultTicksPerSec);
	core->LoadGame(SaveAt(folder), GAMVersion::GemRB);
	loaded = EnterLoadedGame();
	ASSERT_NE(loaded, nullptr);
	EXPECT_EQ(loaded->GetSimRNG().GetState(), fallback);

	// garbage is ignored too
	FileStream junk;
	ASSERT_TRUE(junk.Create(PathJoin(folder, SimulationSave::FileName)));
	junk.Write("GSIM", 4);
	junk.Close();
	EXPECT_EQ(SimulationSave::Apply(folder, *loaded), SimulationSave::LoadResult::Invalid);

	RemoveTree(root);
}

// version 2 keeps the state S2 added: rule options, pause/cutscene/rest flags, fades and shakes
// and the actors' stance clocks; a version 1 sidecar still loads
TEST_F(SimulationSaveTest, SidecarKeepsSimulationClocksAndOptions)
{
	EnsureWorldMap();
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	RunTicks(game, 0, 40);
	const GlobalTimer::SimState timerBefore = core->timer.GetSimState();

	game->ruleOptions.gore = !game->ruleOptions.gore;
	game->ruleOptions.weather = false;
	game->ruleOptions.boredTimeout = 1234;
	const Game::RuleOptions options = game->ruleOptions;
	game->SetRestingUntilHealed(true);
	core->timer.SetScreenShake(Point(2, 3), 7);
	const int shake = core->timer.GetSimState().shakeCounter;
	const ieDword stanceTicks[2] = { game->GetPC(0, false)->GetStanceTicks() + 5, game->GetPC(1, false)->GetStanceTicks() + 9 };
	game->GetPC(0, false)->SetStanceTicks(stanceTicks[0]);
	game->GetPC(1, false)->SetStanceTicks(stanceTicks[1]);
	const ieDword pcID = game->GetPC(0, false)->GetGlobalID();
	// a session's seat assignment (Game::AssignSeat) is simulation state too
	game->AssignSeat(game->GetPC(1, false)->GetGlobalID(), 3);
	// and what the host allows the seats (SeatPermission)
	game->SetSeatPermissions(3, SeatPermission::Default & ~SeatPermission::Travel);
	game->SetSeatPermissions(5, SeatPermission::All);

	const path_t root = SaveRoot();
	const path_t folder = Save(root);
	ASSERT_FALSE(folder.empty());
	game->SetRestingUntilHealed(false);
	core->timer.SetSimState(timerBefore);

	core->LoadGame(SaveAt(folder), GAMVersion::GemRB);
	Game* loaded = EnterLoadedGame();
	ASSERT_NE(loaded, nullptr);
	EXPECT_EQ(loaded->ruleOptions.gore, options.gore);
	EXPECT_FALSE(loaded->ruleOptions.weather);
	EXPECT_EQ(loaded->ruleOptions.boredTimeout, 1234u);
	EXPECT_TRUE(loaded->IsRestingUntilHealed());
	EXPECT_EQ(core->timer.GetSimState().shakeCounter, shake);
	EXPECT_EQ(core->timer.GetSimState().shakeVec, Point(2, 3));
	// global IDs come back the same, so the clocks find their actors
	EXPECT_EQ(loaded->GetPC(0, false)->GetGlobalID(), pcID);
	EXPECT_EQ(loaded->GetPC(0, false)->GetStanceTicks(), stanceTicks[0]);
	EXPECT_EQ(loaded->GetPC(1, false)->GetStanceTicks(), stanceTicks[1]);
	EXPECT_EQ(loaded->SeatOf(loaded->GetPC(0, false)), uint8_t(Game::HostSeat));
	EXPECT_EQ(loaded->SeatOf(loaded->GetPC(1, false)), 3);
	EXPECT_EQ(loaded->GetSeatAssignments().size(), 1u);
	EXPECT_EQ(loaded->SeatPermissions(3), uint8_t(SeatPermission::Default & ~SeatPermission::Travel));
	EXPECT_EQ(loaded->SeatPermissions(5), uint8_t(SeatPermission::All));
	EXPECT_EQ(loaded->SeatPermissions(1), uint8_t(SeatPermission::Default));
	EXPECT_EQ(loaded->SeatPermissions(Game::HostSeat), uint8_t(SeatPermission::All));
	EXPECT_EQ(loaded->GetSeatPermissions().size(), 2u);
	loaded->SetRestingUntilHealed(false);
	core->timer.SetSimState(timerBefore);

	// an old (version 1) sidecar: the first 76 bytes, which still load, and nothing more
	const path_t sidecar = PathJoin(folder, SimulationSave::FileName);
	std::vector<uint8_t> bytes(76);
	{
		FileStream in;
		ASSERT_TRUE(in.Open(sidecar));
		ASSERT_EQ(in.Read(bytes.data(), bytes.size()), static_cast<strret_t>(bytes.size()));
	}
	bytes[4] = 1;
	{
		FileStream out;
		ASSERT_TRUE(out.Create(sidecar));
		out.Write(bytes.data(), bytes.size());
	}
	core->LoadGame(SaveAt(folder), GAMVersion::GemRB);
	loaded = EnterLoadedGame();
	ASSERT_NE(loaded, nullptr);
	EXPECT_EQ(loaded->ruleOptions.boredTimeout, Game::RuleOptions::FromConfig().boredTimeout);
	EXPECT_FALSE(loaded->IsRestingUntilHealed());
	EXPECT_EQ(loaded->GetPC(0, false)->GetStanceTicks(), 0u);
	EXPECT_TRUE(loaded->GetSeatAssignments().empty());

	// and a truncated chunk is ignored without harm
	bytes[4] = 2;
	const uint8_t partial[] = { 'O', 'P', 'T', 'S', 20, 0, 0, 0, 1, 2 };
	bytes.insert(bytes.end(), std::begin(partial), std::end(partial));
	{
		FileStream out;
		ASSERT_TRUE(out.Create(sidecar));
		out.Write(bytes.data(), bytes.size());
	}
	EXPECT_EQ(SimulationSave::Apply(folder, *loaded), SimulationSave::LoadResult::Applied);
	EXPECT_EQ(loaded->ruleOptions.boredTimeout, Game::RuleOptions::FromConfig().boredTimeout);
	SimulationSave::Commit(*loaded);
	// the rules' caches follow the config again, as before this test
	UpdateActorConfig();

	RemoveTree(root);
}

// Runs the scenario to tick N, saves, and continues to N + M; loads the save and runs the same
// commands from N to N + M; compares both, and a run that never saved.
TEST_F(SimulationSaveTest, SaveLoadAndContinue)
{
	constexpr unsigned int N = 180;
	constexpr unsigned int M = 270;
	EnsureWorldMap();

	// the reference run, which never saves
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	RunTicks(game, 0, N);
	const SectionMap refAtN = Sections(*game);
	RunTicks(game, N, N + M);
	const SectionMap refEnd = Sections(*game);

	// the original run: the same, with a save at N
	game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	RunTicks(game, 0, N);
	const path_t root = SaveRoot();
	const path_t folder = Save(root);
	ASSERT_FALSE(folder.empty());
	const SectionMap savedAtN = Sections(*game);
	const RNG::State rngAtN = game->GetSimRNG().GetState();
	// the RNG and the globals after every tick, to see how long the loaded run follows
	std::vector<std::pair<uint64_t, uint64_t>> savedTicks;
	for (unsigned int tick = N; tick < N + M; ++tick) {
		RunTicks(game, tick, tick + 1);
		const SectionMap sections = Sections(*game);
		savedTicks.emplace_back(sections.at("game/rng"), sections.at("game/vars"));
	}
	const SectionMap savedEnd = Sections(*game);

	// saving changes nothing in the simulation (stores in memory would be flushed to the
	// cache, but the demo has none)
	EXPECT_TRUE(Differences(refAtN, savedAtN).empty()) << "saving changed:" << Join(Differences(refAtN, savedAtN));
	EXPECT_TRUE(Differences(refEnd, savedEnd).empty()) << "saving changed the continuation:" << Join(Differences(refEnd, savedEnd));

	// the loaded run
	core->LoadGame(SaveAt(folder), GAMVersion::GemRB);
	game = EnterLoadedGame();
	ASSERT_NE(game, nullptr);
	EXPECT_EQ(game->GetSimRNG().GetState(), rngAtN);
	const SectionMap loadedAtN = Sections(*game);

	// What the IE formats keep comes back exactly: game/core (with the sidecar's exact game
	// time), game/rng (sidecar), game/vars, game/journal, game/worldmap, game/stores, and per
	// map core, vars, fog and projectiles, every actor's spellbook and vars, and the core and
	// pcstats of the actors that are not in the party. What differs right after loading:
	// - every runtime part: no format stores action queues and current actions, wait
	//   counters, per-object Ticks (script staggering), trigger countdowns, internal flags,
	//   stances, destinations or the pre-rolled saving throws (Actor::lastSave, rerolled
	//   when the actor is recreated); pending triggers are not saved either, and loading
	//   raises new ones;
	// - party members' core: the fist slot is not saved, so its equipped state comes back
	//   reset (equipped slot and the item's equipped flag);
	// - party members' pcstats: the GAM keeps only four of the eight quick weapon slots.
	const auto diffAtN = Differences(savedAtN, loadedAtN);
	std::set<std::string> expectedAtN { "game", "game/runtime" };
	for (const auto& section : savedAtN) {
		const std::string& name = section.first;
		const bool isMap = name.compare(0, 4, "map ") == 0 && name.find('/') == std::string::npos;
		if (isMap) {
			expectedAtN.insert(name);
			expectedAtN.insert(name + "/runtime");
			continue;
		}
		const auto actorPos = name.find("/actor ");
		if (actorPos == std::string::npos) continue;
		const auto partPos = name.rfind('/');
		if (partPos <= actorPos) {
			expectedAtN.insert(name); // the actor's aggregate
			continue;
		}
		const std::string part = name.substr(partPos + 1);
		const bool partyMember = name.find("PROTAGON") != std::string::npos;
		if (part == "runtime" || (partyMember && (part == "core" || part == "pcstats"))) {
			expectedAtN.insert(name);
		}
	}
	EXPECT_EQ(diffAtN, expectedAtN) << "differing right after loading:" << Join(diffAtN) << "\nexpected:" << Join(expectedAtN);

	// Continuing with the same commands diverges, because of the runtime state no format
	// keeps: the loaded actors have stopped (their walks and actions are gone), so the RNG is
	// drawn in another order and globals are set at other times. The sidecar's script clocks
	// (Ticks, waits, script timers, by global ID) keep the scripts on their ticks, so the RNG
	// and the globals follow the saved run for a while (without them they diverge on the
	// first tick). Only the parts these 270 ticks never touch stay equal to the end.
	unsigned int rngFollows = 0;
	unsigned int varsFollow = 0;
	for (unsigned int tick = N; tick < N + M; ++tick) {
		RunTicks(game, tick, tick + 1);
		const SectionMap sections = Sections(*game);
		const auto& saved = savedTicks[tick - N];
		if (rngFollows == tick - N && sections.at("game/rng") == saved.first) ++rngFollows;
		if (varsFollow == tick - N && sections.at("game/vars") == saved.second) ++varsFollow;
	}
	std::cout << "[ SimSave ] after loading, the RNG follows the saved run for " << rngFollows << " ticks, the globals for " << varsFollow << "\n";
	EXPECT_GT(rngFollows, 1u);
	EXPECT_GT(varsFollow, 1u);
	const SectionMap loadedEnd = Sections(*game);
	const auto diffEnd = Differences(savedEnd, loadedEnd);
	std::cout << "[ SimSave ] sections differing after " << M << " more ticks:" << Join(diffEnd) << "\n";
	for (const auto& name : { "game/core", "game/journal", "game/worldmap", "game/stores" }) {
		EXPECT_EQ(savedEnd.at(name), loadedEnd.at(name)) << name;
	}
	for (const auto& section : savedEnd) {
		const std::string& name = section.first;
		if (name.find("/actor ") != std::string::npos) continue;
		if (EndsWithPart(name, "core") || EndsWithPart(name, "vars") || EndsWithPart(name, "projectiles")) {
			if (name.compare(0, 4, "map ") != 0) continue;
			EXPECT_EQ(section.second, loadedEnd.at(name)) << name;
		}
	}

	RemoveTree(root);
}

class StateHashCoverageTest : public SimulationSaveTest {
protected:
	void SetUp() override
	{
		game = DeterminismHarness::LoadDemoGame();
		ASSERT_NE(game, nullptr);
		pc = game->GetPC(0, false);
		ASSERT_NE(pc, nullptr);
		map = pc->GetCurrentArea();
		ASSERT_NE(map, nullptr);
		before = Sections(*game);
	}

	/** Asserts that exactly the given sections (plus the aggregates above them) changed. */
	::testing::AssertionResult OnlyChanged(const std::set<std::string>& expected)
	{
		const auto diff = Differences(before, Sections(*game));
		before = Sections(*game);
		for (const auto& name : expected) {
			if (!diff.count(name)) return ::testing::AssertionFailure() << name << " did not change; changed:" << Join(diff);
		}
		for (const auto& name : diff) {
			if (expected.count(name)) continue;
			bool aggregate = false;
			for (const auto& part : expected) {
				// "game" for "game/journal", "map X/actor 0 Y" for ".../spellbook", "map X" ...
				if (part.compare(0, name.size(), name) == 0) aggregate = true;
			}
			if (!aggregate) return ::testing::AssertionFailure() << name << " changed as well";
		}
		return ::testing::AssertionSuccess();
	}

	std::string ActorSection(const Actor* actor, const std::string& part) const
	{
		const auto& sname = map->GetScriptName();
		const std::string mapName = "map " + std::string(sname.c_str(), sname.length());
		for (int i = 0; i < map->GetActorCount(true); ++i) {
			if (map->GetActor(i, true) != actor) continue;
			const auto& name = actor->GetScriptName();
			return mapName + "/actor " + std::to_string(i) + " " + std::string(name.c_str(), name.length()) + "/" + part;
		}
		return std::string();
	}

	std::string MapSection(const std::string& part) const
	{
		const auto& sname = map->GetScriptName();
		return "map " + std::string(sname.c_str(), sname.length()) + "/" + part;
	}

	Game* game = nullptr;
	Actor* pc = nullptr;
	Map* map = nullptr;
	SectionMap before;
};

TEST_F(StateHashCoverageTest, Spellbook)
{
	Spellbook& book = pc->spellbook;
	book.SetMemorizableSpellsCount(2, IE_SPELL_TYPE_WIZARD, 0, false);
	EXPECT_TRUE(OnlyChanged({ ActorSection(pc, "spellbook") }));

	auto known = std::make_shared<CREKnownSpell>();
	known->SpellResRef = "spwi112";
	known->Level = 0;
	known->Type = IE_SPELL_TYPE_WIZARD;
	ASSERT_TRUE(book.MemorizeSpell(known, true));
	EXPECT_TRUE(OnlyChanged({ ActorSection(pc, "spellbook") }));

	// deplete the memorised spell
	CREMemorizedSpell* memorised = book.GetMemorizedSpell(IE_SPELL_TYPE_WIZARD, 0, 0);
	ASSERT_NE(memorised, nullptr);
	memorised->Flags = 0;
	EXPECT_TRUE(OnlyChanged({ ActorSection(pc, "spellbook") }));

	// and swap it for another spell
	memorised->SpellResRef = "spwi113";
	EXPECT_TRUE(OnlyChanged({ ActorSection(pc, "spellbook") }));
}

TEST_F(StateHashCoverageTest, PCStats)
{
	ASSERT_TRUE(pc->PCStats);
	pc->PCStats->NotifyKill(100, ieStrRef(42));
	EXPECT_TRUE(OnlyChanged({ ActorSection(pc, "pcstats") }));
	pc->PCStats->QuickSpells[0] = "spwi112";
	EXPECT_TRUE(OnlyChanged({ ActorSection(pc, "pcstats") }));
}

TEST_F(StateHashCoverageTest, SeatAssignments)
{
	// no section while the host owns everyone (single player keeps its hashes)
	EXPECT_FALSE(before.count("game/seats"));
	game->AssignSeat(pc->GetGlobalID(), 2);
	EXPECT_TRUE(OnlyChanged({ "game/seats" }));
	game->AssignSeat(pc->GetGlobalID(), 1);
	EXPECT_TRUE(OnlyChanged({ "game/seats" }));
	EXPECT_EQ(game->ReleaseSeat(1), 1u);
	EXPECT_TRUE(OnlyChanged({ "game/seats" }));
	EXPECT_FALSE(before.count("game/seats"));
}

TEST_F(StateHashCoverageTest, SeatPermissions)
{
	// no section while every seat has the default permissions (the goldens keep their hashes)
	EXPECT_FALSE(before.count("game/permissions"));
	game->SetSeatPermissions(2, SeatPermission::Default & ~SeatPermission::Pause);
	EXPECT_TRUE(OnlyChanged({ "game/permissions" }));
	game->SetSeatPermissions(2, SeatPermission::All);
	EXPECT_TRUE(OnlyChanged({ "game/permissions" }));
	// the host's seat always has them all: nothing to store
	game->SetSeatPermissions(uint8_t(Game::HostSeat), 0);
	EXPECT_TRUE(OnlyChanged({}));
	game->SetSeatPermissions(2, SeatPermission::Default);
	EXPECT_TRUE(OnlyChanged({ "game/permissions" }));
	EXPECT_FALSE(before.count("game/permissions"));
}

TEST_F(StateHashCoverageTest, Journal)
{
	auto entry = std::make_unique<GAMJournalEntry>();
	entry->Text = ieStrRef(1234);
	entry->GameTime = 1;
	entry->Chapter = 1;
	entry->unknown09 = 0;
	entry->Section = 0;
	entry->Group = 0;
	game->AddJournalEntry(std::move(entry));
	EXPECT_TRUE(OnlyChanged({ "game/journal" }));

	game->GetJournalEntry(game->GetJournalCount() - 1)->Section = 1; // done quests and so on
	EXPECT_TRUE(OnlyChanged({ "game/journal" }));
}

TEST_F(StateHashCoverageTest, WorldMap)
{
	EnsureWorldMap();
	game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	pc = game->GetPC(0, false);
	map = pc->GetCurrentArea();
	before = Sections(*game);

	const WorldMapArray* maps = core->GetWorldMapArray();
	ASSERT_NE(maps, nullptr);
	WorldMap* worldmap = maps->GetWorldMap(0);
	ASSERT_GT(worldmap->GetEntryCount(), 0);
	WMPAreaEntry* entry = worldmap->GetEntry(0);
	entry->SetAreaStatus(WMP_ENTRY_VISITED, BitOp::XOR);
	EXPECT_TRUE(OnlyChanged({ "game/worldmap" }));
}

TEST_F(StateHashCoverageTest, Store)
{
	// the demo has no store: write one into the cache, where the engine looks for saved stores
	auto store = std::make_unique<Store>();
	store->version = STOVersion::V1_0;
	store->Name = "simstore";
	std::fill(std::begin(store->unknown), std::end(store->unknown), 0);
	std::fill(std::begin(store->unknown2), std::end(store->unknown2), 0);
	std::fill(std::begin(store->unknown3), std::end(store->unknown3), 0);
	auto* item = new STOItem();
	item->ItemResRef = "ruby";
	item->AmountInStock = 5;
	std::fill(std::begin(item->unknown2), std::end(item->unknown2), 0);
	store->items.push_back(item);
	{
		auto stoMgr = MakePluginHolder<StoreMgr>(IE_STO_CLASS_ID);
		ASSERT_NE(stoMgr, nullptr);
		std::unique_ptr<DataStream> str { core->GetCache().Create("simstore.sto") };
		ASSERT_NE(str, nullptr);
		ASSERT_TRUE(stoMgr->PutStore(str.get(), store.get()));
	}

	Store* loaded = gamedata->GetStore(ResRef("simstore"));
	ASSERT_NE(loaded, nullptr);
	ASSERT_EQ(loaded->items.size(), 1u);
	EXPECT_TRUE(OnlyChanged({ "game/stores" }));

	loaded->items[0]->AmountInStock = 4; // somebody bought a ruby
	EXPECT_TRUE(OnlyChanged({ "game/stores" }));

	gamedata->SaveAllStores(); // back to the cache: out of memory, out of the hash
	EXPECT_TRUE(OnlyChanged({ "game/stores" }));
}

TEST_F(StateHashCoverageTest, ScriptTimersTriggersAndObjectReferences)
{
	pc->StartTimer(7, 30);
	EXPECT_TRUE(OnlyChanged({ ActorSection(pc, "runtime") }));

	pc->objects.LastAttacker = game->GetPC(1, false)->GetGlobalID();
	EXPECT_TRUE(OnlyChanged({ ActorSection(pc, "runtime") }));

	pc->AddTrigger(TriggerEntry(trigger_attackedby, pc->objects.LastAttacker));
	EXPECT_TRUE(OnlyChanged({ ActorSection(pc, "runtime") }));

	game->StartTimer(3, 10);
	EXPECT_TRUE(OnlyChanged({ "game/runtime" }));

	map->StartTimer(3, 10);
	EXPECT_TRUE(OnlyChanged({ MapSection("runtime") }));
}

// the state S2 added: rule options, pause, cutscene, resting, fades and shakes, the stance
// clock and visual effects
TEST_F(StateHashCoverageTest, SimulationClocksAndOptions)
{
	game->ruleOptions.gore = !game->ruleOptions.gore;
	EXPECT_TRUE(OnlyChanged({ "game/options" }));
	game->ruleOptions.weather = !game->ruleOptions.weather;
	EXPECT_TRUE(OnlyChanged({ "game/options" }));

	game->SetPaused(!game->IsPaused());
	EXPECT_TRUE(OnlyChanged({ "game/runtime" }));
	game->SetCutscene(!game->InCutscene());
	EXPECT_TRUE(OnlyChanged({ "game/runtime" }));
	game->SetRestingUntilHealed(!game->IsRestingUntilHealed());
	EXPECT_TRUE(OnlyChanged({ "game/runtime" }));
	const GlobalTimer::SimState timer = core->timer.GetSimState();
	core->timer.SetScreenShake(Point(4, 4), 10);
	EXPECT_TRUE(OnlyChanged({ "game/runtime" }));
	core->timer.SetSimState(timer);
	EXPECT_TRUE(OnlyChanged({ "game/runtime" }));

	pc->AdvanceStanceClock();
	EXPECT_TRUE(OnlyChanged({ ActorSection(pc, "runtime") }));

	auto vvc = gamedata->GetScriptedAnimation(ResRef("firescis"), false);
	ASSERT_NE(vvc, nullptr);
	pc->AddVVCell(std::move(vvc));
	EXPECT_TRUE(OnlyChanged({ ActorSection(pc, "runtime") }));
	vvc = gamedata->GetScriptedAnimation(ResRef("firescis"), false);
	ASSERT_NE(vvc, nullptr);
	vvc->SetPos(pc->Pos);
	map->AddVVCell(std::move(vvc));
	EXPECT_TRUE(OnlyChanged({ MapSection("vfx") }));
	// a tick of the clock: both cells wait for their first frame
	map->UpdateVisualEffects();
	EXPECT_TRUE(OnlyChanged({ ActorSection(pc, "runtime"), MapSection("vfx") }));
}

TEST_F(StateHashCoverageTest, FogOfWar)
{
	map->FillExplored(false);
	before = Sections(*game);
	ASSERT_TRUE(map->ExploreTile(FogPoint(2, 3), true));
	EXPECT_TRUE(OnlyChanged({ MapSection("fog") }));
	map->FillExplored(true);
	EXPECT_TRUE(OnlyChanged({ MapSection("fog") }));
}

TEST_F(StateHashCoverageTest, TrapsAndInfoPoints)
{
	TileMap* tiles = map->GetTileMap();
	ASSERT_NE(tiles, nullptr);
	if (tiles->GetInfoPointCount() == 0) GTEST_SKIP() << "the demo area has no info points";
	InfoPoint* ip = tiles->GetInfoPoint(size_t(0));
	ip->Trapped = !ip->Trapped;
	EXPECT_TRUE(OnlyChanged({ MapSection("core") }));
	ip->Flags ^= TRAP_DEACTIVATED;
	EXPECT_TRUE(OnlyChanged({ MapSection("core") }));
	ip->AddTrigger(TriggerEntry(trigger_entered, pc->GetGlobalID()));
	EXPECT_TRUE(OnlyChanged({ MapSection("runtime") }));
}

// S3: queued commands and held items are part of the save (a lockstep save must keep the
// commands every peer has agreed on); they come back in order, stamped as they were
TEST_F(SimulationSaveTest, PendingCommandsAndHeldItemsAreSaved)
{
	EnsureWorldMap();
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	RunTicks(game, 0, 10);
	Actor* pc0 = game->GetPC(0, false);

	CommandQueue& queue = game->GetCommandQueue();
	queue.inputDelay = 3; // as in lockstep: commands wait a few ticks
	game->SubmitCommand(Command::Action(pc0->GetGlobalID(), "MoveToPoint([900.760])"));
	Command peer(CommandVerb::Stop);
	peer.actors.push_back(pc0->GetGlobalID());
	peer.tick = game->RealTime + 2;
	peer.seat = 1;
	peer.sequence = 41;
	queue.Insert(peer);
	auto* ruby = new CREItem();
	ASSERT_TRUE(CreateItemCore(ruby, ResRef("ruby"), 3, 0, 0));
	game->SetHeldItem(1, ruby);
	const std::vector<Command> pending = queue.PendingCommands();
	ASSERT_EQ(pending.size(), 2u);

	const path_t root = SaveRoot();
	const path_t folder = Save(root);
	ASSERT_FALSE(folder.empty());

	core->LoadGame(SaveAt(folder), GAMVersion::GemRB);
	Game* loaded = EnterLoadedGame();
	ASSERT_NE(loaded, nullptr);
	const CommandQueue& restored = loaded->GetCommandQueue();
	EXPECT_EQ(restored.PendingCommands(), pending);
	EXPECT_EQ(restored.NextSequence(0), 1u);
	EXPECT_EQ(restored.NextSequence(1), 42u);
	const CREItem* held = loaded->GetHeldItem(1);
	ASSERT_NE(held, nullptr);
	EXPECT_EQ(held->ItemResRef, ResRef("ruby"));
	EXPECT_EQ(held->Usages[0], 3);
	EXPECT_EQ(loaded->GetHeldItem(0), nullptr);

	// they apply at their ticks after loading
	loaded->GetCommandQueue().inputDelay = 3;
	for (int i = 0; i < 4 && loaded->GetCommandQueue().Pending(); ++i) {
		DeterminismHarness::Tick(loaded);
	}
	EXPECT_EQ(loaded->GetCommandQueue().Pending(), 0u);
	loaded->GetCommandQueue().inputDelay = 0;
	RemoveTree(root);
}
}

#endif
