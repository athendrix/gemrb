// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The cache directory in memory (CacheInMemory=1, core/CacheDir.h): the golden scenarios give the
// recorded hashes, areas swapped out come back as they were, saves still go to the save folder,
// and nothing at all is written under CachePath.

// FIXME: remove once fixed, this is excluding non-linux build bots (as the other live tests)
#if defined(USE_OPENGL_BACKEND) || (!defined(__APPLE__) && !defined(WIN32))

	#include "DeterminismHarness.h"

	#include "../../core/CacheDir.h"
	#include "../../core/Determinism.h"
	#include "../../core/Interface.h"
	#include "../../includes/ie_stats.h"
	#include "../../core/Map.h"
	#include "../../core/SaveGame.h"
	#include "../../core/SaveGameIterator.h"
	#include "../../core/StateHash.h"
	#include "../../core/System/VFS.h"
	#include "../../sim/GoldenScenarios.h"

	#include <cstring>
	#include <gtest/gtest.h>
	#include <memory>
	#include <string>
	#include <unistd.h>
	#include <vector>

namespace GemRB {

// the cache directory alone, without an engine
TEST(MemoryCacheDir, BehavesLikeADirectory)
{
	auto cache = MakeMemoryCache(1 << 20);
	EXPECT_TRUE(cache->InMemory());
	EXPECT_FALSE(cache->Exists("a.are"));
	EXPECT_EQ(cache->OpenRead("a.are"), nullptr);
	EXPECT_EQ(cache->Modify("a.are"), nullptr);

	{
		std::unique_ptr<DataStream> out { cache->Create("AR0100.are") };
		ASSERT_NE(out, nullptr);
		EXPECT_EQ(out->Write("hello", 5), 5);
		EXPECT_EQ(out->Seek(1, GEM_STREAM_START), 0);
		EXPECT_EQ(out->Write("E", 1), 1);
	}
	// names are case-insensitive, and keep the spelling they were created with
	EXPECT_TRUE(cache->Exists("ar0100.ARE"));
	ASSERT_EQ(cache->List(), std::vector<path_t> { "AR0100.are" });
	std::unique_ptr<DataStream> in { cache->OpenRead("ar0100.are") };
	ASSERT_NE(in, nullptr);
	EXPECT_EQ(in->Size(), 5u);
	EXPECT_EQ(in->filename, "AR0100.are");
	char buf[6] = {};
	EXPECT_EQ(in->Read(buf, 5), 5);
	EXPECT_STREQ(buf, "hEllo");
	EXPECT_EQ(in->Read(buf, 1), strret_t(DataStream::Error)); // no reading past the end
	EXPECT_EQ(in->Write("x", 1), strret_t(DataStream::Error)); // read-only
	EXPECT_EQ(in->Seek(6, GEM_STREAM_START), strret_t(DataStream::Error));

	// a file created anew does not change under a stream opened before
	{
		std::unique_ptr<DataStream> out { cache->Create("ar0100.are") };
		out->Write("bye", 3);
	}
	in->Seek(0, GEM_STREAM_START);
	EXPECT_EQ(in->Read(buf, 5), 5);
	EXPECT_STREQ(buf, "hEllo");
	std::unique_ptr<DataStream> again { cache->OpenRead("AR0100.ARE") };
	EXPECT_EQ(again->Size(), 3u);

	// modifying works in place
	{
		std::unique_ptr<DataStream> mod { cache->Modify("ar0100.are") };
		ASSERT_NE(mod, nullptr);
		mod->Seek(0, GEM_STREAM_END);
		mod->Write("!", 1);
	}
	std::unique_ptr<DataStream> modified { cache->OpenRead("ar0100.are") };
	EXPECT_EQ(modified->Size(), 4u);

	// removing; clearing everything or only what a save keeps needs the engine (SavedExtension)
	EXPECT_TRUE(cache->Remove("AR0100.ARE"));
	EXPECT_FALSE(cache->Remove("ar0100.are"));
	EXPECT_TRUE(cache->List().empty());
}

TEST(MemoryCacheDir, KeepsToItsLimit)
{
	auto cache = MakeMemoryCache(1000);
	std::vector<char> block(600, 'x');
	{
		std::unique_ptr<DataStream> out { cache->Create("one.sto") };
		EXPECT_EQ(out->Write(block.data(), block.size()), 600);
		std::unique_ptr<DataStream> two { cache->Create("two.sto") };
		// a full cache fails writes like a full disk (a decompression bomb must not take the
		// process down)
		EXPECT_EQ(two->Write(block.data(), block.size()), strret_t(DataStream::Error));
		EXPECT_EQ(two->Write(block.data(), 400), 400);
	}
	EXPECT_EQ(cache->MemoryUsed(), 1000u);
	cache->Remove("one.sto");
	EXPECT_EQ(cache->MemoryUsed(), 400u);
	{
		std::unique_ptr<DataStream> out { cache->Create("one.sto") };
		EXPECT_EQ(out->Write(block.data(), block.size()), 600);
	}
	// replacing a file gives its bytes back
	{
		std::unique_ptr<DataStream> out { cache->Create("one.sto") };
	}
	EXPECT_EQ(cache->MemoryUsed(), 400u);
}

class MemoryCacheTest : public LiveGameTest {
public:
	static path_t& CacheDirPath()
	{
		static path_t path;
		return path;
	}

	static void SetUpTestSuite()
	{
		// a CachePath of its own, which must stay empty
		CacheDirPath() = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-memcache-{}", getpid()));
		RemoveTree(CacheDirPath());
		ASSERT_TRUE(MakeDirectories(CacheDirPath()));
		StartEngine({ { "CachePath", CacheDirPath() }, { "CacheInMemory", "1" } });
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
	}

	static void TearDownTestSuite()
	{
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		LiveGameTest::TearDownTestSuite();
		EXPECT_TRUE(FilesUnder(CacheDirPath()).empty()) << "the engine wrote under CachePath";
		RemoveTree(CacheDirPath());
	}

	static std::vector<path_t> FilesUnder(const path_t& path)
	{
		std::vector<path_t> files;
		DirectoryIterator dir(path);
		dir.SetFlags(DirectoryIterator::All, true);
		if (!dir) return files;
		do {
			const path_t name = dir.GetName();
			if (name == "." || name == "..") continue;
			files.push_back(name);
		} while (++dir);
		return files;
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

	static std::vector<uint64_t> Run(const std::vector<SimHarness::Command>& commands, void (*setup)(Game*))
	{
		DeterminismHarness::Scenario scenario;
		scenario.ticks = GoldenScenarios::Ticks;
		scenario.checkpointEvery = GoldenScenarios::CheckpointEvery;
		scenario.commands = commands;
		if (setup) scenario.setup = setup;
		std::vector<uint64_t> hashes;
		for (const auto& cp : DeterminismHarness::Run(scenario)) {
			hashes.push_back(cp.hash);
		}
		return hashes;
	}
};

TEST_F(MemoryCacheTest, GoldenScenariosMatch)
{
	ASSERT_TRUE(core->GetCache().InMemory());
	EXPECT_EQ(Run(GoldenScenarios::PartyCommands(), nullptr), GoldenScenarios::PartyGolden());
	EXPECT_EQ(Run(GoldenScenarios::CombatCommands(), GoldenScenarios::CombatSetup), GoldenScenarios::CombatGolden());
	// the demo's compressed resources (BAMC) are inflated into private memory streams now, not
	// into the cache, where a session would keep every texture it ever decompressed
	EXPECT_TRUE(core->GetCache().List().empty());
	EXPECT_EQ(core->GetCache().MemoryUsed(), 0u);
	EXPECT_TRUE(FilesUnder(CacheDirPath()).empty());
}

// an area swapped out of memory (Game::DelMap(), Interface::SwapoutArea()) comes back from the
// memory cache as it was left
TEST_F(MemoryCacheTest, SwappedOutAreaComesBack)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	CacheDir& cache = core->GetCache();
	EXPECT_FALSE(cache.Exists("ar0110.are"));

	// load the other area beside the current one and change it: a variable and a creature
	Map* other = game->GetMap(ResRef("AR0110"), false);
	ASSERT_NE(other, nullptr);
	ASSERT_NE(other, game->GetCurrentArea());
	other->locals["SWAPTEST"] = 42;
	Actor* rabbit = gamedata->GetCreature(ResRef("rabbit"));
	ASSERT_NE(rabbit, nullptr);
	rabbit->SetBase(IE_HITPOINTS, 3);
	other->AddActor(rabbit, true);
	rabbit->SetPosition(Point(345, 456), false);
	const Point rabbitPos = rabbit->Pos;
	const size_t actors = other->GetActorCount(true);

	int index = game->FindMap(ResRef("AR0110"));
	ASSERT_GE(index, 0);
	ASSERT_EQ(game->DelMap(unsigned(index), true), 1);
	EXPECT_LT(game->FindMap(ResRef("AR0110")), 0);
	ASSERT_TRUE(cache.Exists("ar0110.are"));
	EXPECT_TRUE(FilesUnder(CacheDirPath()).empty());

	Map* back = game->GetMap(ResRef("AR0110"), false);
	ASSERT_NE(back, nullptr);
	EXPECT_EQ(back->GetLocal(ieVariable("SWAPTEST"), 0), 42);
	EXPECT_EQ(back->GetActorCount(true), actors);
	// the original area format keeps the creature's original scripting name, not one set at run
	// time, so look for it where it was left
	const Actor* returned = nullptr;
	for (const Actor* actor : back->GetAllActors()) {
		if (actor->Pos == rabbitPos) returned = actor;
	}
	ASSERT_NE(returned, nullptr);
	EXPECT_EQ(returned->GetBase(IE_HITPOINTS), 3u);

	// a new game starts from the pristine area again
	game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	EXPECT_FALSE(cache.Exists("ar0110.are"));
	Map* pristine = game->GetMap(ResRef("AR0110"), false);
	ASSERT_NE(pristine, nullptr);
	EXPECT_EQ(pristine->GetLocal(ieVariable("SWAPTEST"), 0), 0);
	for (const Actor* actor : pristine->GetAllActors()) {
		EXPECT_NE(actor->Pos, rabbitPos);
	}
}

// saving still writes the normal save folder (SavePath), loading reads it back, and the cache
// directory stays empty all along
TEST_F(MemoryCacheTest, SavesGoToTheSaveFolder)
{
	core->LoadGame(nullptr, GAMVersion::GemRB); // saves write the world map, so load it
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	for (unsigned int tick = 1; tick <= 30; ++tick) {
		DeterminismHarness::Tick(game);
	}
	const uint64_t before = ComputeStateHash(*game);

	const path_t root = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-memcache-save-{}", getpid()));
	RemoveTree(root);
	ASSERT_TRUE(MakeDirectories(root));
	core->config.SavePath = root;
	const auto& sgi = core->GetSaveGameIterator();
	ASSERT_EQ(sgi->CreateSaveGame(Holder<SaveGame>(), StringView("memsave"), nullptr, true), GEM_OK);
	EXPECT_EQ(ComputeStateHash(*game), before); // saving changes nothing
	const auto saves = FilesUnder(PathJoin(root, "save"));
	ASSERT_EQ(saves.size(), 1u);
	const path_t folder = PathJoin(root, "save", saves[0]);
	EXPECT_TRUE(FileExists(PathJoinExt(folder, core->GameNameResRef, "gam")));
	EXPECT_TRUE(FileExists(PathJoinExt(folder, core->GameNameResRef, "sav")));
	EXPECT_TRUE(FilesUnder(CacheDirPath()).empty());

	// loaded through the headless path, the area comes out of the SAV into the memory cache
	game = SimHarness::LoadSaveFolder(folder, [](const std::string& error) {
		ADD_FAILURE() << error;
	});
	ASSERT_NE(game, nullptr);
	EXPECT_EQ(game->GetPartySize(false), 2);
	EXPECT_TRUE(core->GetCache().Exists("ar0100.are"));
	EXPECT_TRUE(FilesUnder(CacheDirPath()).empty());
	RemoveTree(root);
}

TEST_F(MemoryCacheTest, NothingWrittenUnderCachePath)
{
	EXPECT_TRUE(FilesUnder(CacheDirPath()).empty());
}

}

#endif
