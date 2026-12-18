// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The BG5e mod (baldurs-gate-5e, its GemRB target: docs/engine/gemrb-target.md there) installed into
// a real BG2:EE game, played as a Valhalla session from a real save: does the game play by the mod's
// 5e rules? The session's server is started as valhalla_server_init starts it (Server::StartEngine
// with ValhallaLoadSave = auto, then Server::Start) and left to run, so the mod's global script runs.
//
// Skipped unless GEMRB_TEST_BG5E names the modded game folder (components 5, 0, 10, 20, 30, 40, 50,
// 60, 70 and 90 installed; the folder make-mod-layer.py compares) and GEMRB_TEST_BG5E_SAVE a save slot
// folder of that game whose protagonist (Player1) has not made the mod's background choice yet.
// Like the SessionRealData tests they run on their own (--gtest_filter='Bg5eRealData*'): GemRB keeps
// values from a game's data in statics.

#include "ie_stats.h"

#include "../../core/Combat5e.h"
#include "../../core/Command.h"
#include "../../core/Determinism.h"
#include "../../core/EffectQueue.h"
#include "../../core/Features5e.h"
#include "../../core/Game.h"
#include "../../core/GameData.h"
#include "../../core/Interface.h"
#include "../../core/InterfaceConfig.h"
#include "../../core/Logging/Logging.h"
#include "../../core/PluginMgr.h"
#include "../../core/Projectile.h"
#include "../../core/Rules5e.h"
#include "../../core/Scriptable/Actor.h"
#include "../../core/Spell.h"
#include "../../core/Spellbook.h"
#include "../../core/SymbolMgr.h"
#include "../../core/System/VFS.h"
#include "../../core/TableMgr.h"
#include "../../sim/ValhallaServer.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <string>
#include <unistd.h>
#include <vector>

namespace GemRB {

using Valhalla::EventType;
using Valhalla::Server;
using Valhalla::ServerConfig;

namespace {

	// CLASS.IDS, RACE.IDS and SPLSTATE.IDS values the mod uses
	constexpr ieDword MAGE = 1;
	constexpr ieDword FIGHTER = 2;
	constexpr ieDword CLERIC = 3;
	constexpr ieDword FIGHTER_MAGE = 7;
	constexpr ieDword DWARF = 4;
	constexpr ieDword HALFLING = 5;
	constexpr ieDword GNOME = 6;
	constexpr int CantripsArcane = 133;
	constexpr int CantripsDivine = 134;
	constexpr int AdvantageSave = 141;
	// per save type (5erules.2da ADV_SAVE_DEATH, _SPELL, _WANDS): the species traits
	constexpr int AdvantageSaveDeath = 143, AdvantageSaveSpell = 144, AdvantageSaveWands = 145;
	// save bits as in 5eclass.2da's SAVES column (the effect's save field)
	constexpr ieDword SaveSpell = 1, SaveDeath = 4, SaveWands = 8, SavePoly = 16;
	// how long the session runs: the background menu opens 18 game seconds after the start
	constexpr unsigned int MaxTicks = 900;

	bool CopyFolder(const path_t& from, const path_t& to)
	{
		if (!MakeDirectories(to)) return false;
		DirectoryIterator it(from);
		it.SetFlags(DirectoryIterator::Files, true);
		bool copied = false;
		for (; it; ++it) {
			std::ifstream in(it.GetFullPath(), std::ios::binary);
			std::ofstream out(PathJoin(to, it.GetName()), std::ios::binary);
			out << in.rdbuf();
			if (!in || !out) return false;
			copied = true;
		}
		return copied;
	}

	void RemoveTree(const path_t& path)
	{
		std::vector<path_t> subdirs;
		{
			DirectoryIterator dir(path);
			dir.SetFlags(DirectoryIterator::Directories);
			for (; dir; ++dir) {
				const path_t name = dir.GetName();
				if (name == "." || name == "..") continue;
				subdirs.push_back(dir.GetFullPath());
			}
		}
		for (const auto& subdir : subdirs) {
			RemoveTree(subdir);
		}
		DelTree(path, false);
		RemoveDirectory(path);
	}

	// what the scripts' Class() trigger sees
	bool IsClass(const Actor* pc, std::initializer_list<ieDword> classes)
	{
		return std::find(classes.begin(), classes.end(), pc->GetBase(IE_CLASS)) != classes.end();
	}

}

class Bg5eRealDataTest : public testing::Test {
public:
	struct Session {
		std::unique_ptr<Server> server;
		std::string error;
		path_t root;
		std::vector<Valhalla::EventData> events; // everything published to seat 0, in order
		unsigned int ticks = 0;
		unsigned int backgroundOpened = 0; // the session's tick the background menu opened in (0: never)
		uint32_t backgroundTick = 0; // the game's tick of that event
	};

	static Session& The()
	{
		static Session session;
		return session;
	}

	static bool RunAlone()
	{
		const std::string filter = GTEST_FLAG_GET(filter);
		return filter.find("Bg5eRealData") != std::string::npos;
	}

	static void SetUpTestSuite()
	{
		const char* game = std::getenv("GEMRB_TEST_BG5E");
		const char* save = std::getenv("GEMRB_TEST_BG5E_SAVE");
		if (!game || !*game || !save || !*save || !RunAlone()) return;
		Session& s = The();
		if (!FileExists(PathJoin(path_t(game), "chitin.key")) || !FileExists(PathJoin(path_t(game), "override", "5erules.2da"))) {
			s.error = fmt::format("{} is not a BG2:EE folder with the mod's GemRB target installed (no override/5erules.2da)", game);
			return;
		}
		setlocale(LC_ALL, "C.utf8");
		s.root = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-bg5e-{}", getpid()));
		const path_t slot = PathJoin(s.root, "save", ExtractFileFromPath(path_t(save)));
		if (!MakeDirectories(PathJoin(s.root, "cache")) || !CopyFolder(path_t(save), slot)) {
			s.error = fmt::format("cannot copy the save {} to {}", save, slot);
			return;
		}
		InterfaceConfig settings = LoadFromCFG("../../tester.cfg");
		settings.Set("GameType", "bg2ee");
		settings.Set("GamePath", game);
		settings.Set("GameLanguagePath", "lang/en_US");
		settings.Set("CachePath", PathJoin(s.root, "cache"));
		settings.Set("SavePath", s.root);
		settings.Set("ValhallaLoadSave", "auto");
		settings.Set("ValhallaMasterScript", "auto");
		ToggleLogging(true);
		SetMainLogLevel(ERROR);
		bool loaded = false;
		if (!Server::StartEngine(std::move(settings), Determinism::DefaultSeed, &s.error, &loaded)) return;
		if (!loaded) {
			s.error = "no game was loaded from the save";
			return;
		}
		ServerConfig config;
		config.seats = 1;
		config.hostTicksPerSimTick = 1;
		config.demoParty = false;
		config.details = false;
		s.server = std::make_unique<Server>();
		if (!s.server->Start(config, &s.error)) {
			s.server.reset();
			return;
		}
		// play on until the background menu has been open a while (or MaxTicks)
		for (s.ticks = 1; s.ticks <= MaxTicks; ++s.ticks) {
			s.server->SimTick();
			for (const Valhalla::OutEvent& out : s.server->Events()) {
				if (out.seat != -1 && out.seat != 0) continue;
				Valhalla::EventData event;
				if (!Valhalla::DecodeEvent(out.bytes.data(), out.bytes.size(), event)) continue;
				if (event.type == EventType::DialogOpen && ResRef(event.resource) == ResRef("B5BACK") && !s.backgroundOpened) {
					s.backgroundOpened = s.ticks;
					s.backgroundTick = event.tick;
				}
				s.events.push_back(std::move(event));
			}
			if (s.backgroundOpened && s.ticks > s.backgroundOpened + 30) break;
		}
	}

	static void TearDownTestSuite()
	{
		Session& s = The();
		if (s.server) {
			s.server.reset();
			Server::StopEngine();
			PluginMgr::Get()->RunCleanup();
		}
		if (!s.root.empty()) RemoveTree(s.root);
	}

	void SetUp() override
	{
		if (!The().error.empty()) FAIL() << The().error;
		if (!The().server) {
			GTEST_SKIP() << "set GEMRB_TEST_BG5E to a BG2:EE folder with the bg5e mod installed for GemRB, GEMRB_TEST_BG5E_SAVE "
					"to a save slot folder, and run these tests on their own (--gtest_filter='Bg5eRealData*')";
		}
		game = The().server->GetGame();
		ASSERT_NE(game, nullptr);
		ASSERT_GE(game->GetPartySize(false), 1);
	}

protected:
	Game* game = nullptr;

	static const FifthEditionRules& Rules() { return FifthEditionRules::Active(); }
};

// component 5: 5erules.2da, 5eclass.2da and 5esavedc.2da from override, kept with the game
TEST_F(Bg5eRealDataTest, TheModsSwitchesAreOn)
{
	const FifthEditionRules& rules = Rules();
	EXPECT_EQ(&rules, &game->rules5e);
	EXPECT_TRUE(rules.saves);
	EXPECT_EQ(rules.conBonusMaxLevel, 20);
	EXPECT_TRUE(rules.noSpecialistSlot);
	EXPECT_TRUE(rules.noOppositionSchools);
	EXPECT_TRUE(rules.classBookTypes);
	EXPECT_TRUE(rules.preparedPriests);
	EXPECT_TRUE(rules.spontaneousScrolls);
	EXPECT_TRUE(rules.perClassLevels);
	EXPECT_TRUE(rules.multiclassTogether);
	EXPECT_TRUE(rules.dualClass5e);
	EXPECT_EQ(rules.multiclassXPPercent, 75);
	EXPECT_EQ(rules.characterLevelCap, 20);
	EXPECT_EQ(rules.multiclassTripleCap, 7);
	EXPECT_EQ(rules.advantageAttackState, 137);
	EXPECT_EQ(rules.disadvantageAttackState, 138);
	EXPECT_EQ(rules.advantageAgainstState, 139);
	EXPECT_EQ(rules.disadvantageAgainstState, 140);
	EXPECT_EQ(rules.advantageSaveState, AdvantageSave);
	EXPECT_EQ(rules.disadvantageSaveState, 142);
	const std::array<int, 10> dcs { 13, 13, 13, 15, 15, 17, 17, 18, 18, 19 };
	EXPECT_EQ(rules.fallbackSaveDC, dcs);
	EXPECT_EQ(rules.advantageSaveTypeState[2], AdvantageSaveDeath);
	EXPECT_EQ(rules.advantageSaveTypeState[0], AdvantageSaveSpell);
	EXPECT_EQ(rules.advantageSaveTypeState[3], AdvantageSaveWands);
	EXPECT_EQ(rules.advantageSaveTypeState[1], -1);
	// the combat rules (rules-spec 7a, 6) and the host options' defaults (7b), kept with the game
	EXPECT_TRUE(rules.conditionAdvantage);
	EXPECT_TRUE(rules.actionEconomy);
	EXPECT_TRUE(rules.offhandBonusAction);
	EXPECT_TRUE(rules.concentration);
	EXPECT_TRUE(rules.upcasting);
	EXPECT_TRUE(rules.oneSlottedSpell);
	EXPECT_TRUE(rules.opportunityAttacks);
	EXPECT_FALSE(rules.turnBased);
	EXPECT_EQ(rules.abilityScoreMethod, 0);
	EXPECT_EQ(rules.levelUpHPRolled, 0);
	EXPECT_EQ(game->options5e, rules.GetHostOptions());
	EXPECT_TRUE(Combat5e::Enabled());

	// the class rows: save proficiencies, spellcasting books, multiclassing prerequisites
	const FifthEditionRules::ClassRules* fighter = rules.GetClass(FIGHTER);
	const FifthEditionRules::ClassRules* mage = rules.GetClass(MAGE);
	const FifthEditionRules::ClassRules* cleric = rules.GetClass(CLERIC);
	ASSERT_NE(fighter, nullptr);
	ASSERT_NE(mage, nullptr);
	ASSERT_NE(cleric, nullptr);
	EXPECT_EQ(fighter->saveProficiencies, SavePoly | SaveDeath);
	EXPECT_EQ(mage->saveProficiencies, SaveWands | SaveSpell);
	EXPECT_EQ(cleric->saveProficiencies, SaveSpell | SaveWands);
	EXPECT_EQ(rules.BookType(MAGE, 1), 2); // spontaneous arcane
	EXPECT_EQ(rules.BookType(CLERIC, 1), 3); // spontaneous priest
	EXPECT_EQ(rules.BookType(FIGHTER, 0), 0); // no book: the clskills.2da value stays
	ASSERT_EQ(mage->prerequisites.size(), 1u);
	ASSERT_EQ(mage->prerequisites[0].size(), 1u);
	EXPECT_EQ(mage->prerequisites[0][0].score, 13);
	EXPECT_EQ(fighter->prerequisites.size(), 2u); // STR13|DEX13
}

// component 5's 5espells.2da: the spells' 5e rules, on the game's own spells and the mod's cantrips
TEST_F(Bg5eRealDataTest, TheSpellsHaveTheirCombatRules)
{
	using SpellRules = FifthEditionRules::SpellRules;
	const FifthEditionRules& rules = Rules();
	auto level = [](const char* resref) {
		const Spell* spl = gamedata->GetSpell(ResRef(resref), true);
		if (!spl) return -1;
		int found = int(spl->SpellLevel);
		gamedata->FreeSpell(spl, ResRef(resref), false);
		return found;
	};
	// Shield: a reaction to a hit, +5 AC; a slotted spell, so a party member asks first
	const SpellRules* shield = rules.GetSpell(ResRef("SPWI114"));
	ASSERT_NE(shield, nullptr);
	EXPECT_EQ(shield->action, SpellRules::Action::Reaction);
	EXPECT_EQ(shield->trigger, SpellRules::Trigger::Hit);
	EXPECT_EQ(shield->reactionAC, 5);
	EXPECT_EQ(level("SPWI114"), 1);
	EXPECT_TRUE(Combat5e::IsSlotted(ResRef("SPWI114")));
	Actor* protagonist = game->FindPC(1);
	ASSERT_NE(protagonist, nullptr);
	EXPECT_EQ(Combat5e::GetSetting(*protagonist, ResRef("SPWI114")), ActorCombat5e::Setting::Ask);
	EXPECT_EQ(Combat5e::GetSetting(*protagonist, Combat5e::OpportunityAttack), ActorCombat5e::Setting::Always);
	// bonus actions, concentration, upcasting
	EXPECT_TRUE(Combat5e::IsBonusActionSpell(ResRef("SPPR109"))); // Sanctuary
	EXPECT_TRUE(rules.GetSpell(ResRef("SPPR101"))->concentration); // Bless
	EXPECT_TRUE(rules.GetSpell(ResRef("SPWI305"))->concentration); // Haste
	EXPECT_EQ(rules.GetSpell(ResRef("SPWI304"))->upcastDice, 1); // Fireball +1d6
	EXPECT_EQ(rules.GetSpell(ResRef("SPWI304"))->upcastSides, 6);
	EXPECT_EQ(rules.GetSpell(ResRef("SPWI112"))->upcastRepeat, 1); // Magic Missile
	EXPECT_EQ(level("SPWI304"), 3);
	// the attack cantrips roll to hit, without the Enhanced Editions' stand-in save
	for (const char* cantrip : { "B5CFBOL", "B5CPFLM" }) {
		const SpellRules* attack = rules.GetSpell(ResRef(cantrip));
		ASSERT_NE(attack, nullptr) << cantrip;
		EXPECT_EQ(attack->attack, SpellRules::Attack::Ranged) << cantrip;
		EXPECT_FALSE(Combat5e::IsSlotted(ResRef(cantrip))) << cantrip << " is innate";
		const Spell* spl = gamedata->GetSpell(ResRef(cantrip), true);
		ASSERT_NE(spl, nullptr) << cantrip;
		ASSERT_FALSE(spl->ext_headers.empty());
		for (const Effect& fx : spl->ext_headers[0].features) EXPECT_EQ(fx.SavingThrowType, 0u) << cantrip;
		gamedata->FreeSpell(spl, ResRef(cantrip), false);
	}
	EXPECT_EQ(rules.GetSpell(ResRef("B5CSFLM")), nullptr) << "Sacred Flame keeps its save";
}

// the combat rules on the save's party: tokens, a spell attack, concentration, the host options' command
TEST_F(Bg5eRealDataTest, CombatRulesOnTheParty)
{
	Actor* protagonist = game->FindPC(1);
	ASSERT_NE(protagonist, nullptr);
	EXPECT_TRUE(Combat5e::HasBonusAction(*protagonist));
	EXPECT_TRUE(Combat5e::HasReaction(*protagonist));
	// the party's caster: spell attack bonus = proficiency + casting modifier, DC = 8 + the same
	for (int slot = 0; slot < game->GetPartySize(false); ++slot) {
		const Actor* pc = game->GetPC(slot, false);
		const ieDword ability = Rules().CastingAbility(*pc);
		if (!ability) continue;
		const int bonus = FifthEditionRules::ProficiencyBonus(Rules().ProficiencyLevel(*pc)) +
			FifthEditionRules::AbilityModifier(int(pc->GetStat(ability)));
		EXPECT_EQ(Rules().SpellAttackBonus(*pc, 1), bonus) << "slot " << slot;
		Effect fx;
		fx.CasterID = pc->GetGlobalID();
		fx.SpellLevel = 1;
		EXPECT_EQ(Rules().SaveDC(pc, &fx), 8 + bonus) << "slot " << slot;
	}
	// Fire Bolt's attack roll against another party member's real AC: hits, misses and criticals
	if (game->GetPartySize(false) >= 2) {
		Actor* target = game->GetPC(1, false);
		ASSERT_EQ(target->GetCurrentArea(), protagonist->GetCurrentArea());
		static EffectRef damageRef = { "Damage", -1 };
		int hits = 0, misses = 0;
		for (int i = 0; i < 100; ++i) {
			Projectile projectile;
			std::unique_ptr<Effect> fx = EffectQueue::CreateEffect(damageRef, 0, 0, FX_DURATION_INSTANT_PERMANENT);
			ASSERT_NE(fx, nullptr);
			fx->DiceThrown = 1;
			fx->DiceSides = 10;
			projectile.GetEffects().AddEffect(std::move(fx));
			if (Combat5e::ModifySpellProjectile(*protagonist, ResRef("B5CFBOL"), projectile, target->GetGlobalID())) {
				++hits;
				EXPECT_EQ(projectile.GetEffects().GetEffectsCount(), 1u);
			} else {
				++misses;
				EXPECT_EQ(projectile.GetEffects().GetEffectsCount(), 0u);
			}
		}
		EXPECT_GT(hits, 0);
		EXPECT_GT(misses, 0);
	}

	// the game's options can be changed by the host only, and are hashed
	const FifthEditionRules::HostOptions before = game->options5e;
	Command option(CommandVerb::GameOption5e);
	option.text = "OPPORTUNITY_ATTACKS";
	option.ints[0] = 0;
	option.seat = game->GetCommandQueue().hostSeat;
	EXPECT_TRUE(ApplyCommand(*game, option));
	EXPECT_FALSE(Rules().opportunityAttacks);
	option.ints[0] = 1;
	EXPECT_TRUE(ApplyCommand(*game, option));
	EXPECT_EQ(game->options5e, before);
}

// component 0 (and 5's splstate.ids entries): the 5e tables replace the game's
TEST_F(Bg5eRealDataTest, TheModsTablesReplaceTheGames)
{
	// HPWAR: 10 at level 1, then a fixed 6 per level (die / 2 + 1), as N d1
	AutoTable hp = gamedata->LoadTable("hpwar");
	ASSERT_TRUE(hp);
	EXPECT_EQ(hp->QueryFieldSigned<int>("1", "SIDES"), 1);
	EXPECT_EQ(hp->QueryFieldSigned<int>("1", "ROLLS"), 10);
	EXPECT_EQ(hp->QueryFieldSigned<int>("2", "ROLLS"), 6);
	EXPECT_EQ(hp->QueryFieldSigned<int>("2", "MODIFIER"), 0);
	// THAC0: 20 - proficiency (+2 at levels 1-4, +3 at 5-8), the same for every class
	AutoTable thac0 = gamedata->LoadTable("thac0");
	ASSERT_TRUE(thac0);
	EXPECT_EQ(thac0->QueryFieldSigned<int>("FIGHTER", "1"), 18);
	EXPECT_EQ(thac0->QueryFieldSigned<int>("MAGE", "1"), 18);
	EXPECT_EQ(thac0->QueryFieldSigned<int>("FIGHTER", "5"), 17);
	// XPLEVEL: the mod's character level thresholds (rules-spec 1.2), the same row for every class
	const std::vector<int> clericXP = FifthEditionRules::LoadXPTable("CLERIC");
	ASSERT_FALSE(clericXP.empty());
	EXPECT_EQ(Rules().CharacterLevelXP(clericXP, 2), 1500);
	EXPECT_EQ(Rules().CharacterLevelXP(clericXP, 5), 18000);
	EXPECT_EQ(FifthEditionRules::LoadXPTable("MAGE"), clericXP);
	EXPECT_EQ(FifthEditionRules::LoadXPTable("FIGHTER"), clericXP);
	// the spell states the mod appends
	int splstate = core->LoadSymbol("splstate");
	ASSERT_GE(splstate, 0);
	auto ids = core->GetSymbol(splstate);
	ASSERT_TRUE(ids);
	EXPECT_EQ(ids->GetValue("B5_ADV_SAVE"), AdvantageSave);
	EXPECT_EQ(ids->GetValue("B5_ADV_SAVE_DEATH"), AdvantageSaveDeath);
	EXPECT_EQ(ids->GetValue("B5_ADV_SAVE_WANDS"), AdvantageSaveWands);
	EXPECT_EQ(ids->GetValue("B5_CANTRIPS_ARCANE"), CantripsArcane);
	EXPECT_EQ(ids->GetValue("B5_BACKGROUND_DONE"), 127);
}

// SAVES 1: d20 + ability modifier + proficiency against the DC, not the 2e save tables
TEST_F(Bg5eRealDataTest, SavesAreNative5e)
{
	const FifthEditionRules& rules = Rules();
	for (int slot = 0; slot < game->GetPartySize(false); ++slot) {
		Actor* pc = game->GetPC(slot, false);
		ASSERT_NE(pc, nullptr);
		// a casterless spell level 1 effect: 5esavedc.2da's 13
		Effect fx;
		fx.SpellLevel = 1;
		ASSERT_EQ(rules.SaveDC(nullptr, &fx), 13);
		for (ieDword type : { 0u, 2u }) { // spell (WIS), death (CON)
			pc->GetSavingThrow(type, 0, &fx); // marks the dice used
			pc->RollSaves();
			const auto& dice = pc->GetLastSave();
			int roll = dice.savingThrow[type];
			if (rules.SaveAdvantage(*pc, type) > 0) roll = std::max<int>(roll, dice.secondThrow[type]);
			if (rules.SaveAdvantage(*pc, type) < 0) roll = std::min<int>(roll, dice.secondThrow[type]);
			const int bonus = 13 - (roll + rules.SaveModifier(*pc, type) + int(pc->GetStat(IE_LUCK)));
			EXPECT_TRUE(pc->GetSavingThrow(type, bonus, &fx)) << "slot " << slot << " save " << type << " roll " << roll;
			EXPECT_FALSE(pc->GetSavingThrow(type, bonus - 1, &fx)) << "slot " << slot << " save " << type << " roll " << roll;
		}
		// proficiency comes from the class row of 5eclass.2da: the cleric's spell save, the mage/thief's (wands, spell)
		const FifthEditionRules::ClassRules* cls = rules.GetClass(rules.SaveClass(*pc));
		ASSERT_NE(cls, nullptr) << "slot " << slot;
		const int wisdom = FifthEditionRules::AbilityModifier(int(pc->GetStat(IE_WIS)));
		const int effects = int(pc->GetBase(IE_SAVEVSSPELL)) - int(pc->GetStat(IE_SAVEVSSPELL));
		const int proficiency = (cls->saveProficiencies & SaveSpell) ? FifthEditionRules::ProficiencyBonus(rules.ProficiencyLevel(*pc)) : 0;
		EXPECT_EQ(rules.SaveModifier(*pc, 0), wisdom + proficiency + effects) << "slot " << slot;
		// dwarves (poison: death), gnomes (INT/WIS/CHA: spell, wands) and halflings (fear: spell) have the mod's
		// per-save racial advantage (component 10's racial.baf), and no longer advantage on every save
		const ieDword race = pc->GetBase(IE_RACE);
		EXPECT_FALSE(pc->HasSpellState(AdvantageSave)) << "slot " << slot;
		EXPECT_EQ(pc->HasSpellState(AdvantageSaveDeath), race == DWARF) << "slot " << slot;
		EXPECT_EQ(pc->HasSpellState(AdvantageSaveSpell), race == GNOME || race == HALFLING) << "slot " << slot;
		EXPECT_EQ(pc->HasSpellState(AdvantageSaveWands), race == GNOME) << "slot " << slot;
		EXPECT_EQ(rules.SaveAdvantage(*pc, 2) > 0, race == DWARF) << "slot " << slot << ": death";
		EXPECT_EQ(rules.SaveAdvantage(*pc, 1) > 0, false) << "slot " << slot << ": breath";
	}
}

// CLASS_BOOKTYPES: a cleric casts spontaneously, any prepared spell from any slot of its level
TEST_F(Bg5eRealDataTest, ClericsCastSpontaneously)
{
	Actor* cleric = nullptr;
	for (int slot = 0; slot < game->GetPartySize(false) && !cleric; ++slot) {
		Actor* pc = game->GetPC(slot, false);
		if (pc->GetBase(IE_CLASS) == CLERIC) cleric = pc;
	}
	if (!cleric) GTEST_SKIP() << "no single-classed cleric in the save's party";
	Spellbook& book = cleric->spellbook;
	book.ChargeAllSpells(); // a rest: a spontaneous book memorises every known spell once per slot
	ASSERT_GE(book.GetKnownSpellsCount(IE_SPELL_TYPE_PRIEST, 0), 2u);
	const ResRef first = book.GetKnownSpell(IE_SPELL_TYPE_PRIEST, 0, 0)->SpellResRef;
	const ResRef second = book.GetKnownSpell(IE_SPELL_TYPE_PRIEST, 0, 1)->SpellResRef;
	const int slots = book.CountSpells(second, IE_SPELL_TYPE_PRIEST, 0);
	ASSERT_GE(slots, 1);
	ASSERT_TRUE(book.HaveSpell(first, HS_DEPLETE));
	// casting the first used a slot the second shares (memorised casting: the second's copies stay)
	EXPECT_EQ(book.CountSpells(second, IE_SPELL_TYPE_PRIEST, 0), slots - 1);
}

// PER_CLASS_LEVELS and MULTICLASS_TOGETHER on the save's party
TEST_F(Bg5eRealDataTest, ClassLevelsFollowThe5eMulticlassRules)
{
	const FifthEditionRules& rules = Rules();
	for (int slot = 0; slot < game->GetPartySize(false); ++slot) {
		const Actor* pc = game->GetPC(slot, false);
		const ieDword cls = pc->GetBase(IE_CLASS);
		const auto score = [pc](ieDword stat) { return int(pc->GetStat(stat)); };
		if (pc->IsMultiClassed()) {
			// levels together: the character level is the sum of the class levels
			EXPECT_EQ(rules.CharacterLevel(*pc), int(pc->GetBase(IE_LEVEL) + pc->GetBase(IE_LEVEL2) + pc->GetBase(IE_LEVEL3))) << "slot " << slot;
			continue;
		}
		if (!FifthEditionRules::IsPerClassClass(cls) || pc->IsDualClassed()) continue;
		// a single class may take a level in a new class when both classes' PREREQ are met
		ClassLevels5e levels = pc->classLevels5e;
		if (levels.Empty()) levels.Set(cls, int(pc->GetBase(IE_LEVEL)));
		const std::vector<int> xp = FifthEditionRules::LoadXPTable("FIGHTER");
		const ieDword newClass = cls == MAGE ? FIGHTER : MAGE;
		const bool meets = rules.MeetsPrerequisites(newClass, score) && rules.MeetsPrerequisites(cls, score);
		const int enough = rules.CharacterLevelXP(xp, levels.Total() + 1);
		EXPECT_EQ(rules.CheckClassLevelUp(levels, newClass, score, enough, xp),
			  meets ? FifthEditionRules::ClassLevelUp::Ok : FifthEditionRules::ClassLevelUp::Prerequisites)
			<< "slot " << slot;
		EXPECT_EQ(rules.CheckClassLevelUp(levels, cls, score, enough - 1, xp), FifthEditionRules::ClassLevelUp::NotEnoughXP) << "slot " << slot;
		EXPECT_EQ(rules.CheckClassLevelUp(levels, FIGHTER_MAGE, score, enough, xp), FifthEditionRules::ClassLevelUp::NotAClass);
	}
}

// components 20 and 70: the global script gives the protagonist Short Rest and every caster its cantrips
TEST_F(Bg5eRealDataTest, TheGlobalScriptGrantsShortRestAndCantrips)
{
	EXPECT_EQ(game->GetGlobal("B5SRGIV", 0), 1u);
	Actor* protagonist = game->FindPC(1);
	ASSERT_NE(protagonist, nullptr);
	EXPECT_TRUE(protagonist->spellbook.KnowSpell(ResRef("B5SREST")));
	EXPECT_EQ(protagonist->spellbook.CountSpells(ResRef("B5SREST"), IE_SPELL_TYPE_INNATE, 0), 2);

	int casters = 0;
	for (int slot = 0; slot < game->GetPartySize(false); ++slot) {
		const Actor* pc = game->GetPC(slot, false);
		// cantrips.baf's classes (CLASS.IDS): mage, sorcerer and the multiclasses with mage; cleric and its multiclasses
		const bool arcane = IsClass(pc, { 1, 19, 7, 10, 13, 14, 17 });
		const bool divine = IsClass(pc, { 3, 8, 14, 15, 17, 18 });
		EXPECT_EQ(pc->HasSpellState(CantripsArcane), arcane) << "slot " << slot;
		EXPECT_EQ(pc->HasSpellState(CantripsDivine), divine) << "slot " << slot;
		if (arcane) {
			EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5CFBOL"))) << "slot " << slot << ": Fire Bolt";
			EXPECT_EQ(pc->spellbook.CountSpells(ResRef("B5CFBOL"), IE_SPELL_TYPE_INNATE, 0), 10);
		}
		if (divine) {
			EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5CSFLM"))) << "slot " << slot << ": Sacred Flame";
		}
		casters += arcane || divine;
	}
	EXPECT_GE(casters, 1) << "no caster in the save's party: nothing checked";
}

// component 50: the Choose Background menu opens over the protagonist once the session runs
TEST_F(Bg5eRealDataTest, TheBackgroundMenuOpens)
{
	const Bg5eRealDataTest::Session& s = The();
	ASSERT_NE(s.backgroundOpened, 0u) << "no B5BACK dialogue in " << s.ticks << " ticks";
	// 18 game seconds (choices.baf's B5DLGW timer) after the start, give or take the script's rounds
	EXPECT_GE(s.backgroundOpened, 18u * 15u);
	EXPECT_LE(s.backgroundOpened, 18u * 15u + 60u);
	EXPECT_EQ(game->GetGlobal("B5DLG", 0), 1u);
	const Valhalla::EventData* state = nullptr;
	for (const Valhalla::EventData& event : s.events) {
		if (event.type == EventType::DialogState && event.tick >= s.backgroundTick && !state) state = &event;
	}
	ASSERT_NE(state, nullptr) << "the menu has no state";
	EXPECT_FALSE(state->text.empty());
	EXPECT_GE(state->choices.size(), 2u) << "a menu of backgrounds";
}

// component 90: the Warlock, Monk and Sorcerer features' tables
TEST_F(Bg5eRealDataTest, TheClassFeatureTablesLoad)
{
	AutoTable kitlist = gamedata->LoadTable("kitlist", true);
	ASSERT_TRUE(kitlist);
	TableMgr::index_t warlockRow = TableMgr::npos;
	for (TableMgr::index_t row = 0; row < kitlist->GetRowCount(); ++row) {
		if (kitlist->QueryField(row, kitlist->GetColumnIndex("ROWNAME")) == "B5WARLCK") warlockRow = row;
	}
	ASSERT_TRUE(warlockRow != TableMgr::npos) << "ADD_KIT added the Warlock to kitlist.2da";
	const auto* warlock = Rules().GetKit(ieDword(warlockRow));
	ASSERT_NE(warlock, nullptr);
	EXPECT_TRUE(warlock->pact);
	EXPECT_EQ(warlock->slotTable, "MXSPLWLK");
	EXPECT_EQ(warlock->knownTable, "SPLWLKKN");
	EXPECT_TRUE(warlock->onKill.IsEmpty()) << "Dark One's Blessing is the Fiend patron's (5echoice.2da)";
	// the choices made at level up (5epicks.2da, 5echoice.2da)
	const auto* invocations = Rules().GetChoiceGroup("INVOCATION");
	ASSERT_NE(invocations, nullptr);
	EXPECT_EQ(invocations->classID, 19u);
	EXPECT_EQ(invocations->kit, "B5WARLCK");
	ASSERT_EQ(invocations->picks.size(), 20u);
	EXPECT_EQ(invocations->picks[0], 1);
	EXPECT_EQ(invocations->picks[1], 3);
	EXPECT_EQ(invocations->picks[4], 5);
	const auto* metamagic = Rules().GetChoiceGroup("METAMAGIC");
	ASSERT_NE(metamagic, nullptr);
	EXPECT_EQ(metamagic->kit, "!B5WARLCK");
	EXPECT_EQ(metamagic->picks[0], 0);
	EXPECT_EQ(metamagic->picks[1], 2);
	EXPECT_EQ(metamagic->picks[9], 4);
	EXPECT_EQ(metamagic->picks[16], 6);
	ASSERT_NE(Rules().GetChoiceGroup("PATRON"), nullptr);
	const auto* fiend = Rules().GetChoice(ResRef("B5WPFND"));
	ASSERT_NE(fiend, nullptr);
	EXPECT_EQ(fiend->onKill, ResRef("B5WFDOB"));
	EXPECT_EQ(fiend->level, 3);
	EXPECT_FALSE(fiend->innate);
	ASSERT_NE(Rules().GetChoice(ResRef("B5SMQK")), nullptr);
	EXPECT_TRUE(Rules().GetChoice(ResRef("B5SMQK"))->innate);
	EXPECT_EQ(Rules().GetChoice(ResRef("B5WIAGO"))->level, 2);
	EXPECT_EQ(Rules().KitKnownTable("mxsplwlk"), "SPLWLKKN");
	ASSERT_EQ(Rules().pools.size(), 2u);
	EXPECT_EQ(Rules().pools[0].name, ResRef("FOCUS"));
	EXPECT_EQ(Rules().pools[0].classID, 20u);
	EXPECT_TRUE(Rules().pools[0].shortRest);
	EXPECT_EQ(Rules().pools[1].kit, "!B5WARLCK");
	ASSERT_NE(Rules().GetClass(20), nullptr);
	EXPECT_EQ(Rules().GetClass(20)->unarmoredStat, ieDword(IE_WIS));
	EXPECT_EQ(Rules().GetClass(20)->martialArtsLevel, 1);
	EXPECT_EQ(Rules().GetClass(20)->deflectLevel, 3);

	const auto* blast = Rules().GetSpell(ResRef("B5WEBLS"));
	ASSERT_NE(blast, nullptr);
	EXPECT_EQ(blast->beamLevels, (std::vector<int> { 5, 11, 17 }));
	EXPECT_EQ(blast->addModState, 146);
	EXPECT_EQ(blast->pushState, 147);
	EXPECT_TRUE(blast->atWill);
	const auto* hex = Rules().GetSpell(ResRef("B5WHEX"));
	ASSERT_NE(hex, nullptr);
	EXPECT_EQ(hex->markDice, 1);
	EXPECT_EQ(hex->markSides, 6);
	EXPECT_EQ(hex->costSlot, 1);
	EXPECT_TRUE(hex->concentration);
	EXPECT_EQ(hex->action, FifthEditionRules::SpellRules::Action::Bonus);
	EXPECT_EQ(Rules().GetSpell(ResRef("B5MFLUR"))->costPool, ResRef("FOCUS"));
	EXPECT_EQ(Rules().GetSpell(ResRef("B5SFC2"))->cost, 3);
	EXPECT_EQ(Rules().GetSpell(ResRef("B5SFC2"))->gainSlot, 2);
	EXPECT_EQ(Rules().GetSpell(ResRef("B5SMQK"))->metamagic, FifthEditionRules::Quickened);
	EXPECT_TRUE(Rules().GetSpell(ResRef("B5SRDON"))->shortRest);
	EXPECT_EQ(Rules().spellDCBonusState, 151);
	EXPECT_EQ(Rules().spellAdvantageState, 150);
	// MONKFIST.2DA: the Martial Arts die
	EXPECT_EQ(gamedata->GetFist(20, 5), ResRef("MFIST2"));
	const Item* fist = gamedata->GetItem(ResRef("MFIST2"), true);
	ASSERT_NE(fist, nullptr);
	EXPECT_EQ(fist->extHeaders[0].DiceSides, 8);
	gamedata->FreeItem(fist, ResRef("MFIST2"), false);
}

namespace {
	// a party member made something else for a test, and put back
	struct Disguise {
		Actor* actor;
		ieDword cls, kit, level, wis;
		ActorCombat5e combat;
		explicit Disguise(Actor* a)
			: actor(a), cls(a->GetBase(IE_CLASS)), kit(a->GetBase(IE_KIT)), level(a->GetBase(IE_LEVEL)), wis(a->GetBase(IE_WIS)), combat(a->combat5e)
		{
		}
		~Disguise()
		{
			actor->SetBase(IE_CLASS, cls);
			actor->SetBase(IE_KIT, kit);
			actor->SetBase(IE_LEVEL, level);
			actor->SetBase(IE_WIS, wis);
			actor->combat5e = combat;
			actor->RefreshEffects();
		}
	};

	ieDword KitValue(const char* rowName)
	{
		AutoTable kitlist = gamedata->LoadTable("kitlist", true);
		for (TableMgr::index_t row = 0; row < kitlist->GetRowCount(); ++row) {
			if (kitlist->QueryField(row, kitlist->GetColumnIndex("ROWNAME")) == rowName) {
				return ieDword(strtoul(kitlist->QueryField(row, kitlist->GetColumnIndex("KITIDS")).c_str(), nullptr, 0));
			}
		}
		return 0;
	}
}

TEST_F(Bg5eRealDataTest, WarlockFeatures)
{
	ASSERT_GE(game->GetPartySize(false), 2) << "needs a target";
	Actor* pc = game->GetPC(0, false);
	Actor* target = game->GetPC(1, false);
	const Disguise disguise(pc);
	const ieDword kit = KitValue("B5WARLCK");
	ASSERT_NE(kit, 0u);
	pc->SetBase(IE_CLASS, 19);
	pc->SetBase(IE_KIT, kit);
	pc->SetBase(IE_LEVEL, 11);
	EXPECT_TRUE(Features5e::IsPact(*pc));
	EXPECT_EQ(Features5e::PoolMax(*pc, ResRef("SORCERY")), 0) << "warlocks have no Sorcery Points";

	// Eldritch Blast: three beams at 11, each with its own attack roll; Agonizing Blast adds CHA to each
	const int cha = FifthEditionRules::AbilityModifier(int(pc->GetStat(IE_CHR)));
	pc->SetSpellState(146);
	static EffectRef damageRef = { "Damage", -1 };
	size_t most = 0;
	for (int i = 0; i < 100; ++i) {
		Projectile projectile;
		std::unique_ptr<Effect> fx = EffectQueue::CreateEffect(damageRef, 0, 0, FX_DURATION_INSTANT_PERMANENT);
		fx->DiceThrown = 1;
		fx->DiceSides = 10;
		projectile.GetEffects().AddEffect(std::move(fx));
		if (!Combat5e::ModifySpellProjectile(*pc, ResRef("B5WEBLS"), projectile, target->GetGlobalID())) continue;
		auto it = projectile.GetEffects().GetFirstEffect();
		while (const Effect* beam = projectile.GetEffects().GetNextEffect(it)) {
			EXPECT_EQ(int(beam->Parameter1), std::max(0, cha)) << "Agonizing Blast";
		}
		most = std::max(most, projectile.GetEffects().GetEffectsCount());
	}
	EXPECT_EQ(most, 3u);

	// Hex: the real spell marks the target, the warlock's hits deal 1d6 more
	EXPECT_EQ(Features5e::MarkDamage(*pc, *target), 0);
	core->ApplySpell(ResRef("B5WHEX"), target, pc, 1);
	const int extra = Features5e::MarkDamage(*pc, *target);
	EXPECT_GE(extra, 1);
	EXPECT_LE(extra, 6);
	target->fxqueue.RemoveAllEffects(ResRef("B5WHEX"));
	EXPECT_EQ(Features5e::MarkDamage(*pc, *target), 0);
}

TEST_F(Bg5eRealDataTest, MonkFeatures)
{
	Actor* pc = game->GetPC(0, false);
	const Disguise disguise(pc);
	pc->SetBase(IE_CLASS, 20);
	pc->SetBase(IE_KIT, 0x4000);
	pc->SetBase(IE_LEVEL, 5);
	pc->SetBase(IE_WIS, 16);
	ASSERT_EQ(Features5e::ClassLevel(*pc, 20), 5);
	EXPECT_EQ(Features5e::PoolMax(*pc, ResRef("FOCUS")), 5);
	EXPECT_TRUE(Features5e::CanPay(*pc, ResRef("B5MFLUR")));
	Features5e::SpellReleased(*pc, ResRef("B5MFLUR"));
	EXPECT_EQ(Features5e::PoolLeft(*pc, ResRef("FOCUS")), 4);
	Features5e::SpellReleased(*pc, ResRef("B5MSTEP"));
	EXPECT_TRUE(Combat5e::Disengaged(*pc)) << "Step of the Wind disengages";
	// the short rest's marker spell refills Focus
	core->ApplySpell(ResRef("B5SRDON"), pc, pc, 1);
	EXPECT_EQ(Features5e::PoolLeft(*pc, ResRef("FOCUS")), 5);
	// Unarmored Defense: WIS 16 (+3) without body armour
	const CREItem* armour = pc->inventory.GetSlotItem(ieDword(Inventory::GetArmorSlot()));
	if (!armour) {
		EXPECT_EQ(Features5e::UnarmoredBonus(*pc), 3);
	}
	// the global script gave the party's monks their abilities
	for (int slot = 0; slot < game->GetPartySize(false); ++slot) {
		const Actor* member = game->GetPC(slot, false);
		if (member == pc || member->GetBase(IE_CLASS) != 20) continue;
		EXPECT_TRUE(member->spellbook.KnowSpell(ResRef("B5MFLUR"))) << "slot " << slot;
	}
}

TEST_F(Bg5eRealDataTest, SorcererFeatures)
{
	Actor* pc = game->GetPC(0, false);
	const Disguise disguise(pc);
	pc->SetBase(IE_CLASS, 19);
	pc->SetBase(IE_KIT, 0x4000);
	pc->SetBase(IE_LEVEL, 5);
	EXPECT_FALSE(Features5e::IsPact(*pc));
	EXPECT_EQ(Features5e::PoolMax(*pc, ResRef("SORCERY")), 5);
	EXPECT_TRUE(Features5e::CanPay(*pc, ResRef("B5SMQK")));
	Features5e::SpellReleased(*pc, ResRef("B5SMQK"));
	EXPECT_EQ(pc->combat5e.metamagic, FifthEditionRules::Quickened);
	EXPECT_EQ(Features5e::PoolLeft(*pc, ResRef("SORCERY")), 3);
	EXPECT_TRUE(Features5e::Quickened(*pc, ResRef("SPWI112"))) << "the next slotted spell is a bonus action";
	EXPECT_FALSE(Features5e::CanPay(*pc, ResRef("B5SMTW"))) << "one metamagic per spell";
	// a long rest refills Sorcery Points
	pc->Rest(8);
	EXPECT_EQ(Features5e::PoolLeft(*pc, ResRef("SORCERY")), 5);
	EXPECT_EQ(pc->combat5e.metamagic, 0);
	// Innate Sorcery: one higher DC while it lasts
	Effect fx;
	fx.CasterID = pc->GetGlobalID();
	fx.SpellLevel = 1;
	const int dc = Rules().SaveDC(pc, &fx);
	pc->SetSpellState(151);
	EXPECT_EQ(Rules().SaveDC(pc, &fx), dc + 1);
	// the global script gave the party's sorcerers their abilities
	for (int slot = 0; slot < game->GetPartySize(false); ++slot) {
		const Actor* member = game->GetPC(slot, false);
		if (member == pc || member->GetBase(IE_CLASS) != 19) continue;
		EXPECT_TRUE(member->spellbook.KnowSpell(ResRef("B5SINNS"))) << "slot " << slot;
	}
}

// the level-up screen's choices: a warlock's invocations and patron, a sorcerer's metamagic, as seat commands
TEST_F(Bg5eRealDataTest, FeatureChoicesAtLevelUp)
{
	Actor* pc = game->GetPC(0, false);
	const Disguise disguise(pc);
	auto choices = [pc]() {
		std::map<std::string, Features5e::FeatureChoice> byGroup;
		for (auto& choice : Features5e::FeatureChoices(*pc)) byGroup[choice.group] = choice;
		return byGroup;
	};
	auto had = [pc](const char* option) { return Features5e::HasFeature(*pc, *Rules().GetChoice(ResRef(option))); };
	Command choose(CommandVerb::ChooseFeature5e);
	choose.actors.push_back(pc->GetGlobalID());
	choose.seat = uint8_t(game->GetCommandQueue().hostSeat + 1); // a peer's seat: checked as the server does
	std::string reason;

	// a level 3 warlock: three invocations (Armor of Shadows needs level 1, the others 2) and a patron
	pc->SetBase(IE_CLASS, 19);
	pc->SetBase(IE_KIT, KitValue("B5WARLCK"));
	pc->SetBase(IE_LEVEL, 3);
	ASSERT_FALSE(had("B5WPARC"));
	auto warlock = choices();
	ASSERT_EQ(warlock.count("PATRON"), 1u);
	EXPECT_EQ(warlock["PATRON"].pending, 1);
	EXPECT_EQ(warlock["PATRON"].options, (std::vector<ResRef> { ResRef("B5WPARC"), ResRef("B5WPFND") }));
	ASSERT_EQ(warlock.count("INVOCATION"), 1u);
	EXPECT_EQ(warlock.count("METAMAGIC"), 0u) << "warlocks have no metamagic";
	choose.text = "B5SMQK";
	EXPECT_FALSE(CheckPeerCommand(*game, choose, &reason)) << "not a warlock's";
	choose.text = "B5WPARC";
	ASSERT_TRUE(CheckPeerCommand(*game, choose, &reason)) << reason;
	EXPECT_TRUE(ApplyCommand(*game, choose));
	EXPECT_TRUE(had("B5WPARC"));
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5WASTF"))) << "Steps of the Fey";
	EXPECT_EQ(choices().count("PATRON"), 0u);
	choose.text = "B5WPFND";
	EXPECT_FALSE(ApplyCommand(*game, choose)) << "one patron";
	EXPECT_FALSE(had("B5WPFND"));
	pc->fxqueue.RemoveAllEffects(ResRef("B5WPARC"));
	pc->spellbook.RemoveSpell(ResRef("B5WASTF"));

	// a level 2 sorcerer: two metamagic options, learnt as innate abilities
	pc->SetBase(IE_KIT, 0x4000);
	pc->SetBase(IE_LEVEL, 1);
	EXPECT_EQ(choices().count("METAMAGIC"), 0u) << "none at level 1";
	pc->SetBase(IE_LEVEL, 2);
	int known = 0;
	for (const char* option : { "B5SMQK", "B5SMTW", "B5SMEM", "B5SMCA" }) known += had(option) ? 1 : 0;
	if (known == 0) {
		ASSERT_EQ(choices()["METAMAGIC"].pending, 2);
		choose.text = "B5SMTW";
		EXPECT_TRUE(ApplyCommand(*game, choose));
		EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5SMTW")));
		EXPECT_EQ(choices()["METAMAGIC"].pending, 1);
		pc->spellbook.RemoveSpell(ResRef("B5SMTW"));
	} else {
		EXPECT_EQ(choices().count("METAMAGIC"), known >= 2 ? 0u : 1u) << "the save's sorcerer had the old grant";
	}
}

// the EEs' damage flags (special: 0x100 save for half) are no dice per caster level: a level 10 Fireball is 10d6
TEST_F(Bg5eRealDataTest, DamageFlagsAddNoCasterLevelDice)
{
	Actor* pc = game->GetPC(0, false);
	Actor* target = game->GetPC(1, false);
	ASSERT_NE(target, nullptr);
	Spell* spl = const_cast<Spell*>(gamedata->GetSpell(ResRef("SPWI304")));
	ASSERT_NE(spl, nullptr);
	const ieDword hp = target->GetBase(IE_HITPOINTS);
	const ieDword maxHP = target->GetBase(IE_MAXHITPOINTS);
	const ieDword resist = target->GetBase(IE_RESISTFIRE);
	int most = 0;
	int dice = 0;
	for (int i = 0; i < 300; ++i) {
		EffectQueue block = spl->GetEffectBlock(pc, target->Pos, spl->GetHeaderIndexFromLevel(10), 10);
		auto it = block.GetFirstEffect();
		while (const Effect* damage = block.GetNextEffect(it)) {
			if (damage->Opcode != 12) continue;
			auto fx = std::make_unique<Effect>(*damage);
			fx->CasterLevel = 10;
			fx->SavingThrowType = 0;
			dice = int(fx->DiceThrown);
			EXPECT_EQ(fx->IsVariable & 0x100, 0x100) << "save for half";
			target->SetBase(IE_HITPOINTS, 900);
			target->SetBase(IE_MAXHITPOINTS, 1000);
			target->SetBase(IE_RESISTFIRE, 0);
			target->RefreshEffects();
			const int before = int(target->GetBase(IE_HITPOINTS));
			core->ApplyEffect(std::move(fx), target, pc);
			most = std::max(most, before - int(target->GetBase(IE_HITPOINTS)));
		}
	}
	gamedata->FreeSpell(spl, ResRef("SPWI304"), false);
	target->SetBase(IE_HITPOINTS, hp);
	target->SetBase(IE_MAXHITPOINTS, maxHP);
	target->SetBase(IE_RESISTFIRE, resist);
	target->RefreshEffects();
	ASSERT_GT(dice, 0);
	EXPECT_GT(most, 0);
	EXPECT_LE(most, dice * 6) << "no caster-level dice on top";
}
}
