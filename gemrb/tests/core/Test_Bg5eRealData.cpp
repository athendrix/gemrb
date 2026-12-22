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

#include "HitPoints5e.h"

#include "../../core/ActorMgr.h"
#include "../../core/Chargen5e.h"
#include "../../core/Combat5e.h"
#include "../../core/Command.h"
#include "../../core/Determinism.h"
#include "../../core/EffectQueue.h"
#include "../../core/Features5e.h"
#include "../../core/GUI/GameControl.h"
#include "../../core/Game.h"
#include "../../core/GameData.h"
#include "../../core/GameScript/GSUtils.h"
#include "../../core/Interface.h"
#include "../../core/InterfaceConfig.h"
#include "../../core/Inventory.h"
#include "../../core/Item.h"
#include "../../core/Logging/Logging.h"
#include "../../core/Map.h"
#include "../../core/PluginMgr.h"
#include "../../core/PresentationEvents.h"
#include "../../core/Projectile.h"
#include "../../core/Rules5e.h"
#include "../../core/Scriptable/Actor.h"
#include "../../core/Scriptable/Container.h"
#include "../../core/SessionAssets.h"
#include "../../core/SessionCharGen.h"
#include "../../core/SessionRules.h"
#include "../../core/Spell.h"
#include "../../core/Spellbook.h"
#include "../../core/Streams/FileStream.h"
#include "../../core/SymbolMgr.h"
#include "../../core/System/VFS.h"
#include "../../core/TableMgr.h"
#include "../../sim/ValhallaServer.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <map>
#include <memory>
#include <set>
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
	EXPECT_EQ(rules.advantageSaveTypeState[1], 202) << "Danger Sense (component 90)";
	EXPECT_EQ(rules.advantageSaveTypeState[4], 203) << "Rage";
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
	// the prepared casters keep clskills.2da's memorising books (FREE_PREPARATION makes them a hotlist)
	EXPECT_EQ(rules.BookType(MAGE, 1), 1);
	EXPECT_EQ(rules.BookType(CLERIC, 1), 1);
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

	// component 100: the 5e levels (LEVEL, the file's header too) and the spells 6.7 removes from the lists
	EXPECT_EQ(level("SPWI306"), 2); // Hold Person
	EXPECT_EQ(level("SPWI509"), 8); // Feeblemind
	EXPECT_EQ(level("SPPR505"), 6); // True Seeing
	EXPECT_FALSE(rules.ListedAtNameLevel(ResRef("SPWI306")));
	EXPECT_TRUE(rules.ListedAtNameLevel(ResRef("SPWI304")));
	const std::vector<ResRef> second = rules.MovedTo(true, 2);
	EXPECT_NE(std::find(second.begin(), second.end(), ResRef("SPWI306")), second.end());
	for (const char* removed : { "SPWI701", "SPWI513", "SPWI611", "SPWI908", "SPPR701" }) {
		EXPECT_TRUE(rules.SpellRemoved(ResRef(removed))) << removed;
		EXPECT_FALSE(rules.ListedAtNameLevel(ResRef(removed))) << removed;
	}
	EXPECT_FALSE(rules.SpellRemoved(ResRef("SPWI602"))) << "Globe of Invulnerability stays";
	EXPECT_TRUE(rules.GetSpell(ResRef("SPWI602"))->concentration);
	// the wizard's 2nd-level list offers Hold Person and the 7th-level one no Spell Turning (GUICG7, Spellbook.py)
	const std::vector<ResRef> mage2 = SessionRules::MageSpells(0, 0x11, 2);
	EXPECT_NE(std::find(mage2.begin(), mage2.end(), ResRef("SPWI306")), mage2.end());
	const std::vector<ResRef> mage3 = SessionRules::MageSpells(0, 0x11, 3);
	EXPECT_EQ(std::find(mage3.begin(), mage3.end(), ResRef("SPWI306")), mage3.end());
	EXPECT_NE(std::find(mage3.begin(), mage3.end(), ResRef("SPWI213")), mage3.end()); // Stinking Cloud, from the 2nd
	const std::vector<ResRef> mage7 = SessionRules::MageSpells(0, 0x11, 7);
	EXPECT_FALSE(mage7.empty());
	EXPECT_EQ(std::find(mage7.begin(), mage7.end(), ResRef("SPWI701")), mage7.end());
	// Finger of Death deals 7d8+30 with a CON save for half and no longer slays
	const Spell* finger = gamedata->GetSpell(ResRef("SPWI713"), true);
	ASSERT_NE(finger, nullptr);
	for (const Effect& fx : finger->ext_headers[0].features) {
		if (fx.Opcode == 55) {
			EXPECT_EQ(fx.ProbabilityRangeMax, 0) << "slay switched off";
		}
		if (fx.Opcode != 12) continue;
		EXPECT_EQ(fx.DiceThrown, 7);
		EXPECT_EQ(fx.DiceSides, 8);
		EXPECT_EQ(fx.Parameter1, 30);
		EXPECT_EQ(fx.SavingThrowType & 0x1F, 4u);
	}
	gamedata->FreeSpell(finger, ResRef("SPWI713"), false);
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

// rules-spec 2: attack bonus against armour class in the log, and a roll that equals the armour class hits
TEST_F(Bg5eRealDataTest, AttackRollsAreAgainstTheArmorClass)
{
	struct Texts : PresentationSink {
		std::vector<std::string> lines;
		void Emit(const PresentationEvent& event) override
		{
			if (event.type == PresentationEventType::AttackRoll) lines.push_back(MBStringFromString(event.text));
		}
	} texts;
	Actor* attacker = game->FindPC(1);
	ASSERT_NE(attacker, nullptr);
	ASSERT_GE(game->GetPartySize(false), 2);
	Actor* target = game->GetPC(1, false);
	const auto hitPoints = target->BaseStats[IE_HITPOINTS];

	PresentationSink* before = GetPresentationSink();
	SetPresentationSink(&texts);
	core->SetFeedbackLevel(0); // a session reports them whatever its own options are
	// the save starts in a conversation, which keeps rolls out of the log
	GameControl* control = core->GetGameControl();
	ASSERT_NE(control, nullptr);
	const bool talking = control->InDialog();
	control->SetDialogueFlags(DF_IN_DIALOG, BitOp::NAND);
	int rolls = 0, ties = 0;
	for (int i = 0; i < 400 && ties < 3; ++i) {
		target->BaseStats[IE_HITPOINTS] = target->Modified[IE_HITPOINTS] = 200;
		if (!attacker->OpportunityAttack5e(target)) continue;
		for (const std::string& line : texts.lines) {
			const size_t equals = line.find(" = ");
			int d20 = 0, bonus = 0, total = 0, armorClass = 0;
			char sign = '+';
			size_t start = equals;
			for (int words = 0; start != std::string::npos && start > 0 && words < 3; ++words) start = line.rfind(' ', start - 1);
			if (equals == std::string::npos || start == std::string::npos ||
			    std::sscanf(line.c_str() + start, " %d %c %d = %d vs. AC %d", &d20, &sign, &bonus, &total, &armorClass) != 5) continue;
			++rolls;
			EXPECT_EQ(d20 + (sign == '-' ? -bonus : bonus), total) << line;
			EXPECT_EQ(armorClass, 20 - target->GetDefense(0, 0, attacker)) << line;
			const bool hit = line.find(MBStringFromString(core->GetString(HCStrings::Hit))) != std::string::npos;
			if (d20 > 1 && d20 < 18) {
				EXPECT_EQ(hit, total >= armorClass) << line;
			}
			ties += d20 > 1 && d20 < 18 && total == armorClass;
			if (rolls == 1) std::cout << line << "\n";
		}
		texts.lines.clear();
	}
	core->SetFeedbackLevel(0);
	SetPresentationSink(before);
	if (talking) control->SetDialogueFlags(DF_IN_DIALOG, BitOp::OR);
	target->BaseStats[IE_HITPOINTS] = target->Modified[IE_HITPOINTS] = hitPoints;
	EXPECT_GT(rolls, 10);
	EXPECT_GT(ties, 0);
}

// rules-spec 1.6: enemies and neutrals are slowed by weight only once something lowered their strength
TEST_F(Bg5eRealDataTest, WeakenedEnemiesAreEncumbered)
{
	// Neb: a neutral with strength 9 and 200 pounds of quest ore, weakened or not
	const std::unique_ptr<Actor> neb(gamedata->GetCreature(ResRef("neb")));
	ASSERT_NE(neb, nullptr);
	EXPECT_GT(neb->inventory.GetWeight(), neb->GetMaxEncumbrance());
	EXPECT_EQ(neb->GetEncumbranceFactor(false), 1);
	neb->Modified[IE_STR] = 3;
	EXPECT_EQ(neb->GetEncumbranceFactor(false), 1);

	// one strong enough for it moves until drained
	for (ieDword ea : { ieDword(EA_ENEMY), ieDword(EA_NEUTRAL) }) {
		neb->BaseStats[IE_EA] = ea;
		neb->BaseStats[IE_STR] = 25;
		neb->Modified[IE_STR] = 25;
		EXPECT_EQ(neb->GetEncumbranceFactor(false), 1);
		neb->Modified[IE_STR] = 1;
		EXPECT_GT(neb->GetEncumbranceFactor(false), 2);
	}
	// the party's own have no such exemption
	neb->BaseStats[IE_EA] = EA_PC;
	neb->BaseStats[IE_STR] = 1;
	EXPECT_GT(neb->GetEncumbranceFactor(false), 2);
}

// component 0 (and 5's splstate.ids entries): the 5e tables replace the game's
TEST_F(Bg5eRealDataTest, TheModsTablesReplaceTheGames)
{
	// HPWAR: the real hit die (1d10 a level, 5erules.2da HIT_DICE); the first level's maximum and the fixed
	// average (die / 2 + 1, or a roll under LEVELUP_HP) come from Rules5e's MulticlassHitPoints
	AutoTable hp = gamedata->LoadTable("hpwar");
	ASSERT_TRUE(hp);
	EXPECT_EQ(hp->QueryFieldSigned<int>("1", "SIDES"), 10);
	EXPECT_EQ(hp->QueryFieldSigned<int>("1", "ROLLS"), 1);
	EXPECT_EQ(hp->QueryFieldSigned<int>("2", "ROLLS"), 1);
	EXPECT_EQ(hp->QueryFieldSigned<int>("2", "MODIFIER"), 0);
	EXPECT_TRUE(Rules().hitDice);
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
	// rules-spec 1.2: 18/00 hits, hurts, opens doors and carries like any 18 (STRMODEX still has the last two)
	for (int column = 0; column < 4; ++column) {
		EXPECT_EQ(core->GetStrengthBonus(column, 18, 100), core->GetStrengthBonus(column, 18, 0)) << column;
	}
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

// FREE_PREPARATION: a cleric of the save prepares from its whole class list (Features5e::LearnPriestList on
// joining the party), its saved memorisations a hotlist of no more than its slots
TEST_F(Bg5eRealDataTest, ClericsPrepareFromTheirWholeList)
{
	Actor* cleric = nullptr;
	for (int slot = 0; slot < game->GetPartySize(false) && !cleric; ++slot) {
		Actor* pc = game->GetPC(slot, false);
		if (pc->GetBase(IE_CLASS) == CLERIC) cleric = pc;
	}
	if (!cleric) GTEST_SKIP() << "no single-classed cleric in the save's party";
	Spellbook& book = cleric->spellbook;
	ASSERT_TRUE(book.FreePrepared(IE_SPELL_TYPE_PRIEST));
	// every 1st-level cleric spell of the game's list it may cast (alignment included) the 5e lists kept
	const std::vector<ResRef> list = SessionRules::PriestSpells(SessionRules::ClassFlag("MXSPLPRS"), long(cleric->GetStat(IE_ALIGNMENT)), 1);
	ASSERT_FALSE(list.empty());
	int kept = 0;
	for (const ResRef& spell : list) {
		if (Rules().SpellRemoved(spell)) continue;
		EXPECT_TRUE(book.KnowSpell(spell)) << spell.c_str();
		++kept;
	}
	EXPECT_GT(kept, 0);
	EXPECT_EQ(Features5e::LearnPriestList(*cleric), 0) << "nothing left to learn";
	const CRESpellMemorization* sm = book.GetSpellMemorization(IE_SPELL_TYPE_PRIEST, 0);
	EXPECT_LE(int(sm->memorizedSpells.size()), book.SlotTotal(IE_SPELL_TYPE_PRIEST, 0));
	for (const auto& ms : sm->memorizedSpells) {
		EXPECT_FALSE(Rules().SpellRemoved(ms->SpellResRef)) << ms->SpellResRef.c_str();
	}
	// a cast spends a slot of the shared pool; the spell stays on the hotlist
	book.ChargeAllSpells();
	if (sm->memorizedSpells.empty()) GTEST_SKIP() << "the cleric has nothing prepared";
	const ResRef first = sm->memorizedSpells.front()->SpellResRef;
	const int ready = book.ReadyCharges(IE_SPELL_TYPE_PRIEST, 0);
	ASSERT_GE(ready, 1);
	ASSERT_TRUE(book.HaveSpell(first, HS_DEPLETE));
	EXPECT_EQ(book.ReadyCharges(IE_SPELL_TYPE_PRIEST, 0), ready - 1);
	EXPECT_EQ(book.SpentSlots(IE_SPELL_TYPE_PRIEST, 0), 1);
	EXPECT_EQ(book.CountSpells(first, IE_SPELL_TYPE_PRIEST, 0), 1) << "it stays prepared and castable from the pool";
	book.ChargeAllSpells();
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
	ASSERT_GE(Rules().pools.size(), 2u);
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
	EXPECT_EQ(warlock["PATRON"].options, (std::vector<ResRef> { ResRef("B5WPARC"), ResRef("B5WPFND"), ResRef("B5WPGOO"), ResRef("B5WPHEX") }));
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

// component 95: the 2024 character creation tables (backgrounds, feats, weapon masteries, Goliaths)
TEST_F(Bg5eRealDataTest, TheCharacterCreationTablesLoad)
{
	const FifthEditionRules& rules = Rules();
	EXPECT_TRUE(Chargen5e::HasBackgrounds());
	EXPECT_EQ(rules.backgrounds.size(), 16u);
	const auto* soldier = rules.GetBackground("SOLDIER");
	ASSERT_NE(soldier, nullptr);
	EXPECT_EQ(soldier->abilities, (std::array<int, 3> { 0, 1, 2 })) << "STR, DEX, CON";
	EXPECT_EQ(soldier->feat, ResRef("B5FTSAVG"));
	EXPECT_EQ(soldier->marker.IsEmpty(), false);
	for (const auto& background : rules.backgrounds) {
		EXPECT_TRUE(gamedata->Exists(background.marker, IE_SPL_CLASS_ID)) << background.name;
		EXPECT_TRUE(gamedata->Exists(background.feat, IE_SPL_CLASS_ID)) << background.name;
		EXPECT_FALSE(core->GetString(background.nameRef).empty()) << background.name;
	}
	EXPECT_GE(rules.feats.size(), 20u + 21u);
	for (const auto& feat : rules.feats) {
		EXPECT_TRUE(gamedata->Exists(feat.spell, IE_SPL_CLASS_ID)) << feat.spell.c_str();
		EXPECT_NE(rules.GetChoice(feat.spell), nullptr) << feat.spell.c_str() << " is a FEAT option";
	}
	EXPECT_EQ(rules.masteries.size(), 20u);
	// Cleave, Graze, Nick and Push are the engine's (Features5e); these apply a spell on a hit
	for (const char* property : { "SAP", "SLOW", "TOPPLE", "VEX" }) {
		ASSERT_EQ(rules.masteryProperties.count(property), 1u) << property;
		EXPECT_TRUE(gamedata->Exists(rules.masteryProperties.at(property).spell, IE_SPL_CLASS_ID)) << property;
	}
	EXPECT_TRUE(rules.masteryProperties.at("VEX").self);
	EXPECT_TRUE(rules.masteryProperties.at("TOPPLE").save);
	for (const auto& mastery : rules.masteries) {
		EXPECT_NE(rules.GetChoice(mastery.option), nullptr) << mastery.option.c_str();
	}
	EXPECT_EQ(rules.featMarkerState, 164);
	EXPECT_EQ(rules.abilityCap, 20);
	EXPECT_TRUE(rules.hitDice);
	// Goliath: race 8, a tall human (view only)
	int raceSymbols = core->LoadSymbol("race");
	ASSERT_GE(raceSymbols, 0);
	EXPECT_EQ(core->GetSymbol(raceSymbols)->GetValue("GOLIATH"), 8);
	EXPECT_EQ(rules.RaceScale(8), 150);
	// Powerful Build: a Goliath carries double, and only a Goliath
	EXPECT_EQ(rules.RaceCarry(8), 200);
	EXPECT_EQ(rules.RaceCarry(1), 100);
	Actor* carrier = game->FindPC(1);
	ASSERT_NE(carrier, nullptr);
	const ieDword carrierRace = carrier->Modified[IE_RACE];
	carrier->Modified[IE_RACE] = 1;
	const int humanLoad = carrier->GetMaxEncumbrance();
	carrier->Modified[IE_RACE] = 8;
	EXPECT_EQ(carrier->GetMaxEncumbrance(), 2 * humanLoad);
	carrier->Modified[IE_RACE] = carrierRace;
	// 2026-12-18: new wizards pick a school at level 3, and companions get a Divine or Primal Order of their own
	EXPECT_TRUE(rules.WizardSchoolLater());
	ASSERT_GE(rules.companionOptions.size(), 10u);
	for (const auto& entry : rules.companionOptions) {
		EXPECT_NE(rules.GetChoice(entry.second), nullptr) << entry.first.c_str() << " " << entry.second.c_str();
	}
	const auto anomen = std::find_if(rules.companionOptions.begin(), rules.companionOptions.end(), [](const auto& entry) { return entry.first == "ANOMEN"; });
	ASSERT_NE(anomen, rules.companionOptions.end());
	EXPECT_EQ(anomen->second, ResRef("B5CDPRT"));
	EXPECT_EQ(rules.RaceScale(1), 100);
	ASSERT_NE(rules.GetChoiceGroup("ANCESTRY"), nullptr);
	EXPECT_EQ(rules.GetChoiceGroup("ANCESTRY")->raceID, 8u);
	AutoTable racetext = gamedata->LoadTable("racetext", true);
	ASSERT_TRUE(racetext);
	EXPECT_TRUE(racetext->GetRowIndex("GOLIATH") != TableMgr::npos);
}

// the host's ability score method, checked by the server for a new character
TEST_F(Bg5eRealDataTest, AbilityScoresFollowTheHostsMethod)
{
	const FifthEditionRules::HostOptions before = game->options5e;
	Command option(CommandVerb::GameOption5e);
	option.text = "ABILITY_SCORES";
	option.seat = game->GetCommandQueue().hostSeat;
	SessionCharGen::Description d;
	d.background.background = "SOLDIER";
	d.background.increases = { 2, 1, 0, 0, 0, 0 };
	std::string why;

	option.ints[0] = 1; // point buy: 15 14 13 8 10 8 is 23 points
	ASSERT_TRUE(ApplyCommand(*game, option));
	EXPECT_EQ(Rules().abilityScoreMethod, 1);
	d.abilities = { 17, 15, 13, 8, 10, 8 };
	EXPECT_TRUE(SessionCharGen::ValidateScores5e(d, {}, &why)) << why;
	d.abilities = { 17, 15, 15, 15, 10, 8 }; // 9+7+9+9+2 = 36 points
	EXPECT_FALSE(SessionCharGen::ValidateScores5e(d, {}, &why));
	d.abilities = { 17, 15, 13, 8, 10, 8 };
	d.strExtra = 50;
	EXPECT_FALSE(SessionCharGen::ValidateScores5e(d, {}, &why)) << "no exceptional strength";
	d.strExtra = 0;
	d.background.increases = { 0, 0, 0, 0, 0, 2 }; // not a soldier's ability
	d.abilities = { 15, 14, 13, 8, 10, 10 };
	EXPECT_FALSE(SessionCharGen::ValidateScores5e(d, {}, &why));
	d.background = Chargen5e::Choice();
	d.abilities = { 15, 14, 13, 8, 10, 8 };
	EXPECT_FALSE(SessionCharGen::ValidateScores5e(d, {}, &why)) << "a background is required";

	option.ints[0] = 2; // the standard array, +1 each to STR, DEX and CON
	ASSERT_TRUE(ApplyCommand(*game, option));
	d.background.background = "SOLDIER";
	d.background.increases = { 1, 1, 1, 0, 0, 0 };
	d.abilities = { 9, 16, 14, 14, 12, 10 }; // 8 15 13 14 12 10
	EXPECT_TRUE(SessionCharGen::ValidateScores5e(d, {}, &why)) << why;
	d.abilities = { 9, 16, 14, 14, 13, 10 };
	EXPECT_FALSE(SessionCharGen::ValidateScores5e(d, {}, &why));

	option.ints[0] = 0; // rolled: a redistribution of one of the seat's rolls
	ASSERT_TRUE(ApplyCommand(*game, option));
	SessionCharGen::Roll roll;
	roll.scores = { 16, 15, 14, 12, 11, 10 };
	roll.total = 78;
	d.abilities = { 11, 17, 16, 14, 12, 10 }; // 10 16 15 14 12 10 is 77: not the roll
	EXPECT_FALSE(SessionCharGen::ValidateScores5e(d, { roll }, &why));
	d.abilities = { 11, 17, 16, 15, 12, 10 }; // 10 16 15 15 12 10
	EXPECT_TRUE(SessionCharGen::ValidateScores5e(d, { roll }, &why)) << why;
	d.abilities = { 21, 15, 14, 12, 11, 10 };
	d.background.increases = { 2, 1, 0, 0, 0, 0 };
	d.abilities[1] = 16;
	EXPECT_FALSE(SessionCharGen::ValidateScores5e(d, { roll }, &why)) << "above the cap of 20";

	option.ints[0] = before.abilityScores;
	EXPECT_TRUE(ApplyCommand(*game, option));
	EXPECT_EQ(game->options5e, before);
}

// feats and Ability Score Improvements on the level-up screen's feature choices (ChooseFeature5e)
TEST_F(Bg5eRealDataTest, FeatsAtAbilityScoreImprovementLevels)
{
	Actor* pc = game->GetPC(0, false);
	const Disguise disguise(pc);
	const ieDword str = pc->GetBase(IE_STR), con = pc->GetBase(IE_CON);
	auto featChoice = [pc]() {
		for (auto& choice : Features5e::FeatureChoices(*pc)) {
			if (std::find(choice.options.begin(), choice.options.end(), ResRef("B5A2STR")) != choice.options.end()) return choice;
		}
		return Features5e::FeatureChoice();
	};
	std::string reason;
	pc->SetBase(IE_CLASS, 2); // a fighter
	pc->SetBase(IE_KIT, 0x4000);
	pc->SetBase(IE_LEVEL, 3);
	pc->fxqueue.RemoveAllEffects(ResRef("B5A2STR"));
	pc->fxqueue.RemoveAllEffects(ResRef("B5FTTUGH"));
	EXPECT_FALSE(Features5e::CanChooseFeature(*pc, ResRef("B5A2STR"), &reason)) << "no feat before level 4";
	pc->SetBase(IE_LEVEL, 4);
	ASSERT_EQ(featChoice().pending, 1);
	EXPECT_NE(std::find(featChoice().options.begin(), featChoice().options.end(), ResRef("B5FTTUGH")), featChoice().options.end());
	// the cap: 19 + 2 is refused
	pc->SetBase(IE_STR, 19);
	EXPECT_FALSE(Features5e::CanChooseFeature(*pc, ResRef("B5A2STR"), &reason));
	EXPECT_EQ(reason, "an ability would go above its cap");
	pc->SetBase(IE_STR, 16);
	ASSERT_TRUE(Features5e::ChooseFeature(*pc, ResRef("B5A2STR")));
	EXPECT_EQ(pc->GetBase(IE_STR), 18u);
	EXPECT_EQ(featChoice().pending, 0);
	EXPECT_FALSE(Features5e::CanChooseFeature(*pc, ResRef("B5FTTUGH"), &reason)) << "one pick at level 4";
	// level 6 (a fighter's extra): the increase again (repeatable), then Tough at 8
	pc->SetBase(IE_LEVEL, 6);
	ASSERT_TRUE(Features5e::CanChooseFeature(*pc, ResRef("B5A2STR"), &reason)) << reason;
	ASSERT_TRUE(Features5e::ChooseFeature(*pc, ResRef("B5A2STR")));
	EXPECT_EQ(pc->GetBase(IE_STR), 20u);
	pc->SetBase(IE_LEVEL, 8);
	EXPECT_EQ(Features5e::ExtraHitPoints(*pc), 0);
	ASSERT_TRUE(Features5e::ChooseFeature(*pc, ResRef("B5FTTUGH")));
	pc->RefreshEffects();
	EXPECT_EQ(Features5e::ExtraHitPoints(*pc), 16) << "Tough: 2 a level";
	EXPECT_FALSE(Features5e::CanChooseFeature(*pc, ResRef("B5FTTUGH"), &reason)) << "once";
	pc->fxqueue.RemoveAllEffects(ResRef("B5A2STR"));
	pc->fxqueue.RemoveAllEffects(ResRef("B5FTTUGH"));
	pc->SetBase(IE_STR, str);
	pc->SetBase(IE_CON, con);
}

// pre-generated characters: the record in the .chr, checked when a game takes the character in
TEST_F(Bg5eRealDataTest, PreGeneratedCharactersAreCheckedOnImport)
{
	// a new single-classed fighter of the protagonist's race (the save's characters are too big for a .chr upload)
	const Actor* protagonist = game->GetPC(0, false);
	std::unique_ptr<Actor> fresh(gamedata->GetCreature(ResRef("charbase")));
	ASSERT_NE(fresh, nullptr);
	Actor* pc = fresh.get();
	if (!pc->PCStats) pc->CreateStats();
	pc->SetBase(IE_RACE, protagonist->GetBase(IE_RACE));
	pc->SetBase(IE_SEX, protagonist->GetBase(IE_SEX));
	pc->SetBase(IE_ALIGNMENT, protagonist->GetBase(IE_ALIGNMENT));
	static const std::array<unsigned int, 6> stats { IE_STR, IE_DEX, IE_CON, IE_INT, IE_WIS, IE_CHR };
	const FifthEditionRules::HostOptions before = game->options5e;
	Command option(CommandVerb::GameOption5e);
	option.text = "ABILITY_SCORES";
	option.seat = game->GetCommandQueue().hostSeat;
	auto method = [&](int value) {
		option.ints[0] = value;
		return ApplyCommand(*game, option);
	};
	auto setScores = [pc](const std::array<int, 6>& scores, int extra) {
		for (size_t i = 0; i < 6; ++i) pc->SetBase(stats[i], ieDword(scores[i]));
		pc->SetBase(IE_STREXTRA, ieDword(extra));
	};
	pc->SetBase(IE_CLASS, 2);
	pc->SetBase(IE_KIT, 0x4000);
	pc->SetBase(IE_LEVEL, 1);
	pc->SetBase(IE_MC_FLAGS, 0);
	auto chrBytes = [pc]() {
		std::vector<uint8_t> bytes;
		auto writer = GetImporter<ActorMgr>(IE_CRE_CLASS_ID);
		if (!writer) return bytes;
		const char* tmp = getenv("TMPDIR");
		const path_t dir = PathJoin(tmp && *tmp ? tmp : "/tmp", fmt::format("bg5e-pregen-{}", getpid()));
		if (!MakeDirectories(dir)) return bytes;
		FileStream out;
		if (!out.Create(dir, "B5PREGEN", IE_CHR_CLASS_ID) || writer->PutActor(&out, pc, true) < 0) return bytes;
		out.Close();
		const path_t file = PathJoin(dir, "B5PREGEN.chr");
		{
			std::ifstream in(file, std::ios::binary);
			bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		}
		std::remove(file.c_str());
		rmdir(dir.c_str());
		return bytes;
	};
	auto import = [](const std::vector<uint8_t>& bytes, std::string* why) {
		SessionCharGen::Description file;
		if (!SessionCharGen::ReadCharacterFile(SessionAssets::CharacterFileName(bytes), file, why, &bytes)) return false;
		return SessionCharGen::ValidateImport5e(file, why);
	};
	auto with = [](std::vector<uint8_t> bytes, const Chargen5e::Record& record) {
		const std::vector<uint8_t> trailer = Chargen5e::Trailer(record);
		bytes.insert(bytes.end(), trailer.begin(), trailer.end());
		return bytes;
	};
	std::string why;

	// point buy, a soldier (+2 STR, +1 DEX)
	ASSERT_TRUE(method(1));
	setScores({ 17, 15, 13, 8, 10, 8 }, 0);
	Chargen5e::Choice soldier;
	soldier.background = "SOLDIER";
	soldier.increases = { 2, 1, 0, 0, 0, 0 };
	Chargen5e::Record record;
	ASSERT_TRUE(Chargen5e::MakeRecord(*pc, "FIGHTER", soldier, record, &why)) << why;
	EXPECT_EQ(record.method, Chargen5e::Method::PointBuy);
	const std::vector<uint8_t> plain = chrBytes();
	ASSERT_GT(plain.size(), 0x2Cu);
	const std::vector<uint8_t> made = with(plain, record);
	ASSERT_LE(made.size(), SessionAssets::MaxCharacterFile);
	EXPECT_TRUE(import(made, &why)) << why;
	{
		SessionCharGen::Description file;
		ASSERT_TRUE(SessionCharGen::ReadCharacterFile(SessionAssets::CharacterFileName(made), file, &why, &made)) << why;
		EXPECT_EQ(file.recordFound, 1);
		EXPECT_EQ(file.record.background, soldier);
	}

	// refused: no record (a character made elsewhere)
	EXPECT_FALSE(import(plain, &why));
	EXPECT_NE(why.find("not made by this game"), std::string::npos) << why;
	// refused: the host's method is another
	ASSERT_TRUE(method(2));
	EXPECT_FALSE(import(made, &why));
	EXPECT_NE(why.find("standard array"), std::string::npos) << why;
	ASSERT_TRUE(method(1));
	// refused: the creature's STR edited after the game made it (the CRE's STR byte at 0x238)
	{
		std::vector<uint8_t> edited = made;
		const size_t cre = size_t(edited[0x28]) | size_t(edited[0x29]) << 8 | size_t(edited[0x2A]) << 16 | size_t(edited[0x2B]) << 24;
		ASSERT_LT(cre + 0x238, plain.size());
		ASSERT_EQ(edited[cre + 0x238], 17);
		edited[cre + 0x238] = 18;
		EXPECT_FALSE(import(edited, &why));
		EXPECT_NE(why.find("ability scores were changed"), std::string::npos) << why;
	}
	// refused: the record edited without its seal, and with a new seal but scores point buy cannot give
	{
		Chargen5e::Record edited = record;
		edited.scores[3] = 15;
		EXPECT_FALSE(import(with(plain, edited), &why));
		EXPECT_NE(why.find("record was changed"), std::string::npos) << why;
		edited = record;
		edited.background.increases = { 0, 0, 0, 0, 0, 0 };
		edited.seal = Chargen5e::Seal(edited);
		EXPECT_FALSE(import(with(plain, edited), &why)) << "17 STR without the increase is no point buy";
	}
	// refused: a damaged trailer (a length past the end)
	{
		std::vector<uint8_t> damaged = made;
		damaged[plain.size() + 8] = 0xFF;
		damaged[plain.size() + 9] = 0xFF;
		EXPECT_FALSE(import(damaged, &why));
		EXPECT_NE(why.find("damaged"), std::string::npos) << why;
	}

	// rolled by the game: the record holds the roll's state, replayed by the importing game
	ASSERT_TRUE(method(0));
	SessionCharGen::Description identity;
	ASSERT_TRUE(SessionCharGen::Describe(*pc, "FIGHTER", identity, &why)) << why;
	Chargen5e::LoggedRoll roll;
	ASSERT_TRUE(Chargen5e::RollAbilities(identity.race, "FIGHTER", 0, roll, &why)) << why;
	std::array<int, 6> rolled = roll.scores;
	Chargen5e::Choice increases;
	increases.background = "SOLDIER";
	increases.increases = { 0, 1, 1, 0, 0, 0 };
	increases.increases[0] = rolled[0] < 20 ? 1 : 0;
	if (increases.increases[0] == 0) increases.increases = { 0, 2, 1, 0, 0, 0 };
	for (size_t i = 0; i < 6; ++i) rolled[i] += increases.increases[i];
	setScores(rolled, roll.strExtra);
	ASSERT_TRUE(Chargen5e::MakeRecord(*pc, "FIGHTER", increases, record, &why)) << why;
	EXPECT_EQ(record.method, Chargen5e::Method::Rolled);
	EXPECT_EQ(record.rollState, roll.state);
	const std::vector<uint8_t> rolledFile = with(chrBytes(), record);
	EXPECT_TRUE(import(rolledFile, &why)) << why;
	{
		// another roll's state: one whose scores add up differently (the check is the total, as the game lets
		// points move between abilities; two rolls may share a total, so pick a state that doesn't)
		Chargen5e::Record edited = record;
		for (uint64_t mask = 0x5A5A; mask < 0x5A5A + 64; ++mask) {
			edited.rollState = record.rollState;
			edited.rollState[0] ^= mask;
			Chargen5e::LoggedRoll other;
			ASSERT_TRUE(Chargen5e::ReplayRoll(edited.rollState, identity.race, "FIGHTER", 0, other, &why)) << why;
			if (other.total != roll.total || other.strExtra != roll.strExtra) break;
		}
		edited.seal = Chargen5e::Seal(edited);
		EXPECT_FALSE(import(with(chrBytes(), edited), &why)) << "another roll's state";
	}
	ASSERT_TRUE(method(1));
	EXPECT_FALSE(import(rolledFile, &why)) << "a rolled character in a point buy game";

	EXPECT_TRUE(method(before.abilityScores));
	EXPECT_EQ(game->options5e, before);
}
// characters made elsewhere are converted, not refused (docs/import-conversion.md in the mod): level 1, the 2e racial
// adjustments off, the host's method, the species, the best background, starting gear, preview and the marker
TEST_F(Bg5eRealDataTest, ImportedCharactersAreConverted)
{
	// a high-level 2e export: an elf fighter/mage of 3 000 000 XP, levels 14/14, 18/76 STR, 50 000 gold
	const Actor* protagonist = game->GetPC(0, false);
	std::unique_ptr<Actor> fresh(gamedata->GetCreature(ResRef("charbase")));
	ASSERT_NE(fresh, nullptr);
	Actor* pc = fresh.get();
	if (!pc->PCStats) pc->CreateStats();
	static const std::array<unsigned int, 6> stats { IE_STR, IE_DEX, IE_CON, IE_INT, IE_WIS, IE_CHR };
	const std::array<int, 6> old { 18, 18, 15, 17, 10, 12 }; // with the elf's +1 DEX, -1 CON
	for (size_t i = 0; i < 6; ++i) pc->SetBase(stats[i], ieDword(old[i]));
	pc->SetBase(IE_STREXTRA, 76);
	pc->SetBase(IE_RACE, 2); // ELF
	pc->SetBase(IE_SEX, protagonist->GetBase(IE_SEX));
	pc->SetBase(IE_ALIGNMENT, 0x22); // true neutral: any class
	pc->SetBase(IE_CLASS, 7); // FIGHTER_MAGE
	pc->SetBase(IE_KIT, 0x4000);
	pc->SetBase(IE_LEVEL, 14);
	pc->SetBase(IE_LEVEL2, 14);
	pc->SetBase(IE_XP, 3000000);
	pc->SetBase(IE_GOLD, 50000);
	pc->SetBase(IE_MC_FLAGS, 0);
	auto chrBytes = [pc]() {
		std::vector<uint8_t> bytes;
		auto writer = GetImporter<ActorMgr>(IE_CRE_CLASS_ID);
		if (!writer) return bytes;
		const char* tmp = getenv("TMPDIR");
		const path_t dir = PathJoin(tmp && *tmp ? tmp : "/tmp", fmt::format("bg5e-convert-{}", getpid()));
		if (!MakeDirectories(dir)) return bytes;
		FileStream out;
		if (!out.Create(dir, "B5CONV", IE_CHR_CLASS_ID) || writer->PutActor(&out, pc, true) < 0) return bytes;
		out.Close();
		const path_t file = PathJoin(dir, "B5CONV.chr");
		{
			std::ifstream in(file, std::ios::binary);
			bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		}
		std::remove(file.c_str());
		rmdir(dir.c_str());
		return bytes;
	};
	const std::vector<uint8_t> exported = chrBytes();
	ASSERT_GT(exported.size(), 0x2Cu);
	ASSERT_LE(exported.size(), SessionAssets::MaxCharacterFile);
	const std::string name = SessionAssets::CharacterFileName(exported);
	const std::map<std::string, std::vector<uint8_t>> uploads { { name, exported } };

	const FifthEditionRules::HostOptions before = game->options5e;
	Command option(CommandVerb::GameOption5e);
	option.text = "ABILITY_SCORES";
	option.seat = game->GetCommandQueue().hostSeat;
	auto method = [&](int value) {
		option.ints[0] = value;
		return ApplyCommand(*game, option);
	};
	std::string why;
	SessionCharGen::Description file;
	ASSERT_TRUE(SessionCharGen::ReadCharacterFile(name, file, &why, &exported)) << why;
	EXPECT_EQ(file.race, "ELF");
	EXPECT_EQ(file.classRow, "FIGHTER_MAGE");
	std::string reason;
	EXPECT_TRUE(SessionCharGen::NeedsConversion(file, &reason));
	EXPECT_NE(reason.find("not made by this game"), std::string::npos) << reason;

	const SessionCharGen::Campaign campaign;
	// the converted character is a legal new one: its skills, proficiencies and spells are chosen as for any
	auto checkMade = [&](const SessionCharGen::Conversion& c) {
		SessionCharGen::Description d = c.identity;
		d.name = "Converted";
		d.portraitLarge = protagonist->LargePortrait;
		d.portraitSmall = protagonist->SmallPortrait;
		std::string w;
		if (!SessionCharGen::Complete(d, campaign, &w)) return ::testing::AssertionFailure() << "complete: " << w;
		if (!SessionCharGen::Validate(d, campaign, {}, &w, &uploads, &c)) return ::testing::AssertionFailure() << "validate: " << w;
		// the client cannot change the conversion's scores, nor claim one the server did not make
		SessionCharGen::Description edited = d;
		edited.abilities[0] += 1;
		if (SessionCharGen::Validate(edited, campaign, {}, &w, &uploads, &c)) return ::testing::AssertionFailure() << "edited scores taken";
		if (SessionCharGen::Validate(d, campaign, {}, &w, &uploads, nullptr)) return ::testing::AssertionFailure() << "taken without a conversion";
		edited = d;
		edited.converted = false;
		if (SessionCharGen::Validate(edited, campaign, {}, &w, &uploads, &c)) return ::testing::AssertionFailure() << "taken as an unconverted import";
		return ::testing::AssertionSuccess();
	};
	// the 2e adjustments off: DEX 17, CON 16; STR, DEX, INT ... in that order
	const std::array<int, 6> stripped { 18, 17, 16, 17, 10, 12 };

	// the standard array
	ASSERT_TRUE(method(2));
	SessionCharGen::Conversion array;
	ASSERT_TRUE(SessionCharGen::ConvertImport(file, campaign, array, &why)) << why;
	EXPECT_EQ(array.stripped, stripped);
	EXPECT_TRUE(array.identity.converted);
	EXPECT_EQ(array.identity.race, "ELF");
	EXPECT_EQ(array.identity.strExtra, 0);
	std::array<int, 6> base = array.identity.abilities;
	for (size_t i = 0; i < 6; ++i) base[i] -= array.identity.background.increases[i];
	EXPECT_TRUE(Chargen5e::CheckStandardArray(base, &why)) << why;
	EXPECT_EQ(base[0], 15) << "STR: the highest, and the fighter's";
	EXPECT_EQ(base[4], 8) << "WIS: the lowest";
	EXPECT_FALSE(array.identity.background.background.empty());
	EXPECT_NE(array.summary.find("-1 DEX"), std::string::npos) << array.summary;
	EXPECT_NE(array.summary.find("standard array"), std::string::npos) << array.summary;
	EXPECT_LE(array.summary.size(), SessionCharGen::MaxConversionSummary);
	EXPECT_TRUE(checkMade(array));

	// point buy
	ASSERT_TRUE(method(1));
	SessionCharGen::Conversion bought;
	ASSERT_TRUE(SessionCharGen::ConvertImport(file, campaign, bought, &why)) << why;
	base = bought.identity.abilities;
	for (size_t i = 0; i < 6; ++i) base[i] -= bought.identity.background.increases[i];
	EXPECT_TRUE(Chargen5e::CheckPointBuy(base, &why)) << why;
	EXPECT_GE(base[0], base[2]);
	EXPECT_GE(base[2], base[5]);
	EXPECT_GE(base[5], base[4]);
	EXPECT_TRUE(checkMade(bought));

	// rolled: 30 rolls of the simulation's dice, the best match kept; the same state, the same character
	ASSERT_TRUE(method(0));
	const RNG::State state = RNG::Simulation().GetState();
	SessionCharGen::Conversion rolled;
	ASSERT_TRUE(SessionCharGen::ConvertImport(file, campaign, rolled, &why)) << why;
	EXPECT_EQ(rolled.rolls, SessionCharGen::ConversionRolls);
	EXPECT_NE(RNG::Simulation().GetState(), state);
	RNG::Simulation().SetState(state);
	SessionCharGen::Conversion again;
	ASSERT_TRUE(SessionCharGen::ConvertImport(file, campaign, again, &why)) << why;
	EXPECT_EQ(again.identity, rolled.identity);
	EXPECT_EQ(again.summary, rolled.summary);
	EXPECT_TRUE(checkMade(rolled));

	// a tampered pre-generated file (the creature's STR raised after the game recorded it): converted from what it
	// says, but only to what the host's method gives
	{
		std::array<int, 6> scores { 15, 15, 15, 8, 8, 8 };
		Chargen5e::Record record;
		record.method = Chargen5e::Method::PointBuy;
		record.scores = scores;
		record.race = "ELF";
		record.classRow = "FIGHTER_MAGE";
		record.rules = Chargen5e::RulesKey(Rules());
		record.seal = Chargen5e::Seal(record);
		std::vector<uint8_t> tampered = exported;
		const std::vector<uint8_t> trailer = Chargen5e::Trailer(record);
		tampered.insert(tampered.end(), trailer.begin(), trailer.end());
		const std::string tamperedName = SessionAssets::CharacterFileName(tampered);
		SessionCharGen::Description tamperedFile;
		ASSERT_TRUE(SessionCharGen::ReadCharacterFile(tamperedName, tamperedFile, &why, &tampered)) << why;
		EXPECT_EQ(tamperedFile.recordFound, 1);
		EXPECT_TRUE(SessionCharGen::NeedsConversion(tamperedFile, &reason));
		ASSERT_TRUE(method(2));
		SessionCharGen::Conversion c;
		ASSERT_TRUE(SessionCharGen::ConvertImport(tamperedFile, campaign, c, &why)) << why;
		EXPECT_EQ(c.stripped, stripped) << "the record does not match the creature: the creature's scores, 2e adjustments off";
		base = c.identity.abilities;
		for (size_t i = 0; i < 6; ++i) base[i] -= c.identity.background.increases[i];
		EXPECT_TRUE(Chargen5e::CheckStandardArray(base, &why)) << why;
	}

	// the marker: on the record and in the lobby
	EXPECT_FALSE(SessionCharGen::IsConverted(*pc));
	SessionCharGen::MarkConverted(*pc);
	EXPECT_TRUE(SessionCharGen::IsConverted(*pc));

	EXPECT_TRUE(method(before.abilityScores));
	EXPECT_EQ(game->options5e, before);
}

// --- the 2024 classes (component 90, rules-spec 7e) ---

namespace {
	// a party member made a single-classed character of another class for a test, its features and choices taken back
	// a party member made a single-classed character of another class for a test: the features of its own class are
	// taken off first (a cleric's Divine Strike would add to a barbarian's hits), and all put back after
	struct Remake {
		Actor* actor;
		ieDword cls, kit, level;
		ActorCombat5e combat;
		ClassLevels5e levels;
		std::vector<ResRef> features;
		Remake(Actor* a, ieDword newClass, const char* newKit, int newLevel)
			: actor(a), cls(a->GetBase(IE_CLASS)), kit(a->GetBase(IE_KIT)), level(a->GetBase(IE_LEVEL)), combat(a->combat5e), levels(a->classLevels5e)
		{
			// the grants, and the subclass and order options (not the feats: their ability increases are the character's own)
			static const std::set<std::string> subclasses { "BARBPATH", "FTRARCH", "ROGUEARC", "BARDCOL", "DIVORDER", "DOMAIN",
									"PRIMORD", "CIRCLE", "OATH", "CONCLAVE", "TRADITN", "TSFORM", "TSBENE" };
			for (const auto& grant : FifthEditionRules::Active().grants) features.push_back(grant.spell);
			for (const auto& option : FifthEditionRules::Active().choiceOptions) {
				if (subclasses.count(option.group)) features.push_back(option.option);
			}
			for (const ResRef& spell : features) {
				if (a->fxqueue.HasSource(spell)) had.push_back(spell);
				a->fxqueue.RemoveAllEffects(spell);
			}
			a->classLevels5e = ClassLevels5e();
			a->SetBase(IE_CLASS, newClass);
			a->SetBase(IE_KIT, newKit ? KitValue(newKit) : 0x4000);
			a->SetBase(IE_LEVEL, ieDword(newLevel));
			a->combat5e = ActorCombat5e();
			a->RefreshEffects();
		}
		~Remake()
		{
			for (const ResRef& spell : features) actor->fxqueue.RemoveAllEffects(spell);
			actor->SetBase(IE_CLASS, cls);
			actor->SetBase(IE_KIT, kit);
			actor->SetBase(IE_LEVEL, level);
			actor->classLevels5e = levels;
			actor->combat5e = combat;
			for (const ResRef& spell : had) core->ApplySpell(spell, actor, actor, int(actor->GetXPLevel(true)));
			actor->RefreshEffects();
		}
		void Forget(std::initializer_list<const char*> innates) const
		{
			for (const char* innate : innates) {
				while (actor->spellbook.KnowSpell(ResRef(innate))) actor->spellbook.RemoveSpell(ResRef(innate));
			}
		}

	private:
		std::vector<ResRef> had;
	};

	std::map<std::string, Features5e::FeatureChoice> ChoicesOf(const Actor& actor)
	{
		std::map<std::string, Features5e::FeatureChoice> byGroup;
		for (auto& choice : Features5e::FeatureChoices(actor)) byGroup[choice.group] = choice;
		return byGroup;
	}

	// a seat's ChooseFeature5e, checked as the server checks a peer's and applied
	bool Choose(Game& game, const Actor& actor, const char* option, std::string* reason)
	{
		Command choose(CommandVerb::ChooseFeature5e);
		choose.actors.push_back(actor.GetGlobalID());
		choose.seat = uint8_t(game.GetCommandQueue().hostSeat + 1);
		choose.text = option;
		if (!CheckPeerCommand(game, choose, reason)) return false;
		choose.seat = game.GetCommandQueue().hostSeat;
		return ApplyCommand(game, choose);
	}

	WeaponInfo Weapon(ieDword flags)
	{
		WeaponInfo wi;
		wi.wflags = flags;
		return wi;
	}

	constexpr ieDword THIEF = 4, PALADIN = 6, DRUID = 11;
}

TEST_F(Bg5eRealDataTest, The2024ClassTablesLoad)
{
	EXPECT_GE(Rules().grants.size(), 60u);
	const auto* rage = Rules().GetSpell(ResRef("B5BRAGE"));
	ASSERT_NE(rage, nullptr);
	EXPECT_EQ(rage->costPool, ResRef("RAGE"));
	EXPECT_EQ(rage->action, FifthEditionRules::SpellRules::Action::Bonus);
	const auto* smite = Rules().GetSpell(ResRef("B5PSMT2"));
	ASSERT_NE(smite, nullptr);
	EXPECT_TRUE(smite->costPriestSlot);
	EXPECT_EQ(smite->costSlot, 2);
	EXPECT_EQ(smite->nextHitDice, 3);
	EXPECT_EQ(smite->nextHitSides, 8);
	EXPECT_TRUE(Rules().GetSpell(ResRef("B5PLAYH"))->poolHeal);
	EXPECT_EQ(Rules().GetSpell(ResRef("SPCL611"))->costPool, ResRef("WILDSHP"));
	ASSERT_NE(Rules().GetClass(THIEF), nullptr);
	EXPECT_EQ(Rules().GetClass(THIEF)->sneakLevel, 1);
	EXPECT_EQ(Rules().GetClass(THIEF)->uncannyLevel, 5);
	EXPECT_EQ(Rules().GetClass(THIEF)->evasionLevel, 7);
	EXPECT_EQ(Rules().GetClass(FIGHTER)->rageLevel, 1);
	EXPECT_EQ(Rules().GetClass(FIGHTER)->rerollPool, ResRef("INDOMIT"));
	for (const char* group : { "BARBPATH", "FTRARCH", "ROGUEARC", "BARDCOL", "DIVORDER", "DOMAIN", "PRIMORD", "CIRCLE", "OATH", "CONCLAVE", "TRADITN" }) {
		EXPECT_NE(Rules().GetChoiceGroup(group), nullptr) << group;
	}
	EXPECT_EQ(Rules().namedStates.at("RAGE"), 177);
	// the BG2 class abilities the 2024 features replace are gone from the class tables
	AutoTable barbarian = gamedata->LoadTable("clabfi05", true);
	ASSERT_TRUE(barbarian);
	for (TableMgr::index_t row = 0; row < barbarian->GetRowCount(); ++row) {
		for (TableMgr::index_t col = 0; col < barbarian->GetColumnCount(); ++col) {
			EXPECT_NE(barbarian->QueryField(row, col), "GA_SPCL152") << "BG2's Barbarian Rage";
		}
	}
}

TEST_F(Bg5eRealDataTest, BarbarianRageAndPrimalPath)
{
	Actor* pc = game->GetPC(0, false);
	const Remake barbarian(pc, FIGHTER, "BARBARIAN", 3);
	ASSERT_EQ(Features5e::ClassLevel(*pc, FIGHTER), 3);
	EXPECT_GE(Features5e::GrantFeatures(*pc), 2) << "Rage at 1, Danger Sense and Reckless Attack at 2";
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5BRAGE")));
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5BRECK")));
	EXPECT_EQ(Features5e::GrantFeatures(*pc), 0) << "once";
	EXPECT_EQ(Features5e::PoolMax(*pc, ResRef("RAGE")), 3);
	EXPECT_EQ(Features5e::PoolMax(*pc, ResRef("INDOMIT")), 0) << "a barbarian is no fighter";

	// Rage: the real spell, +2 melee damage, resistance to slashing
	ASSERT_TRUE(Features5e::CanPay(*pc, ResRef("B5BRAGE")));
	core->ApplySpell(ResRef("B5BRAGE"), pc, pc, 3);
	Features5e::SpellReleased(*pc, ResRef("B5BRAGE"));
	EXPECT_EQ(Features5e::PoolLeft(*pc, ResRef("RAGE")), 2);
	EXPECT_EQ(Features5e::RageDamage(*pc), 2);
	EXPECT_GE(int(pc->GetStat(IE_RESISTSLASHING)), 50);
	EXPECT_EQ(Features5e::ClassHit(*pc, *pc, Weapon(WEAPON_MELEE), 5, Features5e::FirstAttackOfRound, 0, false), 7);
	EXPECT_EQ(Features5e::ClassHit(*pc, *pc, Weapon(WEAPON_RANGED), 5, Features5e::FirstAttackOfRound, 0, false), 5) << "melee only";
	// a short rest gives one use back
	core->ApplySpell(ResRef("B5SRDON"), pc, pc, 1);
	EXPECT_EQ(Features5e::PoolLeft(*pc, ResRef("RAGE")), 3);

	// level 3: a Primal Path on the level-up screen
	auto choices = ChoicesOf(*pc);
	ASSERT_EQ(choices.count("BARBPATH"), 1u);
	EXPECT_EQ(choices.count("FTRARCH"), 0u) << "the fighter's archetypes are not a barbarian's";
	std::string reason;
	EXPECT_FALSE(Choose(*game, *pc, "B5FACHM", &reason)) << "Champion is a fighter's";
	ASSERT_TRUE(Choose(*game, *pc, "B5BPBER", &reason)) << reason;
	EXPECT_TRUE(Rules().HasNamedState(*pc, "FRENZY"));
	EXPECT_EQ(ChoicesOf(*pc).count("BARBPATH"), 0u);
	EXPECT_FALSE(Choose(*game, *pc, "B5BPWLD", &reason)) << "one path";
	pc->fxqueue.RemoveAllEffects(ResRef("B5BRAGE"));
	barbarian.Forget({ "B5BRAGE", "B5BRECK" });
}

TEST_F(Bg5eRealDataTest, KitsAreTheirSubclasses)
{
	Actor* pc = game->GetPC(0, false);
	{
		const Remake berserker(pc, FIGHTER, "BERSERKER", 3);
		EXPECT_EQ(ChoicesOf(*pc).count("BARBPATH"), 0u) << "the Berserker kit is the Path of the Berserker";
		Features5e::GrantFeatures(*pc);
		EXPECT_NE(pc->fxqueue.HasSource(ResRef("B5BPBER")), nullptr);
		EXPECT_TRUE(Rules().HasNamedState(*pc, "FRENZY"));
		berserker.Forget({ "B5BRAGE", "B5BRECK" });
	}
	{
		const Remake inquisitor(pc, PALADIN, "INQUISITOR", 3);
		EXPECT_EQ(ChoicesOf(*pc).count("OATH"), 0u);
		Features5e::GrantFeatures(*pc);
		EXPECT_NE(pc->fxqueue.HasSource(ResRef("B5POATD")), nullptr) << "Oath of Devotion";
		EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5PCDEV"))) << "Sacred Weapon";
		inquisitor.Forget({ "B5PCDEV", "B5PLAYH", "B5PSMT1", "B5PSMT2", "B5PSMT3", "B5PSMTF" });
	}
	{
		const Remake kensai(pc, FIGHTER, "KENSAI", 2);
		EXPECT_EQ(Features5e::GrantFeatures(*pc), 0) << "nothing for a fighter 2 (Second Wind is the class table's)";
		EXPECT_EQ(Features5e::PoolMax(*pc, ResRef("RAGE")), 0);
	}
}

TEST_F(Bg5eRealDataTest, RogueSneakAttackAndArchetype)
{
	Actor* pc = game->GetPC(0, false);
	const Remake rogue(pc, THIEF, nullptr, 7);
	EXPECT_EQ(Features5e::SneakAttackDice(*pc), 4);
	Features5e::GrantFeatures(*pc);
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5TDISG"))) << "Cunning Action";
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5TAIM"))) << "Steady Aim";
	const WeaponInfo rapier = Weapon(WEAPON_MELEE | WEAPON_FINESSE);
	const int hit = Features5e::ClassHit(*pc, *pc, rapier, 5, Features5e::FirstAttackOfRound, 1, false);
	EXPECT_GE(hit, 5 + 4);
	EXPECT_LE(hit, 5 + 24);
	EXPECT_EQ(Features5e::EvasionDamage(*pc, 2, true, 20), 0) << "Evasion at 7";
	std::string reason;
	ASSERT_TRUE(Choose(*game, *pc, "B5TASWB", &reason)) << reason;
	EXPECT_TRUE(Rules().HasNamedState(*pc, "RAKISH"));
	rogue.Forget({ "B5TDASH", "B5TDISG", "B5THIDE", "B5TAIM" });
}

TEST_F(Bg5eRealDataTest, PaladinSmiteLayOnHandsAndAura)
{
	ASSERT_GE(game->GetPartySize(false), 2) << "needs a creature to heal";
	Actor* pc = game->GetPC(0, false);
	Actor* ally = game->GetPC(1, false);
	const Remake paladin(pc, PALADIN, nullptr, 6);
	Features5e::GrantFeatures(*pc);
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5PLAYH")));
	EXPECT_FALSE(pc->spellbook.KnowSpell(ResRef("SPCL211"))) << "BG2's Lay on Hands gave way";
	EXPECT_EQ(Features5e::PoolMax(*pc, ResRef("LAYHAND")), 30);
	EXPECT_TRUE(Rules().HasNamedState(*pc, "AURA_PROTECTION"));
	EXPECT_GE(Features5e::SaveBonus(*pc), 1);

	// Lay on Hands heals what the ally is missing, from the pool
	const ieDword hp = ally->GetBase(IE_HITPOINTS);
	const int missing = std::min(7, int(ally->GetStat(IE_MAXHITPOINTS)) - 1);
	ally->SetBase(IE_HITPOINTS, ally->GetStat(IE_MAXHITPOINTS) - ieDword(missing));
	static EffectRef healRef = { "CurrentHPModifier", -1 };
	Projectile projectile;
	projectile.GetEffects().AddEffect(EffectQueue::CreateEffect(healRef, 1, 0, FX_DURATION_INSTANT_PERMANENT));
	Combat5e::ModifySpellProjectile(*pc, ResRef("B5PLAYH"), projectile, ally->GetGlobalID());
	auto it = projectile.GetEffects().GetFirstEffect();
	const Effect* heal = projectile.GetEffects().GetNextEffect(it);
	ASSERT_NE(heal, nullptr);
	EXPECT_EQ(int(heal->Parameter1), missing);
	EXPECT_EQ(Features5e::PoolLeft(*pc, ResRef("LAYHAND")), 30 - missing);
	ally->SetBase(IE_HITPOINTS, hp);

	// Divine Smite: the real spell, its dice on the next hit, then gone
	core->ApplySpell(ResRef("B5PSMTF"), pc, pc, 6);
	ASSERT_NE(pc->fxqueue.HasSource(ResRef("B5PSMTF")), nullptr);
	const int hit = Features5e::ClassHit(*pc, *ally, Weapon(WEAPON_MELEE), 5, 0, 0, false);
	EXPECT_GE(hit, 5 + 2);
	EXPECT_LE(hit, 5 + 16);
	EXPECT_EQ(pc->fxqueue.HasSource(ResRef("B5PSMTF")), nullptr);

	std::string reason;
	pc->SetBase(IE_LEVEL, 3);
	ASSERT_TRUE(Choose(*game, *pc, "B5POATV", &reason)) << reason;
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5PCVEN"))) << "Vow of Enmity";
	paladin.Forget({ "B5PLAYH", "B5PSMT1", "B5PSMT2", "B5PSMT3", "B5PSMTF", "B5PCVEN" });
}

TEST_F(Bg5eRealDataTest, DruidWildShapeAndCircle)
{
	Actor* pc = game->GetPC(0, false);
	const Remake druid(pc, DRUID, nullptr, 3);
	Features5e::GrantFeatures(*pc);
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("SPCL611"))) << "Wild Shape from level 2";
	EXPECT_EQ(Features5e::PoolMax(*pc, ResRef("WILDSHP")), 2);
	ASSERT_TRUE(Features5e::CanPay(*pc, ResRef("SPCL611")));
	Features5e::SpellReleased(*pc, ResRef("SPCL611"));
	Features5e::SpellReleased(*pc, ResRef("SPCL612"));
	EXPECT_FALSE(Features5e::CanPay(*pc, ResRef("SPCL613"))) << "two uses";
	core->ApplySpell(ResRef("B5SRDON"), pc, pc, 1);
	EXPECT_TRUE(Features5e::CanPay(*pc, ResRef("SPCL613"))) << "a short rest gives one back";
	auto choices = ChoicesOf(*pc);
	EXPECT_EQ(choices.count("PRIMORD"), 1u) << "a Primal Order at level 1";
	EXPECT_EQ(choices.count("CIRCLE"), 1u);
	std::string reason;
	ASSERT_TRUE(Choose(*game, *pc, "B5NCMON", &reason)) << reason;
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("SPCL643"))) << "the Moon's form";
	druid.Forget({ "SPCL611", "SPCL612", "SPCL613", "SPCL643" });
}

TEST_F(Bg5eRealDataTest, CompanionsGetTheirOrder)
{
	// 5ecomp.2da: a companion cleric or druid takes its Divine or Primal Order by itself; a player character picks
	Actor* pc = game->GetPC(0, false);
	const ieVariable name = pc->GetScriptName();
	{
		const Remake cleric(pc, CLERIC, nullptr, 1);
		pc->SetScriptName(ieVariable("Anomen"));
		Features5e::GrantFeatures(*pc);
		EXPECT_TRUE(pc->fxqueue.HasSource(ResRef("B5CDPRT"))) << "Anomen is a Protector";
		EXPECT_EQ(ChoicesOf(*pc).count("DIVORDER"), 0u) << "nothing left to pick";
		EXPECT_EQ(Features5e::GrantFeatures(*pc), 0) << "once";
	}
	{
		const Remake druid(pc, DRUID, nullptr, 1);
		pc->SetScriptName(ieVariable("Cernd"));
		Features5e::GrantFeatures(*pc);
		EXPECT_TRUE(pc->fxqueue.HasSource(ResRef("B5NOMAG"))) << "Cernd is a Magician";
		pc->fxqueue.RemoveAllEffects(ResRef("B5NOMAG"));
	}
	{
		const Remake cleric(pc, CLERIC, nullptr, 1);
		pc->SetScriptName(name.IsEmpty() ? ieVariable("Player1") : name);
		Features5e::GrantFeatures(*pc);
		EXPECT_FALSE(pc->fxqueue.HasSource(ResRef("B5CDPRT")));
		EXPECT_FALSE(pc->fxqueue.HasSource(ResRef("B5CDTHM")));
		EXPECT_EQ(ChoicesOf(*pc).count("DIVORDER"), 1u) << "the player chooses on the level-up window";
	}
	{
		// Wilson the bear (a companion since 2026-12-20; fighter, Grizzly Bear kit) is a Champion by himself
		const Remake bear(pc, FIGHTER, "GRIZZLY_BEAR", 9);
		pc->SetScriptName(ieVariable("WILSON"));
		Features5e::GrantFeatures(*pc);
		EXPECT_TRUE(pc->fxqueue.HasSource(ResRef("B5FACHM"))) << "Wilson is a Champion";
		EXPECT_EQ(ChoicesOf(*pc).count("FTRARCH"), 0u) << "no subclass left to pick";
	}
	pc->SetScriptName(name);
}

TEST_F(Bg5eRealDataTest, WizardArcaneRecoveryAndTradition)
{
	Actor* pc = nullptr;
	for (int slot = 0; slot < game->GetPartySize(false) && !pc; ++slot) {
		Actor* member = game->GetPC(slot, false);
		if (member->spellbook.GetMemorizedSpellsCount(IE_SPELL_TYPE_WIZARD, 0, false) > 0) pc = member;
	}
	if (!pc) GTEST_SKIP() << "no party member has a wizard spell memorised";
	const Remake wizard(pc, MAGE, nullptr, 6);
	EXPECT_EQ(Features5e::PoolMax(*pc, ResRef("ARCREC")), 1);
	// spend a 1st-level slot; Arcane Recovery brings it back on the short rest, once
	Spellbook& book = pc->spellbook;
	const int ready = book.ReadyCharges(IE_SPELL_TYPE_WIZARD, 0);
	ASSERT_GT(ready, 0);
	book.DepleteLevelCharge(IE_SPELL_TYPE_WIZARD, 0);
	EXPECT_EQ(book.ReadyCharges(IE_SPELL_TYPE_WIZARD, 0), ready - 1);
	core->ApplySpell(ResRef("B5SRDON"), pc, pc, 1);
	EXPECT_EQ(book.ReadyCharges(IE_SPELL_TYPE_WIZARD, 0), ready);
	EXPECT_EQ(Features5e::PoolLeft(*pc, ResRef("ARCREC")), 0);
	book.DepleteLevelCharge(IE_SPELL_TYPE_WIZARD, 0);
	core->ApplySpell(ResRef("B5SRDON"), pc, pc, 1);
	EXPECT_EQ(book.ReadyCharges(IE_SPELL_TYPE_WIZARD, 0), ready - 1) << "once per long rest";
	book.ChargeLevelOnce(IE_SPELL_TYPE_WIZARD, 0);
	std::string reason;
	ASSERT_TRUE(Choose(*game, *pc, "B5ASEVO", &reason)) << reason;
	EXPECT_TRUE(Rules().HasNamedState(*pc, "SCULPT_SPELLS"));
}

namespace {
	// the first of the game's wizard spells of a school (SPL PrimaryType: 2 conjuration, 4 enchantment, 6 invocation)
	ResRef WizardSpellOfSchool(int school)
	{
		for (int level = 1; level <= 9; ++level) {
			for (int index = 1; index <= 30; ++index) {
				const ResRef ref(fmt::format("SPWI{}{:02}", level, index));
				const Spell* spl = gamedata->GetSpell(ref, true);
				if (!spl) continue;
				const bool match = int(spl->PrimaryType) == school;
				gamedata->FreeSpell(spl, ref, false);
				if (match) return ref;
			}
		}
		return ResRef();
	}

	void ForgetInnates(Actor& actor, std::initializer_list<const char*> innates)
	{
		for (const char* innate : innates) {
			while (actor.spellbook.KnowSpell(ResRef(innate))) actor.spellbook.RemoveSpell(ResRef(innate));
		}
	}
}

// the 2014 schools beside the 2024 four (user decision 2026-12-18): each BG2 specialist kit is its own school, and
// the schools' features at wizard levels 3, 6, 10 and 14 (rules-spec 7e)
TEST_F(Bg5eRealDataTest, SpecialistKitsHaveTheirOwnSchool)
{
	Actor* pc = game->GetPC(0, false);
	const std::pair<const char*, const char*> kits[] = { { "CONJURER", "B5ASCON" }, { "ENCHANTER", "B5ASENC" }, { "NECROMANCER", "B5ASNEC" }, { "TRANSMUTER", "B5ASTRN" }, { "INVOKER", "B5ASEVO" } };
	for (const auto& kit : kits) {
		const Remake wizard(pc, MAGE, kit.first, 3);
		ASSERT_NE(pc->GetBase(IE_KIT), 0x4000u) << kit.first;
		EXPECT_TRUE(Features5e::GrantDue(*pc, ResRef(kit.second))) << kit.first;
		Features5e::GrantFeatures(*pc);
		EXPECT_TRUE(pc->fxqueue.HasSource(ResRef(kit.second))) << kit.first;
		// the school is the tradition: nothing left to choose
		EXPECT_FALSE(ChoicesOf(*pc).count("TRADITN")) << kit.first;
		ForgetInnates(*pc, { "B5ACMCJ", "B5AEHYP" });
	}
}

TEST_F(Bg5eRealDataTest, SchoolsOfConjurationEnchantmentAndNecromancy)
{
	Actor* pc = game->GetPC(0, false);
	Actor* other = game->GetPartySize(false) > 1 ? game->GetPC(1, false) : nullptr;
	{
		const Remake conjurer(pc, MAGE, "CONJURER", 14);
		Features5e::GrantFeatures(*pc);
		EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5ACMCJ"))) << "Minor Conjuration";
		EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5ACBTR"))) << "Benign Transposition";
		const Spell* transposition = gamedata->GetSpell(ResRef("B5ACBTR"), true);
		ASSERT_NE(transposition, nullptr) << "the tp2's copy of Dimension Door";
		EXPECT_EQ(transposition->SpellType, IE_SPL_INNATE);
		gamedata->FreeSpell(transposition, ResRef("B5ACBTR"), false);
		EXPECT_TRUE(Rules().HasNamedState(*pc, "FOCUSED_CONJURATION"));
		EXPECT_TRUE(Rules().HasNamedState(*pc, "DURABLE_SUMMONS"));
		// Focused Conjuration: concentration on a conjuration spell is not broken by damage, on others it is checked
		const ResRef conjuration = WizardSpellOfSchool(2);
		ASSERT_FALSE(conjuration.IsEmpty());
		pc->combat5e.concentration = conjuration;
		EXPECT_TRUE(Features5e::ConcentrationKept(*pc));
		Combat5e::ConcentrationCheck(*pc, 1000);
		EXPECT_EQ(pc->combat5e.concentration, conjuration) << "no save at all";
		pc->combat5e.concentration = WizardSpellOfSchool(6);
		EXPECT_FALSE(Features5e::ConcentrationKept(*pc));
		pc->combat5e.concentration = ResRef();
		// Durable Summons: 30 more hit points for whatever the conjurer summons
		if (other) {
			const ieDword maxHP = other->GetBase(IE_MAXHITPOINTS);
			const ieDword hp = other->GetBase(IE_HITPOINTS);
			Features5e::Summoned(*pc, *other);
			EXPECT_EQ(other->GetBase(IE_MAXHITPOINTS), maxHP + 30);
			EXPECT_EQ(other->GetBase(IE_HITPOINTS), hp + 30);
			other->SetBase(IE_MAXHITPOINTS, maxHP);
			other->SetBase(IE_HITPOINTS, hp);
		}
		ForgetInnates(*pc, { "B5ACMCJ", "B5ACBTR" });
	}
	{
		const Remake enchanter(pc, MAGE, "ENCHANTER", 14);
		Features5e::GrantFeatures(*pc);
		EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5AEHYP"))) << "Hypnotic Gaze";
		EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5AEICH"))) << "Instinctive Charm";
		EXPECT_TRUE(Rules().HasNamedState(*pc, "SPLIT_ENCHANTMENT"));
		EXPECT_EQ(Rules().GetSpell(ResRef("B5AEICH"))->action, FifthEditionRules::SpellRules::Action::Bonus);
		ForgetInnates(*pc, { "B5AEHYP", "B5AEICH" });
	}
	{
		const Remake necromancer(pc, MAGE, "NECROMANCER", 14);
		const bool knewAnimateDead = pc->spellbook.KnowSpell(ResRef("SPWI501"));
		Features5e::GrantFeatures(*pc);
		EXPECT_TRUE(Rules().HasNamedState(*pc, "GRIM_HARVEST"));
		EXPECT_TRUE(Rules().HasNamedState(*pc, "UNDEAD_THRALLS"));
		EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("SPWI501"))) << "Undead Thralls: Animate Dead";
		EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5ANCMU"))) << "Command Undead";
		// Grim Harvest: a 1st-level spell's kill heals twice its level, once a round
		if (other) {
			const ieDword hp = pc->GetBase(IE_HITPOINTS);
			pc->NewBase(IE_HITPOINTS, 1, MOD_ABSOLUTE);
			const int low = int(pc->GetStat(IE_HITPOINTS));
			const int maxHP = int(pc->GetStat(IE_MAXHITPOINTS));
			const ResRef evocation = WizardSpellOfSchool(6);
			const Spell* spl = gamedata->GetSpell(evocation, true);
			ASSERT_NE(spl, nullptr);
			const int level = std::max(1, int(spl->SpellLevel));
			gamedata->FreeSpell(spl, evocation, false);
			Features5e::SpellKill(*pc, *other, evocation);
			EXPECT_EQ(int(pc->GetStat(IE_HITPOINTS)), std::min(low + 2 * level, maxHP)) << evocation.c_str();
			Features5e::SpellKill(*pc, *other, evocation);
			EXPECT_EQ(int(pc->GetStat(IE_HITPOINTS)), std::min(low + 2 * level, maxHP)) << "once a round";
			pc->SetBase(IE_HITPOINTS, hp);
		}
		if (!knewAnimateDead) pc->spellbook.RemoveSpell(ResRef("SPWI501"));
		ForgetInnates(*pc, { "B5ANCMU" });
	}
}

TEST_F(Bg5eRealDataTest, TransmutersStoneIsMadeChosenAndUsedUp)
{
	Actor* pc = game->GetPC(0, false);
	EXPECT_EQ(Rules().stones.size(), 32u) << "5estone.2da: 4 forms x 8 benefits";
	{
		// only a transmuter chooses a stone
		const Remake evoker(pc, MAGE, "INVOKER", 14);
		Features5e::GrantFeatures(*pc);
		EXPECT_FALSE(ChoicesOf(*pc).count("TSFORM"));
		ForgetInnates(*pc, { "B5AAWRD" });
	}
	const Remake transmuter(pc, MAGE, "TRANSMUTER", 5);
	Features5e::GrantFeatures(*pc);
	EXPECT_FALSE(ChoicesOf(*pc).count("TSFORM")) << "from wizard level 6";
	pc->SetBase(IE_LEVEL, 14);
	Features5e::GrantFeatures(*pc);
	auto choices = ChoicesOf(*pc);
	ASSERT_TRUE(choices.count("TSFORM"));
	ASSERT_TRUE(choices.count("TSBENE"));
	EXPECT_EQ(choices["TSFORM"].options.size(), 4u);
	EXPECT_EQ(choices["TSBENE"].options.size(), 8u);
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5ATMKS")));
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5ATSHP"))) << "Shapechanger";
	EXPECT_EQ(Features5e::PoolMax(*pc, ResRef("SHAPECHG")), 1);
	EXPECT_FALSE(Features5e::CanPay(*pc, ResRef("B5ATPAN"))) << "no stone yet";

	// a ring of fire resistance
	std::string reason;
	ASSERT_TRUE(Choose(*game, *pc, "B5ATFRG", &reason)) << reason;
	EXPECT_EQ(Features5e::StoneOf(*pc), nullptr);
	ASSERT_TRUE(Choose(*game, *pc, "B5ATBFI", &reason)) << reason;
	ASSERT_NE(Features5e::StoneOf(*pc), nullptr);
	EXPECT_EQ(Features5e::StoneOf(*pc)->item, ResRef("B5TSRFI"));
	EXPECT_TRUE(pc->inventory.HasItem(ResRef("B5TSRFI"), 0));
	EXPECT_TRUE(Features5e::StoneCarried(*pc));
	EXPECT_FALSE(Choose(*game, *pc, "B5ATBCO", &reason)) << "one benefit";
	EXPECT_FALSE(Features5e::MakeStone(*pc)) << "one stone";
	EXPECT_EQ(pc->inventory.CountItems(ResRef("B5TSRFI"), false), 1);
	// an item of the game: its name and its equipping effect
	const Item* ring = gamedata->GetItem(ResRef("B5TSRFI"), true);
	ASSERT_NE(ring, nullptr);
	EXPECT_EQ(ring->ItemType, 10u);
	ASSERT_EQ(ring->equipping_features.size(), 1u);
	EXPECT_EQ(ring->equipping_features[0]->Opcode, 30u);
	EXPECT_EQ(ring->equipping_features[0]->Parameter1, 50u);
	gamedata->FreeItem(ring, ResRef("B5TSRFI"), false);

	// made anew: the ring is gone wherever it is, the form and the benefit are chosen again
	Features5e::SpellReleased(*pc, ResRef("B5ATMKS"));
	EXPECT_FALSE(pc->inventory.HasItem(ResRef("B5TSRFI"), 0));
	EXPECT_EQ(Features5e::StoneOf(*pc), nullptr);
	choices = ChoicesOf(*pc);
	EXPECT_TRUE(choices.count("TSFORM") && choices.count("TSBENE"));
	ASSERT_TRUE(Choose(*game, *pc, "B5ATFAM", &reason)) << reason;
	ASSERT_TRUE(Choose(*game, *pc, "B5ATBCN", &reason)) << reason;
	EXPECT_TRUE(pc->inventory.HasItem(ResRef("B5TSACN"), 0)) << "an amulet of Constitution";

	// the stone of Constitution's state: proficiency in Constitution (death) saves while worn
	const int before = Rules().SaveModifier(*pc, 2);
	static EffectRef fx_set_state_ref = { "State:Set", -1 };
	auto fx = EffectQueue::CreateEffect(fx_set_state_ref, 0, ieDword(Rules().namedStates.at("SAVE_PROF_CON")), FX_DURATION_INSTANT_LIMITED);
	ASSERT_TRUE(fx);
	fx->IsVariable = 1;
	fx->Duration = 60;
	core->ApplyEffect(std::move(fx), pc, pc);
	EXPECT_EQ(Rules().SaveModifier(*pc, 2), before + FifthEditionRules::ProficiencyBonus(Rules().ProficiencyLevel(*pc)));
	pc->fxqueue.RemoveAllEffectsWithParam(fx_set_state_ref, ieDword(Rules().namedStates.at("SAVE_PROF_CON")));
	pc->RefreshEffects();

	// Master Transmuter uses the stone up
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5ATPAN")));
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5ATRLF")));
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5ATMTR")));
	EXPECT_TRUE(Features5e::CanPay(*pc, ResRef("B5ATPAN")));
	Features5e::SpellReleased(*pc, ResRef("B5ATPAN"));
	EXPECT_FALSE(pc->inventory.HasItem(ResRef("B5TSACN"), 0));
	EXPECT_FALSE(Features5e::CanPay(*pc, ResRef("B5ATRLF")));
	ForgetInnates(*pc, { "B5ATMKS", "B5ATSHP", "B5ATPAN", "B5ATRLF", "B5ATMTR" });
}

// each Transmuter's Stone belongs to its maker (a tag in its charge counters): two wizards of the same form and benefit
// keep one each, a wizard remaking its own destroys only that one, anyone may carry it, and saves keep the tag
TEST_F(Bg5eRealDataTest, TransmutersStonesBelongToTheirWizards)
{
	ASSERT_GE(game->GetPartySize(false), 2);
	Actor* first = game->GetPC(0, false);
	Actor* second = game->GetPC(1, false);
	const ieVariable firstName = first->GetScriptName();
	const ieVariable secondName = second->GetScriptName();
	first->SetScriptName("TSTONE1");
	second->SetScriptName("TSTONE2");
	EXPECT_NE(Features5e::StoneMaker(*first), Features5e::StoneMaker(*second));
	EXPECT_NE(Features5e::StoneMaker(*first), 0u);
	{
		const Remake one(first, MAGE, "TRANSMUTER", 14);
		const Remake two(second, MAGE, "TRANSMUTER", 14);
		Features5e::GrantFeatures(*first);
		Features5e::GrantFeatures(*second);
		std::string reason;
		// the same ring of fire resistance for both
		for (Actor* wizard : { first, second }) {
			ASSERT_TRUE(Choose(*game, *wizard, "B5ATFRG", &reason)) << reason;
			ASSERT_TRUE(Choose(*game, *wizard, "B5ATBFI", &reason)) << reason;
		}
		const ResRef ring("B5TSRFI");
		auto tagOf = [&ring](const Actor& pc) {
			for (int i = 0; i < pc.inventory.GetSlotCount(); ++i) {
				const CREItem* item = pc.inventory.GetSlotItem(unsigned(i));
				if (item && item->ItemResRef == ring) return Features5e::StoneTag(*item);
			}
			return 0u;
		};
		EXPECT_EQ(first->inventory.CountItems(ring, false), 1);
		EXPECT_EQ(second->inventory.CountItems(ring, false), 1) << "the second wizard's own, though the first's exists";
		// each stone made is a new generation of its maker's (the global B5ST<maker hash>), tagged for it
		EXPECT_EQ(tagOf(*first), Features5e::StoneTagNow(Features5e::StoneMaker(*first)));
		EXPECT_EQ(tagOf(*second), Features5e::StoneTagNow(Features5e::StoneMaker(*second)));
		EXPECT_NE(tagOf(*first), 0u);
		EXPECT_TRUE(Features5e::StoneCarried(*first));
		EXPECT_TRUE(Features5e::StoneCarried(*second));

		// the tag is kept by a save and a load (the creature file) and by sanitising an item as it is loaded
		{
			auto writer = GetImporter<ActorMgr>(IE_CRE_CLASS_ID);
			ASSERT_NE(writer, nullptr);
			const char* tmp = getenv("TMPDIR");
			const path_t dir = PathJoin(tmp && *tmp ? tmp : "/tmp", fmt::format("bg5e-stone-{}", getpid()));
			ASSERT_TRUE(MakeDirectories(dir));
			const path_t file = PathJoin(dir, "B5STONE.chr");
			{
				FileStream out;
				ASSERT_TRUE(out.Create(dir, "B5STONE", IE_CHR_CLASS_ID));
				ASSERT_GE(writer->PutActor(&out, first, true), 0);
			}
			auto reader = GetImporter<ActorMgr>(IE_CRE_CLASS_ID, FileStream::OpenFile(file));
			ASSERT_NE(reader, nullptr);
			Actor* loaded = reader->GetActor(0);
			ASSERT_NE(loaded, nullptr);
			EXPECT_EQ(tagOf(*loaded), Features5e::StoneTagNow(Features5e::StoneMaker(*first))) << "a saved game keeps the tag";
			delete loaded;
			std::remove(file.c_str());
			rmdir(dir.c_str());
		}
		CREItem sanitised;
		ASSERT_TRUE(CreateItemCore(&sanitised, ring, 0, 0, 0));
		sanitised.Usages[1] = 0x1234;
		sanitised.Usages[2] = 0x5678;
		core->SanitizeItem(&sanitised);
		EXPECT_EQ(Features5e::StoneTag(sanitised), 0x56781234u);

		// the first wizard makes its stone anew: only its own goes
		Features5e::SpellReleased(*first, ResRef("B5ATMKS"));
		EXPECT_EQ(first->inventory.CountItems(ring, false), 0);
		EXPECT_EQ(second->inventory.CountItems(ring, false), 1) << "the other wizard's stone stays";
		EXPECT_TRUE(Features5e::StoneCarried(*second));
		EXPECT_FALSE(Features5e::StoneCarried(*first));
		// and chosen again, it is the first's own again, whatever the second's carries
		ASSERT_TRUE(Choose(*game, *first, "B5ATFRG", &reason)) << reason;
		ASSERT_TRUE(Choose(*game, *first, "B5ATBFI", &reason)) << reason;
		EXPECT_EQ(first->inventory.CountItems(ring, false), 1);
		EXPECT_EQ(second->inventory.CountItems(ring, false), 1);

		// a stone is its maker's wherever it is carried (anyone may wear it): the second wizard's, handed to the first,
		// is the one the second's remaking destroys
		for (int i = 0; i < second->inventory.GetSlotCount(); ++i) {
			const CREItem* item = second->inventory.GetSlotItem(unsigned(i));
			if (!item || item->ItemResRef != ring) continue;
			CREItem* moved = second->inventory.RemoveItem(unsigned(i));
			ASSERT_NE(moved, nullptr);
			ASSERT_EQ(first->inventory.AddSlotItem(moved, SLOT_ONLYINVENTORY), ASI_SUCCESS);
			break;
		}
		EXPECT_EQ(first->inventory.CountItems(ring, false), 2);
		EXPECT_TRUE(Features5e::StoneCarried(*second)) << "carried by the other wizard";
		Features5e::SpellReleased(*second, ResRef("B5ATMKS"));
		EXPECT_EQ(second->inventory.CountItems(ring, false), 0);
		EXPECT_EQ(first->inventory.CountItems(ring, false), 1) << "the first's own stays";
		EXPECT_EQ(tagOf(*first), Features5e::StoneTagNow(Features5e::StoneMaker(*first)));

		// an out-of-date stone of the first's lying where the party left it (an area kept in the saved game, loaded
		// again: here a pile of the current area) goes once the game settles the stones; the current one stays
		{
			const uint32_t maker = Features5e::StoneMaker(*first);
			ASSERT_GE(Features5e::StoneGeneration(maker), 3u);
			auto* old = new CREItem();
			ASSERT_TRUE(CreateItemCore(old, ring, 0, 0, 0));
			const uint32_t oldTag = Features5e::StoneTagFor(maker, Features5e::StoneGeneration(maker) - 1);
			old->Usages[1] = ieWord(oldTag & 0xffff);
			old->Usages[2] = ieWord(oldTag >> 16);
			ASSERT_FALSE(Features5e::StoneIsMakers(*old, maker));
			ASSERT_TRUE(Features5e::StoneIsMakersAny(*old, maker));
			Map* map = game->GetCurrentArea();
			ASSERT_NE(map, nullptr);
			map->AddItemToLocation(first->Pos, old);
			Container* pile = map->GetPile(first->Pos);
			ASSERT_NE(pile, nullptr);
			ASSERT_EQ(pile->inventory.CountItems(ring, false), 1);
			EXPECT_EQ(Features5e::SettleStones(*game, true), 1);
			EXPECT_EQ(pile->inventory.CountItems(ring, false), 0);
			EXPECT_EQ(first->inventory.CountItems(ring, false), 1) << "the current stone stays";
		}
		ForgetInnates(*first, { "B5ATMKS", "B5ATSHP", "B5ATPAN", "B5ATRLF", "B5ATMTR" });
		ForgetInnates(*second, { "B5ATMKS", "B5ATSHP", "B5ATPAN", "B5ATRLF", "B5ATMTR" });
		Features5e::ForgetStone(*first);
		Features5e::ForgetStone(*second);
	}
	first->SetScriptName(firstName);
	second->SetScriptName(secondName);
}

TEST_F(Bg5eRealDataTest, FighterIndomitableAndArchetype)
{
	Actor* pc = game->GetPC(0, false);
	const Remake fighter(pc, FIGHTER, nullptr, 9);
	EXPECT_EQ(Features5e::PoolMax(*pc, ResRef("INDOMIT")), 1);
	int bonus = 0;
	EXPECT_TRUE(Features5e::RerollSave(*pc, bonus));
	EXPECT_EQ(bonus, 9);
	EXPECT_FALSE(Features5e::RerollSave(*pc, bonus));
	std::string reason;
	ASSERT_TRUE(Choose(*game, *pc, "B5FABTM", &reason)) << reason;
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("B5FMTRP"))) << "maneuvers";
	EXPECT_EQ(Features5e::PoolMax(*pc, ResRef("SUPERIOR")), 5) << "superiority dice with the subclass";
	fighter.Forget({ "B5FMTRP", "B5FMMEN", "B5FMPSH" });
}

// DISPEL_5E (rules-spec 6.7): the game's Dispel Magic ends the removed protections enemies still cast (5espells.2da
// DISPEL) at its slot level, upcast included, through the protections themselves
TEST_F(Bg5eRealDataTest, DispelMagicEndsTheRemovedProtections)
{
	ASSERT_TRUE(Rules().dispel5e);
	for (const char* ref : { "SPWI701", "SPWI602", "SPWI406", "SPWI318", "SPWI902", "SPPR701" }) {
		const auto* rules = Rules().GetSpell(ResRef(ref));
		ASSERT_NE(rules, nullptr) << ref;
		EXPECT_TRUE(rules->dispel) << ref;
	}
	if (game->GetPartySize(false) < 2) GTEST_SKIP() << "the save needs two party members";
	Actor* caster = game->GetPC(0, false);
	Actor* target = game->GetPC(1, false);
	auto active = [target](const char* ref) {
		int count = 0;
		auto it = target->fxqueue.GetFirstEffect();
		while (const Effect* fx = target->fxqueue.GetNextEffect(it)) {
			// the protection's timed effects (not a permanent glow the spell leaves)
			if (fx->SourceRef == ResRef(ref) && fx->TimingMode == FX_DURATION_ABSOLUTE) ++count;
		}
		return count;
	};
	// Dispel Magic's effects, as its projectile carries them: a dispel of its slot level
	const ResRef dispelRef("SPWI302");
	Spell* dispel = const_cast<Spell*>(gamedata->GetSpell(dispelRef, false)); // GetEffectBlock isn't const
	ASSERT_NE(dispel, nullptr);
	auto cast = [&](int levels) {
		caster->combat5e.upcastSpell = levels ? dispelRef : ResRef();
		caster->combat5e.upcastLevels = uint8_t(levels);
		Projectile projectile;
		projectile.SetEffects(dispel->GetEffectBlock(caster, caster->Pos, 0, 5));
		Combat5e::ModifySpellProjectile(*caster, dispelRef, projectile, target->GetGlobalID());
		caster->combat5e.upcastSpell = ResRef();
		caster->combat5e.upcastLevels = 0;
		int level = -1;
		auto it = projectile.GetEffects().GetFirstEffect();
		while (const Effect* fx = projectile.GetEffects().GetNextEffect(it)) {
			if (Combat5e::IsSpellDispel(*fx)) level = int(fx->SpellLevel);
		}
		EXPECT_TRUE(Combat5e::HasSpellDispel(projectile.GetEffects()));
		EXPECT_EQ(level, 3 + levels) << "a dispel of its slot level";
		EffectQueue effects = projectile.GetEffects();
		core->ApplyEffectQueue(&effects, target, caster);
	};

	// Minor Spell Deflection (level 3 in BG) ends to a 3rd-level Dispel Magic
	core->ApplySpell(ResRef("SPWI318"), target, target, 10);
	ASSERT_GT(active("SPWI318"), 0);
	cast(0);
	EXPECT_EQ(active("SPWI318"), 0) << "a protection of the dispel's level or lower ends";
	// Spell Turning (7th) answers its own: the dispel reaches the target through it, and a 7th-level slot ends it
	core->ApplySpell(ResRef("SPWI701"), target, target, 14);
	ASSERT_GT(active("SPWI701"), 0);
	cast(4);
	EXPECT_EQ(active("SPWI701"), 0) << "upcast to 7th level";
	// a 3rd-level Dispel against Spell Turning needs d20 + the caster's modifier >= 17: a few casts end it
	core->ApplySpell(ResRef("SPWI701"), target, target, 14);
	int casts = 0;
	while (active("SPWI701") && casts < 60) {
		cast(0);
		++casts;
	}
	EXPECT_EQ(active("SPWI701"), 0) << "ended by a check";
	EXPECT_GT(casts, 0);
	gamedata->FreeSpell(dispel, dispelRef, false);
	target->fxqueue.RemoveExpiredEffects(0);
}

// DISPEL_5E (rules-spec 6.7): 5e Dispel Magic ends any spell, so every player spell has a DISPEL row, the stragglers
// the game made undispellable included; a high enough dispel ends their timed effects
TEST_F(Bg5eRealDataTest, DispelMagicEndsEverySpell)
{
	ASSERT_TRUE(Rules().dispel5e);
	if (game->GetPartySize(false) < 2) GTEST_SKIP() << "the save needs two party members";
	Actor* caster = game->GetPC(0, false);
	Actor* target = game->GetPC(1, false);
	const ResRef dispelRef("SPWI302");
	Spell* dispel = const_cast<Spell*>(gamedata->GetSpell(dispelRef, false)); // GetEffectBlock isn't const
	ASSERT_NE(dispel, nullptr);
	auto timed = [target](const ResRef& ref) {
		int count = 0;
		auto it = target->fxqueue.GetFirstEffect();
		while (const Effect* fx = target->fxqueue.GetNextEffect(it)) {
			if (fx->SourceRef == ref && fx->TimingMode == FX_DURATION_ABSOLUTE) ++count;
		}
		return count;
	};
	int checked = 0;
	for (const char* name : { "SPWI311", "SPPR403", "SPWI114", "SPWI308", "SPPR508" }) {
		const ResRef ref(name);
		const auto* rules = Rules().GetSpell(ref);
		ASSERT_NE(rules, nullptr) << name;
		EXPECT_TRUE(rules->dispel) << name;
		// the spell's timed effects alone (no damage to the party member), as a cast leaves them
		Spell* spell = const_cast<Spell*>(gamedata->GetSpell(ref, false));
		ASSERT_NE(spell, nullptr) << name;
		EffectQueue block = spell->GetEffectBlock(caster, target->Pos, 0, 10);
		EffectQueue lasting;
		auto it = block.GetFirstEffect();
		while (const Effect* fx = block.GetNextEffect(it)) {
			if (fx->TimingMode != FX_DURATION_INSTANT_LIMITED && fx->TimingMode != FX_DURATION_INSTANT_LIMITED_TICKS) continue;
			auto copy = std::make_unique<Effect>(*fx);
			copy->SourceRef = ref;
			copy->Target = FX_TARGET_PRESET;
			lasting.AddEffect(std::move(copy));
		}
		gamedata->FreeSpell(spell, ref, false);
		core->ApplyEffectQueue(&lasting, target, caster);
		if (!timed(ref)) continue; // nothing lasting on a party member
		++checked;
		// a 9th-level Dispel Magic: no check
		caster->combat5e.upcastSpell = dispelRef;
		caster->combat5e.upcastLevels = 6;
		Projectile projectile;
		projectile.SetEffects(dispel->GetEffectBlock(caster, caster->Pos, 0, 17));
		Combat5e::ModifySpellProjectile(*caster, dispelRef, projectile, target->GetGlobalID());
		caster->combat5e.upcastSpell = ResRef();
		caster->combat5e.upcastLevels = 0;
		EffectQueue effects = projectile.GetEffects();
		core->ApplyEffectQueue(&effects, target, caster);
		EXPECT_EQ(timed(ref), 0) << name << ": dispelled";
		target->fxqueue.RemoveExpiredEffects(0);
	}
	EXPECT_GT(checked, 0) << "the stragglers leave timed effects";
	gamedata->FreeSpell(dispel, dispelRef, false);
}

// FREE_PREPARATION (rules-spec 6.3): a prepared caster of the save keeps a hotlist as long as its slots, swaps it any
// time through the Prepare5e command, and casts from the shared pool of slots of each level
TEST_F(Bg5eRealDataTest, PreparedCastersSwapTheirHotlistFreely)
{
	ASSERT_TRUE(Rules().freePreparation);
	// the party's prepared casters: their saved memorisations became a hotlist (no duplicates, no more than the slots)
	Actor* caster = nullptr;
	int type = -1;
	unsigned int level = 0;
	for (int slot = 0; slot < game->GetPartySize(false); ++slot) {
		Actor* pc = game->GetPC(slot, false);
		for (int book : { IE_SPELL_TYPE_WIZARD, IE_SPELL_TYPE_PRIEST }) {
			if (!pc->spellbook.FreePrepared(book)) continue;
			for (unsigned int l = 0; l < pc->spellbook.GetSpellLevelCount(book); ++l) {
				const CRESpellMemorization* sm = pc->spellbook.GetSpellMemorization(book, l);
				std::set<ResRef> unique;
				for (const auto& ms : sm->memorizedSpells) {
					EXPECT_TRUE(unique.insert(ms->SpellResRef).second) << "one entry a spell";
				}
				EXPECT_LE(int(sm->memorizedSpells.size()), pc->spellbook.SlotTotal(book, l));
				EXPECT_EQ(pc->spellbook.ReadyCharges(book, l), pc->spellbook.SlotTotal(book, l) - pc->spellbook.SpentSlots(book, l));
				if (!caster && pc->spellbook.SlotTotal(book, l) > 0 && pc->spellbook.GetKnownSpellsCount(book, l) > unsigned(pc->spellbook.SlotTotal(book, l))) {
					caster = pc;
					type = book;
					level = l;
				}
			}
		}
	}
	// none in the save: a party member's wizard book given two 1st-level slots and the game's 1st-level spells
	std::vector<ResRef> added;
	int savedSlots = -1;
	if (!caster) {
		for (int slot = 0; slot < game->GetPartySize(false) && !caster; ++slot) {
			Actor* pc = game->GetPC(slot, false);
			if (pc->spellbook.FreePrepared(IE_SPELL_TYPE_WIZARD)) caster = pc;
		}
		if (!caster) GTEST_SKIP() << "no party member with a wizard book that prepares";
		type = IE_SPELL_TYPE_WIZARD;
		level = 0;
		savedSlots = caster->spellbook.GetMemorizableSpellsCount(type, level, false);
		caster->spellbook.SetMemorizableSpellsCount(2, type, level, false);
		for (const char* name : { "SPWI101", "SPWI103", "SPWI104", "SPWI105", "SPWI106", "SPWI107", "SPWI110", "SPWI112" }) {
			const ResRef ref(name);
			if (caster->spellbook.KnowSpell(ref) || Rules().SpellRemoved(ref)) continue;
			auto known = MakeHolder<CREKnownSpell>();
			known->SpellResRef = ref;
			known->Level = 0;
			known->Type = ieWord(type);
			caster->spellbook.GetSpellMemorization(type, level)->knownSpells.push_back(known);
			added.push_back(ref);
		}
	}
	Spellbook& book = caster->spellbook;
	const int total = book.SlotTotal(type, level);
	CRESpellMemorization* sm = book.GetSpellMemorization(type, level);
	const std::vector<Holder<CREMemorizedSpell>> saved = sm->memorizedSpells;
	const int spent = book.SpentSlots(type, level);

	Command prepare(CommandVerb::Prepare5e);
	prepare.actors.push_back(caster->GetGlobalID());
	prepare.seat = uint8_t(game->GetCommandQueue().hostSeat + 1); // checked as the server checks a peer's
	auto send = [&](const ResRef& spell, bool on) {
		prepare.resref = spell;
		prepare.ints = { type, int(level), on ? 1 : 0, 0 };
		std::string reason;
		if (!CheckPeerCommand(*game, prepare, &reason)) return false;
		return ApplyCommand(*game, prepare);
	};
	// empty the hotlist, then fill it from the known spells: free, the pool untouched
	while (!sm->memorizedSpells.empty()) {
		ASSERT_TRUE(send(sm->memorizedSpells.front()->SpellResRef, false));
	}
	std::vector<ResRef> known;
	for (unsigned int i = 0; i < book.GetKnownSpellsCount(type, level); ++i) {
		const ResRef ref = book.GetKnownSpell(type, level, i)->SpellResRef;
		if (!Rules().SpellRemoved(ref) && std::find(known.begin(), known.end(), ref) == known.end()) known.push_back(ref);
	}
	ASSERT_GT(int(known.size()), total);
	for (int i = 0; i < total; ++i) {
		EXPECT_TRUE(send(known[i], true)) << known[i].c_str();
	}
	EXPECT_EQ(int(sm->memorizedSpells.size()), total);
	EXPECT_FALSE(send(known[total], true)) << "never more than the slots";
	EXPECT_FALSE(send(known[0], true)) << "already prepared";
	EXPECT_FALSE(send(ResRef("SPWI999"), true)) << "not a known spell";
	EXPECT_EQ(book.SpentSlots(type, level), spent) << "preparing spends no slot";
	// swap one: the pool stays
	EXPECT_TRUE(send(known[0], false));
	EXPECT_TRUE(send(known[total], true));
	EXPECT_EQ(book.SpentSlots(type, level), spent);
	// a peer that doesn't command the caster can't
	Command stranger = prepare;
	stranger.actors[0] = 0xdead;
	EXPECT_FALSE(CheckPeerCommand(*game, stranger));

	// the hotlist back as the save had it
	while (!sm->memorizedSpells.empty()) book.Unprepare(type, level, sm->memorizedSpells.front()->SpellResRef);
	sm->memorizedSpells = saved;
	auto& knownSpells = sm->knownSpells;
	knownSpells.erase(std::remove_if(knownSpells.begin(), knownSpells.end(),
					 [&added](const auto& known) { return std::find(added.begin(), added.end(), known->SpellResRef) != added.end(); }),
			  knownSpells.end());
	if (savedSlots >= 0) book.SetMemorizableSpellsCount(savedSlots, type, level, false);
	book.ClearSpellInfo();
}

// Hit points (the mod's rules-spec 3.4, fork/5e/README.md "Hit points"): every SoA and ToB companion's join file in
// BG2:EE as the game shows it, in the area and in the party: the class's 5e hit dice and CON at every level (the
// file leaves CON out, the engine adds it), at full health; its creature file (a saved game's) keeps the HP. Their
// class levels follow the fork's rules for their XP (rules-spec 7.4, 2026-12-19), with the proficiency, THAC0 and spell
// slots of those levels, and no level-up due; BG2:EE's prologue and dream Imoen ("Imoen", not "Imoen2"), Hexxat as
// Clara, the tutorial's party and Wilson the bear (2026-12-20) are companions too. A dual-class splits its character
// level in its file's proportion of old to new class (2026-12-20)
TEST_F(Bg5eRealDataTest, CompanionsHaveTheir5eHitPoints)
{
	struct CompanionHp {
		const char* resref;
		int maxHp;
		int items = 0;
		std::array<int, 3> levels {};
		const char* slots = "";
	};
	// the companions' levels before 2026-12-19 split a multiclass's XP evenly ("was"), and HP followed ("before")
	// clang-format off
	static const std::vector<CompanionHp> companions {
		// SoA
		{ "AERIE", 45, 0, { 6, 6, 0 }, "P433 W433" }, // C/M 6/6, XP 800000, CON 9, was 10/10 (before: 73)
		{ "ANOMEN7", 79, 0, { 3, 6, 0 }, "P433" }, // F/C dual 3/6, XP 225000, CON 16, was 7/2 (2026-12-19), 7/9 (before: 139)
		{ "CERND10", 51, 0, { 8, 0, 0 }, "P4332" }, // Druid 8, XP 161000, CON 13
		{ "EDWIN7", 58, 0, { 8, 0, 0 }, "W4332" }, // Mage 8, XP 161000, CON 16
		{ "HAER10", 35, 0, { 8, 0, 0 }, "W4332" }, // Bard 8, XP 161000, CON 9
		{ "IMOEN10", 55, 0, { 4, 3, 0 }, "W43" }, // M/T dual 4/3, XP 95000, CON 16, was 1/6 (2026-12-19; a monster before)
		{ "IMOEN6", 62, 0, { 5, 3, 0 }, "W432" }, // M/T dual 5/3, XP 161000, CON 16, was 2/6 (2026-12-19; a monster before)
		{ "IMOENDRM", 67, 0, { 8, 0, 0 }, "" }, // Thief 8, XP 161000, CON 16 (a monster before)
		{ "IMOEN211", 76, 0, { 7, 3, 0 }, "W4331" }, // M/T dual 7/3, XP 400000, CON 16, was 3/7 (2026-12-19), 10/7 (before: 129)
		{ "JAHEIR7", 72, 0, { 4, 4, 0 }, "P43" }, // F/D 4/4, XP 90000, CON 17, was 6/6 (before: 106)
		{ "JAN8", 54, 0, { 4, 4, 0 }, "W43" }, // M/T 4/4, XP 161000, CON 15, was 7/7 (before: 93)
		{ "KELDOR8", 76, 0, { 8, 0, 0 }, "P43" }, // Paladin 8, XP 161000, CON 17
		{ "KORGAN8", 84, 0, { 8, 0, 0 }, "" }, // Fighter 8, XP 161000, CON 19
		{ "MAZZY8", 76, 0, { 8, 0, 0 }, "" }, // Fighter 8, XP 161000, CON 16
		{ "MINSC7", 67, 0, { 7, 0, 0 }, "P43" }, // Ranger 7, XP 90000, CON 16
		{ "NALIA8", 61, 0, { 6, 2, 0 }, "W433" }, // M/T dual 6/2, XP 161000, CON 16, was 4/4 (2026-12-19), 8/4 (before: 91)
		{ "VALYG8", 76, 0, { 8, 0, 0 }, "P43" }, // Ranger 8, XP 161000, CON 16
		{ "WILSON9", 94, 0, { 9, 0, 0 }, "" }, // Fighter 9 (the bear), XP 250000, CON 18 (a monster before: 129)
		{ "VICONI6", 35, 0, { 8, 0, 0 }, "P4332" }, // Cleric 8, XP 161000, CON 8
		{ "YOSHI7", 67, 0, { 8, 0, 0 }, "" }, // Thief 8, XP 160000, CON 16
		{ "DORN8", 68, 0, { 8, 0, 0 }, "P43" }, // Paladin 8, XP 161000, CON 14
		{ "NEERA8", 50, 0, { 8, 0, 0 }, "W4332" }, // Mage 8, XP 161000, CON 14
		{ "OHHFAK8", 52, 0, { 7, 0, 0 }, "" }, // Thief 7, XP 90000, CON 14 (a monster before)
		{ "OHHEX8", 52, 0, { 7, 0, 0 }, "" }, // Thief 7, XP 90000, CON 14
		{ "RASAAD8", 59, 0, { 8, 0, 0 }, "" }, // Monk 8, XP 161000, CON 14
		{ "TTIMOEN", 55, 0, { 4, 3, 0 }, "W43" }, // M/T dual 4/3, XP 90000, CON 16, was 1/6 (2026-12-19; a monster before)
		{ "TTJAHIER", 55, 0, { 3, 3, 0 }, "P42" }, // F/D 3/3, XP 61000, CON 17 (a monster before)
		{ "TTMINSC", 58, 0, { 6, 0, 0 }, "P42" }, // Ranger 6, XP 36293, CON 16 (a monster before)
		{ "TTBRAN", 31, 0, { 4, 0, 0 }, "P43" }, // Cleric 4, XP 14045, CON 15 (a monster before)
		{ "TTXAN", 14, 0, { 6, 0, 0 }, "W433" }, // Mage 6, XP 41549, CON 7 (a monster before)
		// ToB
		{ "AERIE12", 59, 0, { 8, 8, 0 }, "P4332 W4332" }, // C/M 8/8, XP 2500000, CON 9, was 13/13 (before: 94)
		{ "ANOMEN12", 137, 0, { 5, 11, 0 }, "P433321" }, // F/C dual 5/11, XP 2500000, CON 16, was 7/9 (2026-12-19), 7/16 (before: 195)
		{ "CERND14", 99, 0, { 16, 0, 0 }, "P4333211" }, // Druid 16, XP 2500000, CON 13
		{ "EDWIN15", 114, 0, { 16, 0, 0 }, "W43332111" }, // Mage 16, XP 2500000, CON 16
		{ "HAER19", 67, 0, { 16, 0, 0 }, "W43332111" }, // Bard 16, XP 2500000, CON 9
		{ "IMOEN15", 120, 0, { 11, 5, 0 }, "W433321" }, // M/T dual 11/5, XP 2500000, CON 16, was 9/7 (2026-12-19), 16/7 (before: 171)
		{ "JAHEI14", 140, 0, { 8, 8, 0 }, "P4332" }, // F/D 8/8, XP 2500000, CON 17, was 13/13 (before: 225)
		{ "JAN15", 106, 0, { 8, 8, 0 }, "W4332" }, // M/T 8/8, XP 2500000, CON 15, was 13/13 (before: 171)
		{ "KELDOR14", 148, 0, { 16, 0, 0 }, "P4332" }, // Paladin 16, XP 2500000, CON 17
		{ "KORGAN15", 164, 0, { 16, 0, 0 }, "" }, // Fighter 16, XP 2500000, CON 19
		{ "MAZZY15", 148, 0, { 16, 0, 0 }, "" }, // Fighter 16, XP 2500000, CON 16
		{ "MINSC14", 148, 0, { 16, 0, 0 }, "P4332" }, // Ranger 16, XP 2500000, CON 16
		{ "NALIA18", 118, 0, { 13, 3, 0 }, "W4333211" }, // M/T dual 13/3, XP 2500000, CON 16, was 12/4 (2026-12-19), 16/4 (before: 147)
		{ "VALYG14", 148, 0, { 16, 0, 0 }, "P4332" }, // Ranger 16, XP 2500000, CON 16
		{ "WILSON13", 164, 0, { 16, 0, 0 }, "" }, // Fighter 16 (the bear), XP 2500000, CON 18 (a monster before: 162)
		{ "VICONI16", 67, 0, { 16, 0, 0 }, "P4333211" }, // Cleric 16, XP 2500000, CON 8
		{ "SAREVOK", 164, 0, { 16, 0, 0 }, "" }, // Fighter 16, XP 2700000, CON 18
		{ "DORN14", 132, 0, { 16, 0, 0 }, "P4332" }, // Paladin 16, XP 2500000, CON 14
		{ "NEERA15", 98, 0, { 16, 0, 0 }, "W43332111" }, // Mage 16, XP 2500000, CON 14
		{ "OHHEX25", 115, 0, { 16, 0, 0 }, "" }, // Thief 16, XP 2500000, CON 14
		{ "RASAAD13", 94, 0, { 13, 0, 0 }, "" }, // Monk 13, XP 1200000, CON 14
	};
	// clang-format on
	Server& server = *The().server;
	Map* area = game->GetCurrentArea();
	ASSERT_NE(area, nullptr);
	const Point origin = game->GetPC(0, false)->Pos;
	std::vector<std::pair<Actor*, const CompanionHp*>> placed;
	for (const CompanionHp& entry : companions) {
		Actor* actor = gamedata->GetCreature(ResRef(entry.resref));
		ASSERT_NE(actor, nullptr) << entry.resref;
		EXPECT_EQ(Expected5eMaxHp(*actor), entry.maxHp) << entry.resref << ": the table and the reckoning agree";
		const std::array<int, 3> levels { int(actor->GetBase(IE_LEVEL)), int(actor->GetBase(IE_LEVEL2)), int(actor->GetBase(IE_LEVEL3)) };
		for (size_t i = 0; i < 3; ++i) {
			if (entry.levels[i] > 0) {
				EXPECT_EQ(levels[i], entry.levels[i]) << entry.resref << ": level field " << i + 1;
			}
		}
		const int characterLevel = std::min(20, entry.levels[0] + entry.levels[1] + entry.levels[2]);
		EXPECT_EQ(Rules().ProficiencyLevel(*actor), characterLevel) << entry.resref;
		EXPECT_EQ(actor->ToHit.GetBase(), 20 - FifthEditionRules::ProficiencyBonus(characterLevel)) << entry.resref << ": THAC0";
		EXPECT_EQ(SpellSlotsText(*actor), entry.slots) << entry.resref;
		EXPECT_EQ(LevelsSettledProblem(*actor), "") << entry.resref;
		for (int i = 0; i < MAX_SCRIPTS; ++i) {
			actor->SetScript(ResRef(), i);
		}
		actor->SetDialog(ResRef());
		const size_t i = placed.size();
		area->AddActor(actor, true);
		actor->SetPosition(origin + Point(int(i % 10) * 48 - 240, int(i / 10) * 40 + 80), true);
		placed.emplace_back(actor, &entry);
	}
	// one joins the party, if there is room: Aerie (a multiclass)
	Actor* joined = nullptr;
	if (game->GetPartySize(false) < 6) {
		joined = placed.front().first;
		ASSERT_GE(game->JoinParty(joined, JP_JOIN), 0);
	}
	for (int i = 0; i < 3; ++i) {
		server.SimTick();
	}
	auto writer = GetImporter<ActorMgr>(IE_CRE_CLASS_ID);
	ASSERT_NE(writer, nullptr);
	const path_t dir = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-bg5e-hp-{}", getpid()));
	ASSERT_TRUE(MakeDirectories(dir));
	const path_t file = PathJoin(dir, "B5HPNPC.cre");
	for (const auto& entry : placed) {
		const Actor* actor = entry.first;
		EXPECT_FALSE(actor->GetBase(IE_STATE_ID) & STATE_DEAD) << entry.second->resref;
		EXPECT_EQ(int(actor->GetStat(IE_MAXHITPOINTS)), entry.second->maxHp) << entry.second->resref;
		EXPECT_EQ(int(actor->GetBase(IE_HITPOINTS)), entry.second->maxHp) << entry.second->resref << ": full health";
		{
			FileStream out;
			ASSERT_TRUE(out.Create(dir, "B5HPNPC", IE_CRE_CLASS_ID));
			ASSERT_GT(writer->GetStoredFileSize(actor), 0); // as an area's save (AREImporter::PutActors)
			ASSERT_GE(writer->PutActor(&out, actor), 0);
		}
		auto reader = GetImporter<ActorMgr>(IE_CRE_CLASS_ID, FileStream::OpenFile(file));
		ASSERT_NE(reader, nullptr);
		Actor* loaded = reader->GetActor(0);
		ASSERT_NE(loaded, nullptr);
		EXPECT_EQ(loaded->GetBase(IE_MAXHITPOINTS), actor->GetBase(IE_MAXHITPOINTS)) << entry.second->resref;
		EXPECT_EQ(loaded->GetBase(IE_HITPOINTS), actor->GetBase(IE_HITPOINTS)) << entry.second->resref << ": a save and load keeps the HP";
		delete loaded;
		std::remove(file.c_str());
	}
	RemoveDirectory(dir);
	if (joined) game->LeaveParty(joined);
	for (const auto& entry : placed) {
		entry.first->DestroySelf();
	}
	for (int i = 0; i < 3; ++i) {
		server.SimTick();
	}
}
}
