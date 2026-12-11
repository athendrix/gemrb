// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Starting a game without the GUI (fork/ARCHITECTURE.md, S5): loading a savegame folder and
// starting a new game with a party through Interface::TryLoadGame() and Interface::EnterGame(),
// compared with the steps the GUI path took before they moved into the core.

// FIXME: remove once fixed, this is excluding non-linux build bots (as the other live tests)
#if defined(USE_OPENGL_BACKEND) || (!defined(__APPLE__) && !defined(WIN32))

	#include "DeterminismHarness.h"

	#include "../../core/ActorMgr.h"
	#include "../../core/ArchiveImporter.h"
	#include "../../core/CacheDir.h"
	#include "../../core/Determinism.h"
	#include "../../core/GUI/GameControl.h"
	#include "../../core/GameScript/GSUtils.h"
	#include "../../core/Interface.h"
	#include "../../includes/ie_stats.h"
	#include "../../core/PluginMgr.h"
	#include "../../core/SaveGame.h"
	#include "../../core/SaveGameIterator.h"
	#include "../../core/SimulationSave.h"
	#include "../../core/StateHash.h"
	#include "../../core/Streams/FileStream.h"
	#include "../../core/System/VFS.h"

	#include <gtest/gtest.h>
	#include <string>
	#include <unistd.h>
	#include <vector>

namespace GemRB {

class GameStartTest : public LiveGameTest {
public:
	static void SetUpTestSuite()
	{
		LiveGameTest::SetUpTestSuite();
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
		// Interface::TryLoadGame() reads the world map with the game
		core->LoadGame(nullptr, GAMVersion::GemRB);
	}

	static void TearDownTestSuite()
	{
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		LiveGameTest::TearDownTestSuite();
	}

	struct State {
		uint64_t hash = 0;
		std::vector<StateHashSection> sections;
	};

	static State Hash()
	{
		State state;
		state.hash = ComputeStateHash(*core->GetGame(), &state.sections);
		return state;
	}

	static ::testing::AssertionResult Same(const State& a, const State& b)
	{
		if (a.hash == b.hash) return ::testing::AssertionSuccess();
		auto failure = ::testing::AssertionFailure();
		failure << std::hex << a.hash << " != " << b.hash << std::dec << ", sections:";
		for (size_t i = 0; i < std::min(a.sections.size(), b.sections.size()); ++i) {
			if (a.sections[i].hash != b.sections[i].hash || a.sections[i].name != b.sections[i].name) {
				failure << "\n  " << a.sections[i].name << " / " << b.sections[i].name;
			}
		}
		if (a.sections.size() != b.sections.size()) failure << "\n  (section counts differ)";
		return failure;
	}

	/**
	 * What Interface::HandleFlags() did for QF_ENTERGAME before entering moved into the core
	 * (Interface::EnterGame()), with the GUI scripts' part (Game.py's EnterGame) spelled out.
	 */
	static Game* GuiPathEnter()
	{
		Game* game = core->GetGame();
		if (!game) return nullptr;
		game->ConsolidateParty();
		// StartGameControl(): a fresh GameControl, a paused game outside of cutscenes
		game->SetPaused(true);
		game->SetCutscene(false);
		// Game.py: EnterGame
		game->SetPartySize(core->GetDictionary().Get("MaxPartySize", 6));
		game->SetProtagonistMode(ProtagonistMode::Yes);
		const Actor* actor = core->GetFirstSelectedPC(true);
		if (actor) {
			core->GetGameControl()->ChangeMap(actor, true);
		}
		SimulationSave::Commit(*game);
		return game;
	}

	/** Runs ticks with a few movement commands, as players would give. */
	static void Play(Game* game, unsigned int ticks)
	{
		const std::vector<DeterminismHarness::Command> commands = {
			{ 3, 0, "MoveToPoint([1100.900])" },
			{ 7, 1, "MoveToPoint([800.850])" },
			{ 40, 0, "RandomWalk()" },
		};
		for (unsigned int tick = 1; tick <= ticks; ++tick) {
			SimHarness::QueueScripted(game, commands, tick, [](const std::string& error) {
				ADD_FAILURE() << error;
			});
			DeterminismHarness::Tick(game);
		}
	}

	/** A fresh, empty directory for this process. */
	static path_t TempDir(const char* name)
	{
		path_t dir = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-{}-{}", name, getpid()));
		RemoveTree(dir);
		EXPECT_TRUE(MakeDirectories(dir));
		return dir;
	}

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

	/** Saves the current game through the engine into a new slot under root; returns its folder. */
	static path_t SaveUnder(const path_t& root, const char* name)
	{
		core->config.SavePath = root;
		const auto& sgi = core->GetSaveGameIterator();
		EXPECT_EQ(sgi->CreateSaveGame(Holder<SaveGame>(), StringView(name), nullptr, true), GEM_OK);
		const path_t saveDir = PathJoin(root, "save");
		DirectoryIterator dir(saveDir);
		dir.SetFlags(DirectoryIterator::Directories);
		if (!dir) return path_t();
		do {
			const path_t entry = dir.GetName();
			if (entry.find(name) != path_t::npos) return PathJoin(saveDir, entry);
		} while (++dir);
		return path_t();
	}

	static std::function<void(const std::string&)> FailOnError()
	{
		return [](const std::string& error) {
			ADD_FAILURE() << error;
		};
	}
};

// a demo game saved through the engine and loaded back through both paths: the same state on
// entering, and the same after playing on
TEST_F(GameStartTest, LoadedSaveMatchesGuiPath)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	Play(game, 60);
	const path_t folder = SaveUnder(TempDir("gamestart"), "startsave");
	ASSERT_FALSE(folder.empty());

	core->LoadGame(SaveGameIterator::OpenFolder(folder), GAMVersion::GemRB);
	game = GuiPathEnter();
	ASSERT_NE(game, nullptr);
	ASSERT_NE(game->GetCurrentArea(), nullptr);
	const State guiEntered = Hash();
	Play(game, 80);
	const State guiPlayed = Hash();

	game = SimHarness::LoadSaveFolder(folder, FailOnError());
	ASSERT_NE(game, nullptr);
	EXPECT_EQ(game->GetPartySize(false), 2);
	ASSERT_NE(game->GetCurrentArea(), nullptr);
	EXPECT_EQ(game->CurrentArea, ResRef("AR0100"));
	EXPECT_TRUE(game->IsPaused()); // until the player (or the loading screen) unpauses
	EXPECT_TRUE(Same(Hash(), guiEntered));
	Play(game, 80);
	EXPECT_TRUE(Same(Hash(), guiPlayed));

	// and again: loading is repeatable
	game = SimHarness::LoadSaveFolder(folder, FailOnError());
	ASSERT_NE(game, nullptr);
	EXPECT_TRUE(Same(Hash(), guiEntered));

	RemoveTree(PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-gamestart-{}", getpid())));
}

// a new game from the starting state with a party, as GemRB.LoadGame(None), GemRB.CreatePlayer and
// GemRB.EnterGame do, against SimHarness::NewGame()
TEST_F(GameStartTest, NewGameMatchesGuiPath)
{
	core->SetGame(nullptr);
	core->LoadGame(nullptr, GAMVersion::GemRB);
	ASSERT_GE(gamedata->LoadCreature(ResRef("protagon"), 1), 0); // GemRB.CreatePlayer ("protagon", 1)
	ASSERT_GE(gamedata->LoadCreature(ResRef("protagon"), 2), 0);
	Game* game = GuiPathEnter();
	ASSERT_NE(game, nullptr);
	const State guiEntered = Hash();
	Play(game, 80);
	const State guiPlayed = Hash();

	game = SimHarness::NewGame({ "protagon", "protagon.cre" }, FailOnError());
	ASSERT_NE(game, nullptr);
	EXPECT_EQ(game->GetPartySize(false), 2);
	ASSERT_NE(game->GetCurrentArea(), nullptr);
	EXPECT_EQ(game->CurrentArea, ResRef("AR0100")); // startare.2da
	EXPECT_TRUE(Same(Hash(), guiEntered));
	Play(game, 80);
	EXPECT_TRUE(Same(Hash(), guiPlayed));
}

// a pre-made character from a .CHR file anywhere joins like the same creature by name
TEST_F(GameStartTest, NewGameWithCharacterFiles)
{
	const path_t dir = TempDir("gamestart-chr");
	const path_t chr = PathJoin(dir, "hero.chr");
	{
		Actor* actor = gamedata->GetCreature(ResRef("protagon"), 1);
		ASSERT_NE(actor, nullptr);
		actor->CreateStats(); // a character file carries the party member's data
		auto actorMgr = GetImporter<ActorMgr>(IE_CRE_CLASS_ID);
		ASSERT_NE(actorMgr, nullptr);
		FileStream out;
		ASSERT_TRUE(out.Create(chr));
		ASSERT_GE(actorMgr->PutActor(&out, actor, true), 0);
		delete actor;
	}

	Game* game = SimHarness::NewGame({ chr, "protagon" }, FailOnError());
	ASSERT_NE(game, nullptr);
	ASSERT_EQ(game->GetPartySize(false), 2);
	const Actor* first = game->GetPC(0, false);
	const Actor* second = game->GetPC(1, false);
	EXPECT_EQ(first->InParty, 1);
	EXPECT_EQ(first->GetCurrentArea(), game->GetCurrentArea());
	EXPECT_EQ(first->GetBase(IE_HITPOINTS), second->GetBase(IE_HITPOINTS));
	EXPECT_EQ(first->GetBase(IE_CLASS), second->GetBase(IE_CLASS));
	EXPECT_NE(first->Pos, second->Pos); // their own start positions

	// what cannot be found fails cleanly
	std::string message;
	const auto record = [&message](const std::string& error) {
		message = error;
	};
	EXPECT_EQ(SimHarness::NewGame({ PathJoin(dir, "missing.chr") }, record), nullptr);
	EXPECT_FALSE(message.empty());
	message.clear();
	EXPECT_EQ(SimHarness::NewGame({ "nosuchcreature" }, record), nullptr);
	EXPECT_FALSE(message.empty());
	message.clear();
	EXPECT_EQ(SimHarness::NewGame({}, record), nullptr);
	EXPECT_FALSE(message.empty());
	RemoveTree(dir);
}

// broken or foreign saves come from other machines in multiplayer: they fail to load, the
// process goes on
TEST_F(GameStartTest, BrokenSavesFailCleanly)
{
	const path_t root = TempDir("gamestart-broken");
	std::string message;
	const auto record = [&message](const std::string& error) {
		message = error;
	};

	// no folder at all
	EXPECT_EQ(SimHarness::LoadSaveFolder(PathJoin(root, "nothing"), record), nullptr);
	EXPECT_FALSE(message.empty());

	// a folder without this game's files
	message.clear();
	const path_t empty = PathJoin(root, "000000003-Empty");
	ASSERT_TRUE(MakeDirectory(empty));
	EXPECT_EQ(SimHarness::LoadSaveFolder(empty, record), nullptr);
	EXPECT_FALSE(message.empty());

	// a real save with a corrupted SAV: an absurd file name length, then a truncated entry
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	const path_t folder = SaveUnder(root, "broken");
	ASSERT_FALSE(folder.empty());
	const path_t sav = PathJoinExt(folder, core->GameNameResRef, "sav");
	const auto writeSav = [&sav](const std::vector<uint8_t>& bytes) {
		FileStream out;
		ASSERT_TRUE(out.Create(sav));
		out.Write(bytes.data(), bytes.size());
	};
	writeSav({ 'S', 'A', 'V', ' ', 'V', '1', '.', '0', 0xff, 0xff, 0xff, 0x7f, 'x' });
	message.clear();
	EXPECT_EQ(SimHarness::LoadSaveFolder(folder, record), nullptr);
	EXPECT_FALSE(message.empty());
	writeSav({ 'S', 'A', 'V', ' ', 'V', '1', '.', '0', 7, 0, 0, 0, 'a', '.', 's', 't', 'o', 0, 0, 10, 0, 0, 0, 0xff, 0xff, 0, 0 });
	message.clear();
	EXPECT_EQ(SimHarness::LoadSaveFolder(folder, record), nullptr);
	EXPECT_FALSE(message.empty());
	writeSav({ 'S', 'A', 'V', ' ', 'V', '1', '.', '0', 9, 0, 0, 0, '.', '.', '/', 'x', '.', 's', 't', 'o', 0, 0, 0, 0, 0, 0, 0, 0, 0 });
	message.clear();
	EXPECT_EQ(SimHarness::LoadSaveFolder(folder, record), nullptr);
	EXPECT_FALSE(message.empty());

	// the engine still works
	EXPECT_NE(DeterminismHarness::LoadDemoGame(), nullptr);
	RemoveTree(root);
}

// GemRB's own save fixture is BG1's: its SAV unpacks into the cache without BG1's data (the
// stores into the cache, the areas registered for extraction on demand). Entering it needs BG1's
// data (area tilesets, creatures, scripts), so that is left to SaveGameTest with a configured BG1.
TEST_F(GameStartTest, Bg1FixtureSavUnpacks)
{
	const path_t folder = PathJoin("tests", "resources", "saves", "0 - bg1");
	const path_t sav = PathJoinExt(folder, "baldur", "sav");
	std::unique_ptr<DataStream> stream { FileStream::OpenFile(sav) };
	if (!stream) GTEST_SKIP() << "no " << sav << " in the build directory";

	core->SetGame(nullptr);
	CacheDir& cache = core->GetCache();
	cache.Clear(true);
	// the demo's saves are gem-demo.*, the fixture's baldur.*
	auto save = MakeHolder<SaveGame>(folder, path_t("bg1"), ResRef("baldur"), std::string("bg1"), 0, 0);
	core->saveGameAREExtractor = SaveGameAREExtractor(save);
	auto archive = MakePluginHolder<ArchiveImporter>(IE_SAV_CLASS_ID);
	ASSERT_NE(archive, nullptr);
	ASSERT_EQ(archive->DecompressSaveGame(stream.get(), core->saveGameAREExtractor), GEM_OK);

	size_t stores = 0;
	for (const path_t& name : cache.List()) {
		if (name.size() > 4 && name.compare(name.size() - 4, 4, ".sto") == 0) ++stores;
	}
	EXPECT_EQ(stores, 20u);
	std::unique_ptr<DataStream> friendStore { cache.OpenRead("friend.sto") };
	ASSERT_NE(friendStore, nullptr);
	EXPECT_EQ(friendStore->Size(), 1832u);

	// an area comes out of the SAV when it is needed
	EXPECT_FALSE(cache.Exists("ar0100.are"));
	EXPECT_EQ(core->saveGameAREExtractor.extractARE(ResRef("AR0100")), GEM_OK);
	std::unique_ptr<DataStream> area { cache.OpenRead("ar0100.are") };
	ASSERT_NE(area, nullptr);
	EXPECT_EQ(area->Size(), 75915u);

	core->saveGameAREExtractor = SaveGameAREExtractor(nullptr);
	cache.Clear(true);
}

}

#endif
