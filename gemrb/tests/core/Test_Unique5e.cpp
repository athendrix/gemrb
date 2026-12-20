// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Unique items (core/Unique5e.h, fork/5e/README.md "Unique items"): the wielder rule, the scaling, the runes, only
// ever one (also in areas swapped out), never lost (scripts), the bond (away with its wielder and back, two wielders,
// death and bodies left behind, found before any Xan held it), the players' commands.

// FIXME: remove once fixed, this is excluding non-linux build bots
#if defined(USE_OPENGL_BACKEND) || (!defined(__APPLE__) && !defined(WIN32))

	#include "DeterminismHarness.h"
	#include "LiveGameFixture.h"

	#include "../../core/Command.h"
	#include "../../core/CommandVerbs.h"
	#include "../../core/Determinism.h"
	#include "../../core/Game.h"
	#include "../../core/Item.h"
	#include "../../core/Map.h"
	#include "../../core/Rules5e.h"
	#include "../../core/Spellbook.h"
	#include "../../core/TileMap.h"
	#include "../../core/Unique5e.h"
	#include "../../core/GameScript/GSUtils.h"
	#include "../../core/Scriptable/Actor.h"
	#include "../../core/Scriptable/Container.h"
	#include "../../core/Streams/DataStream.h"
	#include "../../core/System/VFS.h"
	#include "../../includes/SClassID.h"
	#include "../../includes/ie_stats.h"

	#include <gtest/gtest.h>

namespace GemRB {

namespace {
	const ResRef Blade("xblade");
	const ResRef Alias("xblade2");
	const ResRef Rune("xrune");
	const path_t ResourceDir = "unique5e-test";

	void Put32(std::vector<uint8_t>& data, size_t at, uint32_t value)
	{
		for (int i = 0; i < 4; ++i) data[at + size_t(i)] = uint8_t(value >> (8 * i));
	}

	void Put16(std::vector<uint8_t>& data, size_t at, uint16_t value)
	{
		data[at] = uint8_t(value);
		data[at + 1] = uint8_t(value >> 8);
	}

	// a long sword (ITM V1): undroppable and critical like the mod's Moonblade, one melee ability, 1d8 slashing
	std::vector<uint8_t> SwordItem()
	{
		std::vector<uint8_t> data(0x72 + 0x38, 0);
		std::copy_n("ITM V1  ", 8, data.begin());
		Put32(data, 0x08, 0xffffffff);
		Put32(data, 0x0c, 0xffffffff);
		Put32(data, 0x18, 0x01 | 0x08 | 0x40); // critical, displayable, magical (not movable: undroppable)
		Put16(data, 0x1c, 20); // long sword
		data[0x31] = 89; // proficiency: long sword
		Put32(data, 0x4c, 3);
		Put32(data, 0x50, 0xffffffff);
		Put32(data, 0x54, 0xffffffff);
		Put32(data, 0x64, 0x72);
		Put16(data, 0x68, 1);
		Put32(data, 0x6a, 0x72 + 0x38);
		const size_t ability = 0x72;
		data[ability + 0x00] = 1; // melee
		data[ability + 0x02] = 1; // weapon slot
		data[ability + 0x0c] = 1; // a creature
		Put16(data, ability + 0x0e, 1);
		data[ability + 0x16] = 8; // d8
		data[ability + 0x18] = 1;
		Put16(data, ability + 0x1c, 3); // slashing
		Put16(data, ability + 0x2a, 1); // no projectile
		return data;
	}

	bool WriteFile(const path_t& name, const void* data, size_t size)
	{
		FILE* file = fopen(PathJoin(ResourceDir, name).c_str(), "wb");
		if (!file) return false;
		const bool written = fwrite(data, 1, size, file) == size;
		fclose(file);
		return written;
	}

	int Count(const Actor* actor, const ResRef& resref)
	{
		int count = 0;
		for (int i = 0; i < actor->inventory.GetSlotCount(); ++i) {
			const CREItem* item = actor->inventory.GetSlotItem(unsigned(i));
			if (item && item->ItemResRef == resref) ++count;
		}
		return count;
	}

	int SlotOf(const Actor* actor, const ResRef& resref)
	{
		for (int i = 0; i < actor->inventory.GetSlotCount(); ++i) {
			const CREItem* item = actor->inventory.GetSlotItem(unsigned(i));
			if (item && item->ItemResRef == resref) return i;
		}
		return -1;
	}

	bool HoldsGenuine(const Actor* actor)
	{
		const int slot = SlotOf(actor, Blade);
		return slot >= 0 && Unique5e::IsGenuine(*actor->inventory.GetSlotItem(unsigned(slot)));
	}

	// the GUI slot (GemRB numbering) of the backpack slot holding resref, -1 if none
	int GUISlotOf(const Actor* actor, const ResRef& resref)
	{
		for (size_t i = 0; i <= core->GetInventorySize(); ++i) {
			const CREItem* item = actor->inventory.GetSlotItem(core->QuerySlot(unsigned(i)));
			if (item && item->ItemResRef == resref) return int(i);
		}
		return -1;
	}

	Command PCCommand(CommandVerb verb, const Actor* actor, int32_t i0 = 0, int32_t i1 = 0, int32_t i2 = 0, int32_t i3 = 0)
	{
		Command cmd(verb);
		cmd.actors.push_back(actor->GetGlobalID());
		cmd.ints = { i0, i1, i2, i3 };
		return cmd;
	}

	// a copy as scripts and cheats make it: no mark
	CREItem* Copy(const ResRef& resref)
	{
		auto* item = new CREItem();
		if (!CreateItemCore(item, resref, 0, 0, 0)) {
			delete item;
			return nullptr;
		}
		return item;
	}
}

class Unique5eTest : public LiveGameTest {
public:
	static void SetUpTestSuite()
	{
		LiveGameTest::SetUpTestSuite();
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
		if (!DirExists(ResourceDir) && !MakeDirectory(ResourceDir)) return;
		// the blade and another mod's copy of it
		const std::vector<uint8_t> sword = SwordItem();
		WriteFile("xblade.itm", sword.data(), sword.size());
		WriteFile("xblade2.itm", sword.data(), sword.size());
		// a rune: the shared detect.spl made innate
		DataStream* str = gamedata->GetResourceStream("detect", IE_SPL_CLASS_ID);
		if (str) {
			std::vector<uint8_t> spell(str->Size());
			str->Read(spell.data(), spell.size());
			delete str;
			if (spell.size() > 0x72) {
				Put16(spell, 0x1c, 4);
				const uint32_t abilities = uint32_t(spell[0x64]) | uint32_t(spell[0x65]) << 8 | uint32_t(spell[0x66]) << 16 | uint32_t(spell[0x67]) << 24;
				const uint16_t count = uint16_t(spell[0x68] | spell[0x69] << 8);
				for (uint16_t i = 0; i < count && abilities + i * 0x28u + 4 <= spell.size(); ++i) {
					Put16(spell, abilities + i * 0x28u + 2, 4);
				}
				WriteFile("xrune.spl", spell.data(), spell.size());
			}
		}
		gamedata->AddSource(ResourceDir, "unique5e test", PLUGIN_RESOURCE_DIRECTORY);
		// the demo entered with a party of two, as the determinism harness does
		SimHarness::LoadDemoGame();
	}

	static void TearDownTestSuite()
	{
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		LiveGameTest::TearDownTestSuite();
	}

protected:
	Game* game = nullptr;
	Actor* pc0 = nullptr;
	Actor* pc1 = nullptr;

	const FifthEditionRules::Unique& Row() const { return game->rules5e.uniques.front(); }

	void SetUp() override
	{
		game = core->GetGame();
		ASSERT_NE(game, nullptr);
		ASSERT_GE(game->GetPartySize(false), 2);
		pc0 = game->GetPC(0, false);
		pc1 = game->GetPC(1, false);
		saved = game->rules5e;
		FifthEditionRules::Unique unique;
		unique.item = Blade;
		unique.aliases = { Alias };
		unique.names = { "XAN" };
		unique.scripts = { "XANSCRIPT" };
		unique.tiers = { 1, 5, 9, 13, 17 };
		unique.runes = { { Rune, 1, 2 } };
		unique.proficient = true;
		unique.start = true;
		game->rules5e.uniques = { unique };
		// not wielders, not created characters, nothing of the blade's anywhere
		pc0->SetName(u"Gorion's Ward", 0);
		pc1->SetName(u"Imoen", 0);
		pc0->SetScriptName(ieVariable("protagon"));
		pc1->SetScriptName(ieVariable("imoen"));
		pc0->SetBase(IE_MC_FLAGS, pc0->GetBase(IE_MC_FLAGS) & ~MC_EXPORTABLE);
		pc1->SetBase(IE_MC_FLAGS, pc1->GetBase(IE_MC_FLAGS) & ~MC_EXPORTABLE);
		pc0->SetBase(IE_LEVEL, 1);
		pc1->SetBase(IE_LEVEL, 1);
		Clear();
	}

	void TearDown() override
	{
		Clear();
		game->rules5e = saved;
	}

	void Clear()
	{
		const auto named = [](const ResRef& item) { return item == Blade || item == Alias; };
		Unique5e::DestroyEverywhere(*game, named, [](const CREItem&) { return true; });
		game->locals[Unique5e::GenerationVariable(Row())] = 0;
		pc0->spellbook.RemoveSpell(Rune);
		pc1->spellbook.RemoveSpell(Rune);
	}

	void MakeXan(Actor* actor, const char16_t* name = u"Xander") const
	{
		actor->SetName(String(name), 0);
		actor->SetBase(IE_MC_FLAGS, actor->GetBase(IE_MC_FLAGS) | MC_EXPORTABLE);
	}

	ieWord Generation() const { return Unique5e::Generation(*game, Row()); }

	// a creature outside the party in map (companion Xan with the wielders' script name, or someone else)
	static Actor* Creature(Map* map, const Point& at, const char16_t* name, const char* script = "")
	{
		Actor* npc = gamedata->GetCreature(ResRef("rabbit"));
		if (!npc) return nullptr;
		npc->SetName(String(name), 0);
		npc->SetScriptName(ieVariable(script));
		map->AddActor(npc, true);
		npc->SetPosition(at, true);
		return npc;
	}

	static void Gone(Map* map, Actor* npc)
	{
		map->RemoveActor(npc);
		delete npc;
	}

	// the one item, created for the test on a creature
	void GiveGenuineTo(Actor* actor, ieWord generation = 1) const
	{
		auto* item = new CREItem();
		ASSERT_TRUE(CreateItemCore(item, Blade, 0, Unique5e::Mark(Row()), generation));
		game->locals[Unique5e::GenerationVariable(Row())] = generation;
		ASSERT_EQ(actor->inventory.AddSlotItem(item, SLOT_ONLYINVENTORY), ASI_SUCCESS);
	}

	// the other area of the demo (not the current one), loaded
	ResRef OtherArea() const
	{
		const Map* current = game->GetCurrentArea();
		return current && current->GetScriptRef() == ResRef("ar0110") ? ResRef("ar0100") : ResRef("ar0110");
	}

	void Unload(const ResRef& area) const
	{
		const int index = game->FindMap(area);
		if (index >= 0) game->DelMap(unsigned(index), 1);
	}

	// the one item, created for the test (as the start does)
	void GiveGenuine(Actor* actor) const
	{
		auto* item = new CREItem();
		ASSERT_TRUE(CreateItemCore(item, Blade, 0, Unique5e::Mark(Row()), 1));
		game->locals[Unique5e::GenerationVariable(Row())] = 1;
		ASSERT_EQ(actor->inventory.AddSlotItem(item, SLOT_ONLYINVENTORY), ASI_SUCCESS);
		ASSERT_TRUE(Unique5e::IsGenuine(*item));
	}

private:
	FifthEditionRules saved;
};

TEST_F(Unique5eTest, WieldersByNamePrefixAnyCaseOrScriptName)
{
	const auto& row = Row();
	EXPECT_FALSE(Unique5e::IsWielder(*pc0, row));
	for (const char16_t* name : { u"Xan", u"xan", u"XANDER", u"Xanthe the Bold" }) {
		pc0->SetName(String(name), 0);
		EXPECT_TRUE(Unique5e::IsWielder(*pc0, row)) << "a name starting with Xan, any case";
	}
	for (const char16_t* name : { u"Xa", u"Alexander", u" Imoen" }) {
		pc0->SetName(String(name), 0);
		EXPECT_FALSE(Unique5e::IsWielder(*pc0, row)) << "only a prefix counts";
	}
	pc0->SetName(u"Gorion's Ward", 0);
	pc0->SetScriptName(ieVariable("xanscript"));
	EXPECT_TRUE(Unique5e::IsWielder(*pc0, row)) << "companion Xan by his script name, any case";
	EXPECT_TRUE(Unique5e::WieldRefused(*pc1, Blade));
	EXPECT_TRUE(Unique5e::WieldRefused(*pc1, Alias)) << "another mod's copy too";
	EXPECT_FALSE(Unique5e::WieldRefused(*pc0, Blade));
	EXPECT_FALSE(Unique5e::WieldRefused(*pc1, ResRef("ruby"))) << "any other item is not ours to judge";

	const Item* item = gamedata->GetItem(Blade);
	ASSERT_NE(item, nullptr);
	EXPECT_EQ(pc1->Unusable(item), HCStrings::CantUseItem) << "Actor::Unusable: only the wielders";
	gamedata->FreeItem(item, Blade, false);
}

TEST_F(Unique5eTest, TheTableParsesAndRejectsBadCells)
{
	// a row like the mod's (Bg5e.Core Moonblade.UniqueTable) with two aliases, and bad rows that are skipped or trimmed
	const std::string table = "2DA V1.0\n*\n"
				  "         ALIASES          NAMES SCRIPTS        TIERS        RUNES                        PROFICIENT START\n"
				  "SW1H13   B5MBCPY1|B5MBCPY2 XAN  XAN|TTXAN|B5XANSOD 1,5,9,13,17 B5MBLITE:1|B5MBHAST:9|B5MBFLY:13:3 1 1\n"
				  "TOOLONGNAME *             XAN   *              1            *                            0          0\n"
				  "XBAD     SW1H13           XAN   *              5,1          NOTANUMBER:x                 0          0\n";
	// (read as 5eunique.2da is, under a name of its own: the table cache keeps what it loads, and the
	// 5e rules load only with 5erules.2da)
	const std::string name = "u5etest";
	ASSERT_TRUE(WriteFile(name + ".2da", table.data(), table.size()));
	AutoTable loaded = gamedata->LoadTable(ResRef(name), true);
	ASSERT_NE(loaded, nullptr);
	FifthEditionRules rules;
	rules.ReadUniques(*loaded);
	const auto* blade = rules.GetUnique(ResRef("b5mbcpy2"));
	ASSERT_NE(blade, nullptr) << "an alias finds its row";
	EXPECT_EQ(blade->item, ResRef("SW1H13"));
	EXPECT_EQ(blade->names, std::vector<std::string>({ "XAN" }));
	EXPECT_EQ(blade->scripts.size(), 3u);
	EXPECT_EQ(blade->TierAt(4), 1);
	EXPECT_EQ(blade->TierAt(5), 2);
	EXPECT_EQ(blade->TierAt(20), 5);
	ASSERT_EQ(blade->runes.size(), 3u);
	EXPECT_EQ(blade->runes[0].uses, 1);
	EXPECT_EQ(blade->runes[2].level, 13);
	EXPECT_EQ(blade->runes[2].uses, 3);
	EXPECT_TRUE(blade->proficient);
	EXPECT_TRUE(blade->start);
	EXPECT_EQ(rules.GetUnique(ResRef("TOOLONGN")), nullptr);
	// the bad row: its alias (another row's item), its tiers (not rising) and its rune are dropped
	const auto* bad = rules.GetUnique(ResRef("XBAD"));
	if (bad) {
		EXPECT_FALSE(bad->Matches(ResRef("SW1H13")));
		EXPECT_TRUE(bad->runes.empty());
	}
	remove(PathJoin(ResourceDir, name + ".2da").c_str());
}

TEST_F(Unique5eTest, ScalesWithTheWieldersLevelWhenAttacking)
{
	const auto& row = Row();
	const std::pair<int, int> tiers[] = { { 0, 0 }, { 1, 1 }, { 4, 1 }, { 5, 2 }, { 8, 2 }, { 9, 3 }, { 13, 4 }, { 16, 4 }, { 17, 5 }, { 20, 5 } };
	for (const auto& tier : tiers) {
		EXPECT_EQ(row.TierAt(tier.first), tier.second) << "level " << tier.first;
	}

	MakeXan(pc0);
	GiveGenuine(pc0);
	WeaponInfo wi;
	wi.slot = SlotOf(pc0, Blade);
	wi.item = gamedata->GetItem(Blade);
	ASSERT_NE(wi.item, nullptr);
	for (const auto& tier : tiers) {
		if (tier.first < 1) continue;
		pc0->SetBase(IE_LEVEL, ieDword(tier.first));
		EXPECT_EQ(Unique5e::AttackBonus(*pc0, wi), tier.second) << "level " << tier.first;
		EXPECT_EQ(Unique5e::Enchantment(*pc0, wi, 0), ieDword(tier.second));
		EXPECT_EQ(Unique5e::Enchantment(*pc0, wi, 6), 6u) << "a higher enchantment from elsewhere stays";
	}
	EXPECT_TRUE(Unique5e::Proficient(*pc0, wi));

	// nothing for anyone else, or for a copy that isn't the one
	pc0->SetName(u"Gorion's Ward", 0);
	EXPECT_EQ(Unique5e::AttackBonus(*pc0, wi), 0);
	EXPECT_FALSE(Unique5e::Proficient(*pc0, wi));
	MakeXan(pc0);
	game->locals[Unique5e::GenerationVariable(Row())] = 2;
	EXPECT_EQ(Unique5e::AttackBonus(*pc0, wi), 0) << "an out-of-date blade has no power";
	gamedata->FreeItem(wi.item, Blade, false);
}

TEST_F(Unique5eTest, CreatedXanStartsWithItOnceAndCompanionsDont)
{
	// a companion named Xan (not created) gets nothing
	pc1->SetName(u"Xan", 0);
	Unique5e::Tick(*game);
	EXPECT_EQ(Count(pc1, Blade), 0);
	EXPECT_EQ(Generation(), 0);

	MakeXan(pc0);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(pc0)) << "a created character named Xan... starts with it";
	EXPECT_EQ(Generation(), 1);
	EXPECT_EQ(Count(pc1, Blade), 0) << "companion Xan joins without one";
	for (int i = 0; i < 5; ++i) Unique5e::Tick(*game);
	EXPECT_EQ(Count(pc0, Blade) + Count(pc1, Blade), 1) << "only once";
	EXPECT_EQ(Generation(), 1);

	// the start is a game's: once it existed, a Xan in the party gets the one back (it was away), not a new start
	Clear();
	game->locals[Unique5e::GenerationVariable(Row())] = 1;
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(pc0));
	EXPECT_EQ(Generation(), 2);
	EXPECT_EQ(Count(pc0, Blade) + Count(pc1, Blade), 1);
}

TEST_F(Unique5eTest, AnotherCopyStaysWithAPartyXan)
{
	MakeXan(pc0);
	Unique5e::Tick(*game);
	ASSERT_TRUE(HoldsGenuine(pc0));
	// a mod (or a script, a cheat) gives companion Xan his own: a party Xan holds it, so it stays
	pc1->SetName(u"Xan", 0);
	ASSERT_EQ(pc1->inventory.AddSlotItem(Copy(Alias), SLOT_ONLYINVENTORY), ASI_SUCCESS);
	ASSERT_EQ(pc1->inventory.AddSlotItem(Copy(Blade), SLOT_ONLYINVENTORY), ASI_SUCCESS);
	EXPECT_EQ(Unique5e::Tick(*game), 2);
	EXPECT_TRUE(HoldsGenuine(pc0));
	EXPECT_EQ(Count(pc1, Blade) + Count(pc1, Alias), 0);
	EXPECT_EQ(Generation(), 1);
}

TEST_F(Unique5eTest, AnotherCopyOnAWielderAwayTakesTheBond)
{
	// away with companion Xan (no wielder in the party); another companion Xan appears with his own: the one moves to him
	Map* map = game->GetCurrentArea();
	ASSERT_NE(map, nullptr);
	Actor* bg1Xan = Creature(map, pc0->Pos + Point(40, 0), u"Xan", "xanscript");
	Actor* soaXan = Creature(map, pc0->Pos + Point(60, 0), u"Xan", "xanscript");
	ASSERT_TRUE(bg1Xan && soaXan);
	GiveGenuineTo(bg1Xan);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(bg1Xan)) << "away with its wielder";
	ASSERT_EQ(soaXan->inventory.AddSlotItem(Copy(Alias), SLOT_ONLYINVENTORY), ASI_SUCCESS);
	Unique5e::Tick(*game);
	EXPECT_EQ(Count(bg1Xan, Blade), 0) << "the old one went";
	EXPECT_TRUE(HoldsGenuine(soaXan)) << "an alias became the one";
	EXPECT_EQ(Count(soaXan, Alias), 0);
	EXPECT_EQ(Generation(), 2);

	// a copy lying in a container goes once the item exists; one picked up by a party without a wielder goes too
	map->AddItemToLocation(pc0->Pos, Copy(Blade));
	ASSERT_EQ(pc1->inventory.AddSlotItem(Copy(Blade), SLOT_ONLYINVENTORY), ASI_SUCCESS);
	Unique5e::Tick(*game);
	const Container* pile = map->GetPile(pc0->Pos);
	EXPECT_TRUE(!pile || pile->inventory.CountItems(Blade, false) == 0);
	EXPECT_EQ(Count(pc0, Blade) + Count(pc1, Blade), 0);
	EXPECT_TRUE(HoldsGenuine(soaXan));
	EXPECT_EQ(Generation(), 2);
	Gone(map, bg1Xan);
	Gone(map, soaXan);
}

TEST_F(Unique5eTest, FoundBeforeAnyXanHeldItGoesToXan)
{
	// BG1's Moonblade lying in the Nashkel mines: an ordinary item until someone takes it
	Map* map = game->GetCurrentArea();
	ASSERT_NE(map, nullptr);
	const Point at = pc0->Pos + Point(30, 0);
	map->AddItemToLocation(at, Copy(Blade));
	Unique5e::Tick(*game);
	Container* pile = map->GetPile(at);
	ASSERT_NE(pile, nullptr);
	EXPECT_EQ(pile->inventory.CountItems(Blade, false), 1);
	EXPECT_EQ(Generation(), 0);

	// picked up by a party without a wielder: it goes to companion Xan, imprisoned nearby (bonded to him)
	Actor* xan = Creature(map, pc0->Pos + Point(50, 0), u"Xan", "xanscript");
	ASSERT_NE(xan, nullptr);
	ASSERT_EQ(pc1->inventory.AddSlotItem(pile->RemoveItem(0, 0), SLOT_ONLYINVENTORY), ASI_SUCCESS);
	Unique5e::Tick(*game);
	EXPECT_EQ(Count(pc1, Blade), 0) << "it disappears from the pack";
	EXPECT_TRUE(HoldsGenuine(xan));
	EXPECT_EQ(Generation(), 1);
	// he joins: the party carries it now
	ASSERT_GE(game->JoinParty(xan, JP_JOIN), 0);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(xan));
	ASSERT_GE(game->LeaveParty(xan), 0);
	EXPECT_TRUE(HoldsGenuine(xan)) << "and he takes it when he leaves";
	map->RemoveActor(xan);
	const int npc = game->InStore(xan);
	if (npc >= 0) game->DelNPC(unsigned(npc), true);

	// found with no Xan anywhere: no one holds it, until a wielder joins
	Clear();
	map->AddItemToLocation(at, Copy(Blade));
	pile = map->GetPile(at);
	ASSERT_NE(pile, nullptr);
	ASSERT_EQ(pc1->inventory.AddSlotItem(pile->RemoveItem(0, 0), SLOT_ONLYINVENTORY), ASI_SUCCESS);
	Unique5e::Tick(*game);
	EXPECT_EQ(Count(pc0, Blade) + Count(pc1, Blade), 0);
	EXPECT_EQ(Generation(), 1) << "it exists, away";
	pc1->SetName(u"Xanthe", 0);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(pc1)) << "returns to a wielder's hand the moment one joins";
	EXPECT_EQ(Generation(), 2);

	// found by a party with a wielder: to the wielder
	Clear();
	pc1->SetName(u"Imoen", 0);
	MakeXan(pc0);
	game->locals[Unique5e::GenerationVariable(Row())] = 0;
	ASSERT_EQ(pc1->inventory.AddSlotItem(Copy(Blade), SLOT_ONLYINVENTORY), ASI_SUCCESS);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(pc0));
	EXPECT_EQ(Count(pc1, Blade), 0);
	EXPECT_EQ(Generation(), 1);
}

TEST_F(Unique5eTest, AnOutOfDateOneInAnAreaSwappedOutGoesWhenItIsLoaded)
{
	// away with companion Xan in another area, which the game swaps out
	const ResRef other = OtherArea();
	Map* away = game->GetMap(other, false);
	ASSERT_NE(away, nullptr);
	Actor* npc = Creature(away, Point(200, 200), u"Xan");
	ASSERT_NE(npc, nullptr);
	GiveGenuineTo(npc);
	Unique5e::Tick(*game);
	EXPECT_EQ(Count(npc, Blade), 1) << "a living wielder outside the party keeps it";
	const int index = game->FindMap(other);
	ASSERT_GE(index, 0);
	ASSERT_EQ(game->DelMap(unsigned(index), 1), 1) << "swapped out to the cache";
	ASSERT_LT(game->FindMap(other), 0);

	// meanwhile a wielder joins the party: it returns to their hand, the swapped-out one is out of date
	MakeXan(pc1);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(pc1));
	EXPECT_EQ(Generation(), 2);

	// loaded again, the area shows no second one
	away = game->GetMap(other, false);
	ASSERT_NE(away, nullptr);
	int there = 0;
	for (const Actor* actor : away->GetAllActors()) {
		there += Count(actor, Blade);
	}
	EXPECT_EQ(there, 1) << "the saved area still had it";
	Unique5e::Tick(*game);
	there = 0;
	for (const Actor* actor : away->GetAllActors()) {
		there += Count(actor, Blade);
	}
	EXPECT_EQ(there, 0) << "out of date: gone";
	EXPECT_TRUE(HoldsGenuine(pc1));
	Unload(other);
}

TEST_F(Unique5eTest, ScriptsCannotTakeDestroyOrDropIt)
{
	GiveGenuine(pc0);
	// DestroyItem, DestroyAllEquipment, TakePartyItem and Irenicus's TakeCreatureItems (by name, also undroppable)
	EXPECT_EQ(pc0->inventory.DestroyItem(Blade, 0, 1), 0u);
	pc0->inventory.DestroyItem("", 0, ieDword(~0u)); // everything else goes
	EXPECT_TRUE(HoldsGenuine(pc0));
	CREItem* taken = nullptr;
	EXPECT_EQ(pc0->inventory.RemoveItem(Blade, IE_INV_ITEM_UNDROPPABLE, &taken), -1);
	EXPECT_EQ(taken, nullptr);
	EXPECT_EQ(pc0->inventory.RemoveItem(Blade, 0, &taken), -1);
	EXPECT_FALSE(pc0->inventory.DropItemAtLocation(Blade, IE_INV_ITEM_UNDROPPABLE, game->GetCurrentArea(), pc0->Pos));
	EXPECT_FALSE(pc0->inventory.DropItemAtLocation(unsigned(SlotOf(pc0, Blade)), IE_INV_ITEM_UNDROPPABLE, game->GetCurrentArea(), pc0->Pos));
	EXPECT_TRUE(HoldsGenuine(pc0)) << "it stays with its holder (Irenicus's dungeon: it is still there)";
	// a copy is an ordinary item
	ASSERT_EQ(pc1->inventory.AddSlotItem(Copy(Blade), SLOT_ONLYINVENTORY), ASI_SUCCESS);
	EXPECT_EQ(pc1->inventory.DestroyItem(Blade, 0, 1), 1u);
}

TEST_F(Unique5eTest, ItGoesWithItsWielderAndComesBackWithThem)
{
	// companion Xan holds it and leaves: it goes with him (the party has no other wielder)
	pc1->SetName(u"Xan", 0);
	GiveGenuineTo(pc1);
	Unique5e::Tick(*game);
	ASSERT_TRUE(HoldsGenuine(pc1));
	ASSERT_GE(game->LeaveParty(pc1), 0);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(pc1)) << "away with its wielder";
	EXPECT_EQ(Count(pc0, Blade), 0);
	ASSERT_GE(game->JoinParty(pc1, JP_JOIN), 0);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(pc1)) << "back with him";
	EXPECT_EQ(Generation(), 1);

	// carried for him by someone else: it still goes with him
	Clear();
	GiveGenuineTo(pc0);
	ASSERT_GE(game->LeaveParty(pc1), 0);
	EXPECT_EQ(Count(pc0, Blade), 0);
	EXPECT_TRUE(HoldsGenuine(pc1));
	// a wielder joins while it is away: it returns to their hand
	MakeXan(pc0);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(pc0));
	EXPECT_EQ(Count(pc1, Blade), 0);
	EXPECT_EQ(Generation(), 1) << "moved, not made again";
	ASSERT_GE(game->JoinParty(pc1, JP_JOIN), 0);
}

TEST_F(Unique5eTest, TwoWieldersAnotherTakesUpTheBond)
{
	// a player's Xan... begins bonded; companion Xan joins without it
	MakeXan(pc0);
	pc1->SetName(u"Xan", 0);
	Unique5e::Tick(*game);
	ASSERT_TRUE(HoldsGenuine(pc0));
	EXPECT_EQ(Count(pc1, Blade), 0);
	// handed to the companion, the bond moves with it; he leaves, and the player's Xan takes it up
	CREItem* item = pc0->inventory.RemoveItem(unsigned(SlotOf(pc0, Blade)));
	ASSERT_NE(item, nullptr);
	ASSERT_EQ(pc1->inventory.AddSlotItem(item, SLOT_ONLYINVENTORY), ASI_SUCCESS);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(pc1));
	ASSERT_GE(game->LeaveParty(pc1), 0);
	EXPECT_TRUE(HoldsGenuine(pc0)) << "another wielder in the party takes up the bond";
	EXPECT_EQ(Count(pc1, Blade), 0);
	// the companion rejoins: it stays where it is
	ASSERT_GE(game->JoinParty(pc1, JP_JOIN), 0);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(pc0));
	EXPECT_EQ(Generation(), 1);
}

TEST_F(Unique5eTest, DeathKeepsItWithTheBodyUntilLeftBehind)
{
	MakeXan(pc0);
	pc1->SetName(u"Xan", 0);
	GiveGenuineTo(pc1);
	// dead in the party: it stays with the body (to be raised), though another wielder lives
	pc1->SetBaseBit(IE_STATE_ID, STATE_DEAD, true);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(pc1));
	pc1->SetBaseBit(IE_STATE_ID, STATE_DEAD, false);

	// dead outside the party, where the party is: it stays with the body
	Clear();
	const ResRef other = OtherArea();
	Map* here = game->GetCurrentArea();
	ASSERT_NE(here, nullptr);
	Actor* npc = Creature(here, pc0->Pos + Point(20, 20), u"Xan");
	ASSERT_NE(npc, nullptr);
	GiveGenuineTo(npc);
	npc->SetBaseBit(IE_STATE_ID, STATE_DEAD, true);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(npc));
	EXPECT_EQ(Count(pc0, Blade), 0);
	Gone(here, npc);

	// a body in an area the party left: it passes to the party's wielder
	Clear();
	Map* away = game->GetMap(other, false);
	ASSERT_NE(away, nullptr);
	npc = Creature(away, Point(200, 200), u"Xan");
	ASSERT_NE(npc, nullptr);
	GiveGenuineTo(npc);
	npc->SetBaseBit(IE_STATE_ID, STATE_DEAD, true);
	Unique5e::Tick(*game);
	EXPECT_EQ(Count(npc, Blade), 0);
	EXPECT_TRUE(HoldsGenuine(pc0));
	EXPECT_EQ(Generation(), 1);

	// with no wielder in the party, it waits with the body; when the body is gone, no one holds it until a wielder joins
	Clear();
	pc0->SetName(u"Gorion's Ward", 0);
	pc1->SetName(u"Imoen", 0);
	GiveGenuineTo(npc);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(npc)) << "waits with the body";
	Unique5e::Removed(*game, *npc);
	EXPECT_EQ(Count(npc, Blade), 0);
	Gone(away, npc);
	Unique5e::Tick(*game);
	EXPECT_EQ(Count(pc0, Blade) + Count(pc1, Blade), 0);
	MakeXan(pc1, u"XANDER");
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(pc1)) << "a wielder joins";
	EXPECT_EQ(Generation(), 2);
	Unload(other);
}

TEST_F(Unique5eTest, RemovedOrLyingAroundItGoesToAWielder)
{
	Map* map = game->GetCurrentArea();
	ASSERT_NE(map, nullptr);
	// someone who goes for good holding it: to the party's wielder
	MakeXan(pc0);
	Actor* npc = Creature(map, pc0->Pos + Point(20, 20), u"Imoen's double");
	ASSERT_NE(npc, nullptr);
	GiveGenuineTo(npc);
	Unique5e::Removed(*game, *npc);
	EXPECT_EQ(Count(npc, Blade), 0);
	EXPECT_TRUE(HoldsGenuine(pc0));

	// lying on the ground (a seat dropped it some other way): to the party's wielder
	Clear();
	auto* item = new CREItem();
	ASSERT_TRUE(CreateItemCore(item, Blade, 0, Unique5e::Mark(Row()), 1));
	game->locals[Unique5e::GenerationVariable(Row())] = 1;
	map->AddItemToLocation(pc1->Pos, item);
	Unique5e::Tick(*game);
	EXPECT_TRUE(HoldsGenuine(pc0));

	// with no wielder in the party: away, to companion Xan (by script name) where he is
	Clear();
	pc0->SetName(u"Gorion's Ward", 0);
	Actor* xan = Creature(map, pc0->Pos + Point(40, 0), u"Xan", "xanscript");
	ASSERT_NE(xan, nullptr);
	GiveGenuineTo(npc);
	Unique5e::Removed(*game, *npc);
	EXPECT_TRUE(HoldsGenuine(xan));
	// a creature named Xan... with no wielder's script name is not sought out
	Clear();
	xan->SetScriptName(ieVariable("someone"));
	GiveGenuineTo(npc);
	Unique5e::Removed(*game, *npc);
	EXPECT_EQ(Count(xan, Blade), 0);
	EXPECT_EQ(Generation(), 1) << "away, held by no one";
	Gone(map, npc);
	Gone(map, xan);
}

TEST_F(Unique5eTest, TakingUpTheBondMakesRoomInAFullPack)
{
	MakeXan(pc0);
	// fill the protagonist's backpack with rubies
	for (int i = 0; i < 64; ++i) {
		auto* ruby = new CREItem();
		if (!CreateItemCore(ruby, ResRef("ruby"), 1, 0, 0)) {
			delete ruby;
			break;
		}
		const int slot = pc0->inventory.FindCandidateSlot(SLOT_INVENTORY, size_t(Inventory::GetInventorySlot()));
		if (slot < 0) {
			delete ruby;
			break;
		}
		pc0->inventory.SetSlotItem(ruby, unsigned(slot));
	}
	ASSERT_LT(pc0->inventory.FindCandidateSlot(SLOT_INVENTORY, size_t(Inventory::GetInventorySlot())), 0);
	GiveGenuine(pc1);
	ASSERT_GE(game->LeaveParty(pc1), 0);
	EXPECT_TRUE(HoldsGenuine(pc0)) << "a ruby went to the ground instead";
	ASSERT_GE(game->JoinParty(pc1, JP_JOIN), 0);
	pc0->inventory.DestroyItem(ResRef("ruby"), 0, ieDword(~0u));
	Map* map = game->GetCurrentArea();
	Container* pile = map ? map->GetPile(pc0->Pos) : nullptr;
	if (pile) pile->inventory.DestroyItem(ResRef("ruby"), 0, ieDword(~0u));
}

TEST_F(Unique5eTest, RunesWhileThePartyHasIt)
{
	MakeXan(pc0);
	Unique5e::Tick(*game);
	ASSERT_TRUE(HoldsGenuine(pc0));
	EXPECT_TRUE(pc0->spellbook.KnowSpell(Rune, IE_SPELL_TYPE_INNATE));
	EXPECT_EQ(pc0->spellbook.GetMemorizedSpellsCount(Rune, IE_SPELL_TYPE_INNATE, false), 2u) << "RUNES uses";
	EXPECT_FALSE(pc1->spellbook.KnowSpell(Rune, IE_SPELL_TYPE_INNATE)) << "not a wielder";
	// a use stays used (no refresh from ticking)
	ASSERT_TRUE(pc0->spellbook.HaveSpell(Rune, HS_DEPLETE));
	Unique5e::Tick(*game);
	EXPECT_EQ(pc0->spellbook.GetMemorizedSpellsCount(Rune, IE_SPELL_TYPE_INNATE, false), 2u);
	EXPECT_EQ(pc0->spellbook.GetMemorizedSpellsCount(Rune, IE_SPELL_TYPE_INNATE, true), 1u);
	// below the rune's level: none
	game->rules5e.uniques.front().runes.front().level = 5;
	Unique5e::Tick(*game);
	EXPECT_FALSE(pc0->spellbook.KnowSpell(Rune, IE_SPELL_TYPE_INNATE));
	pc0->SetBase(IE_LEVEL, 5);
	Unique5e::Tick(*game);
	EXPECT_TRUE(pc0->spellbook.KnowSpell(Rune, IE_SPELL_TYPE_INNATE));
	// another wielder in the party has them too
	pc1->SetName(u"Xan", 0);
	pc1->SetBase(IE_LEVEL, 5);
	Unique5e::Tick(*game);
	EXPECT_TRUE(pc1->spellbook.KnowSpell(Rune, IE_SPELL_TYPE_INNATE));
	// no wielder left in the party: the blade goes away, and the runes with it
	pc0->SetName(u"Gorion's Ward", 0);
	pc1->SetName(u"Imoen", 0);
	Unique5e::Tick(*game);
	EXPECT_EQ(Count(pc0, Blade), 0);
	EXPECT_FALSE(pc0->spellbook.KnowSpell(Rune, IE_SPELL_TYPE_INNATE));
	EXPECT_FALSE(pc1->spellbook.KnowSpell(Rune, IE_SPELL_TYPE_INNATE));
}

TEST_F(Unique5eTest, PlayersMayPassItButNeverLeaveItAnywhere)
{
	MakeXan(pc0);
	GiveGenuine(pc0);
	pc1->SetPosition(pc0->Pos + Point(40, 0), true);
	// picked up (undroppable, but movable), it can't go on the ground
	ASSERT_EQ(game->RunCommand(PCCommand(CommandVerb::PickUpItem, pc0, GUISlotOf(pc0, Blade))), 1);
	ASSERT_NE(game->GetHeldItem(0), nullptr);
	EXPECT_EQ(game->RunCommand(PCCommand(CommandVerb::DropItem, pc0, -2)), ASI_FAILED);
	ASSERT_NE(game->GetHeldItem(0), nullptr) << "still in the hand";
	// not to anyone outside the party
	Map* map = game->GetCurrentArea();
	Actor* npc = gamedata->GetCreature(ResRef("rabbit"));
	ASSERT_NE(npc, nullptr);
	map->AddActor(npc, true);
	npc->SetPosition(pc0->Pos + Point(20, 0), true);
	Command toNpc = PCCommand(CommandVerb::DropItem, npc, -3);
	toNpc.target = pc0->GetGlobalID();
	EXPECT_EQ(game->RunCommand(std::move(toNpc)), ASI_FAILED);
	map->RemoveActor(npc);
	delete npc;
	// to another party member: yes
	Command give = PCCommand(CommandVerb::DropItem, pc1, -3);
	give.target = pc0->GetGlobalID();
	EXPECT_EQ(game->RunCommand(std::move(give)), ASI_SUCCESS);
	EXPECT_TRUE(HoldsGenuine(pc1));
	EXPECT_EQ(game->GetHeldItem(0), nullptr);

	// not into a container (the ground pile here)
	Container* pile = map->GetPile(pc1->Pos);
	if (pile) {
		EXPECT_EQ(game->RunCommand(PCCommand(CommandVerb::ContainerItem, pc1, GUISlotOf(pc1, Blade), 0)), 0);
		EXPECT_TRUE(HoldsGenuine(pc1));
	}
	// never destroyed through the inventory command, from the host or a peer
	Command destroy = PCCommand(CommandVerb::InventoryItem, pc1, SlotOf(pc1, Blade), 0, 0, 1);
	std::string reason;
	Command peer = destroy;
	peer.seat = 1;
	EXPECT_FALSE(CheckPeerCommand(*game, peer, &reason));
	EXPECT_EQ(game->RunCommand(std::move(destroy)), 0);
	Command unflag = PCCommand(CommandVerb::InventoryItem, pc1, SlotOf(pc1, Blade), IE_INV_ITEM_UNDROPPABLE, int32_t(BitOp::NAND), 0);
	EXPECT_EQ(game->RunCommand(std::move(unflag)), 0) << "nor made droppable";
	EXPECT_TRUE(HoldsGenuine(pc1));
}

TEST_F(Unique5eTest, TheSameOnEveryMachine)
{
	// the same game state, the same decisions: two runs of a start, a copy, going away and coming back end alike
	Map* map = game->GetCurrentArea();
	ASSERT_NE(map, nullptr);
	Actor* xan = Creature(map, pc0->Pos + Point(40, 0), u"Xan", "xanscript");
	ASSERT_NE(xan, nullptr);
	auto run = [this, xan]() {
		Clear();
		MakeXan(pc0);
		Unique5e::Tick(*game);
		xan->inventory.AddSlotItem(Copy(Alias), SLOT_ONLYINVENTORY);
		Unique5e::Tick(*game);
		pc0->SetName(u"Gorion's Ward", 0);
		Unique5e::Tick(*game);
		const int away = Count(xan, Blade);
		MakeXan(pc0, u"Xanthe");
		Unique5e::Tick(*game);
		const int slot = SlotOf(pc0, Blade);
		const CREItem* item = slot >= 0 ? pc0->inventory.GetSlotItem(unsigned(slot)) : nullptr;
		return std::make_tuple(slot, item ? item->Usages[1] : 0, item ? item->Usages[2] : 0, Generation(), away, Count(xan, Blade));
	};
	const auto first = run();
	const auto second = run();
	EXPECT_EQ(first, second);
	EXPECT_GE(std::get<0>(first), 0);
	EXPECT_EQ(std::get<3>(first), 1);
	EXPECT_EQ(std::get<4>(first), 1) << "away with companion Xan";
	EXPECT_EQ(std::get<5>(first), 0) << "back";
	Gone(map, xan);
}

}

#endif
