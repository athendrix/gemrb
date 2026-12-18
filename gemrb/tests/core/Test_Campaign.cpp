// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The EE campaigns (campaign.2da, core/Campaign.h, fork/BG1-EET.md) on the demo game with an
// EET-like campaign table: a campaign's tables replace the default ones, a new game records its
// campaign, MoveToCampaign switches a running game, and the state hash sees it only when set.

#include "LiveGameFixture.h"

#include "../../core/Campaign.h"
#include "../../core/Game.h"
#include "../../core/GameData.h"
#include "../../core/Interface.h"
#include "../../core/StateHash.h"
#include "../../core/System/VFS.h"

#include <cstdio>
#include <fmt/format.h>
#include <gtest/gtest.h>
#include <string>
#include <unistd.h>

namespace GemRB {

class CampaignTest : public LiveGameTest {
public:
	static path_t& Dir()
	{
		static path_t dir;
		return dir;
	}

	static void Write(const char* name, const char* text)
	{
		FILE* file = fopen(PathJoin(Dir(), name).c_str(), "wb");
		ASSERT_NE(file, nullptr);
		fputs(text, file);
		fclose(file);
	}

	static void SetUpTestSuite()
	{
		LiveGameTest::SetUpTestSuite();
		Dir() = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-campaign-{}", getpid()));
		ASSERT_TRUE(MakeDirectories(Dir()));
		// EET's columns (a few of them): the first row is the default campaign
		Write("campaign.2da", "2DA V1.0\n*\n"
				      "     WORLDSCRIPT INTERDIA PDIALOG  STARTARE TBPPARTY WORLDMAP MUSIC INTRO_MOVIE 25STWEAP\n"
				      "SOA  BALDUR      INTERDIA PDIALOG  STARTARE SOAPARTY WORLDMAP 33    INTRO15F    *\n"
				      "TOB  BALDUR25    25BANTER 25DIALOG 25STARTA 25PARTY  WORLDMAP 81    INTRO       25STWEAP\n"
				      "BG1  *           BGBANTER BGDIALOG BGSTARTA BGPARTY  *        159   BGINTRO     STWEAPON\n");
		Write("bgstarta.2da", "2DA V1.0\nBADVAL\n           VALUE\nSTART_AREA BG2600\nSTART_XP   0\n");
		gamedata->AddSource(Dir(), "CampaignTest", PLUGIN_RESOURCE_DIRECTORY);
	}

	static void TearDownTestSuite()
	{
		core->SelectCampaign(ResRef(), false);
		for (const char* name : { "campaign.2da", "bgstarta.2da" }) {
			unlink(PathJoin(Dir(), name).c_str());
		}
		rmdir(Dir().c_str());
		LiveGameTest::TearDownTestSuite();
	}
};

TEST_F(CampaignTest, RowsNameTheirTables)
{
	const std::vector<Campaign::Row> rows = Campaign::Rows();
	ASSERT_EQ(rows.size(), 3u);
	EXPECT_EQ(rows[0].name, ResRef("SOA"));
	// SoA and ToB stay GemRB's own (the expansion): no tables replaced
	EXPECT_TRUE(rows[0].tables.empty());
	EXPECT_TRUE(rows[1].tables.empty());
	EXPECT_EQ(rows[1].worldScript, ResRef("BALDUR25"));

	Campaign::Row bg1;
	ASSERT_TRUE(Campaign::Find(ResRef("bg1"), bg1)); // case-insensitive
	EXPECT_TRUE(bg1.worldScript.IsEmpty()); // *: the default one stays
	EXPECT_TRUE(bg1.worldMap.IsEmpty());
	const std::vector<std::pair<ResRef, ResRef>> expected = {
		{ "INTERDIA", "BGBANTER" }, { "PDIALOG", "BGDIALOG" }, { "STARTARE", "BGSTARTA" }, { "SOAPARTY", "BGPARTY" }, { "25STWEAP", "STWEAPON" } // the default row's * falls back to the column's name
	};
	EXPECT_EQ(bg1.tables, expected); // MUSIC and INTRO_MOVIE are not tables
	EXPECT_FALSE(Campaign::Has(ResRef("SOD")));
	EXPECT_FALSE(Campaign::IsTableColumn("intro_movie"));
	EXPECT_TRUE(Campaign::IsTableColumn("PDIALOG"));
}

TEST_F(CampaignTest, ACampaignReplacesTheDefaultTables)
{
	const ResRef script = core->GlobalScript;
	AutoTable start = gamedata->LoadTable("startare");
	ASSERT_TRUE(start);
	EXPECT_EQ(start->QueryField("START_AREA", "VALUE"), "AR0100"); // the demo's own

	ASSERT_TRUE(core->SelectCampaign(ResRef("BG1"), true));
	EXPECT_EQ(core->SelectedCampaign(), ResRef("BG1"));
	start = gamedata->LoadTable("startare");
	ASSERT_TRUE(start);
	EXPECT_EQ(start->QueryField("START_AREA", "VALUE"), "BG2600");
	EXPECT_EQ(core->GlobalScript, script);

	// no such campaign: none selected, the default tables again
	EXPECT_FALSE(core->SelectCampaign(ResRef("SOD"), true));
	EXPECT_TRUE(core->SelectedCampaign().IsEmpty());
	EXPECT_EQ(gamedata->LoadTable("startare")->QueryField("START_AREA", "VALUE"), "AR0100");
	EXPECT_TRUE(core->SelectCampaign(ResRef(), true));
	core->GlobalScript = script;
}

TEST_F(CampaignTest, MoveToCampaignSwitchesTheRunningGame)
{
	Game* game = core->GetGame();
	ASSERT_NE(game, nullptr);
	ASSERT_TRUE(game->CurrentCampaign.IsEmpty());
	const ResRef script = core->GlobalScript;
	const uint64_t before = ComputeStateHash(*game);
	EXPECT_FALSE(core->MoveToCampaign(ResRef("SOD")));
	EXPECT_EQ(ComputeStateHash(*game), before);

	ASSERT_TRUE(core->MoveToCampaign(ResRef("BG1")));
	EXPECT_EQ(game->CurrentCampaign, ResRef("BG1"));
	EXPECT_EQ(gamedata->LoadTable("startare")->QueryField("START_AREA", "VALUE"), "BG2600");
	// the campaign is game state
	EXPECT_NE(ComputeStateHash(*game), before);

	// back to no campaign: the hash of a game without one is as before
	core->SelectCampaign(ResRef(), false);
	game->CurrentCampaign.Reset();
	EXPECT_EQ(core->GlobalScript, script);
	EXPECT_EQ(ComputeStateHash(*game), before);
}

}
