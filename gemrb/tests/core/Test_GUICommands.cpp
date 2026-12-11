// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The M4 left-overs as commands (fork/CLIENT.md §10, §11): the GUI's effects and spells, and the
// rest of the windows' direct mutators. For every verb: it applies in single player, from a
// client seat over the link it gives the same game as the same commands fed directly, a peer
// cannot use it beyond what the GUI does, and fuzzed payloads decode and check safely.
//
// The demo has almost no effect opcodes and no HLA tables: this suite starts the engine with a
// mod folder of its own (ModPath, searched before the demo's override) holding the GUI's effect
// opcodes and small HLA and contingency tables.

#include "DeterminismHarness.h"
#include "LiveGameFixture.h"

#include "../../client/ClientLink.h"
#include "../../client/ClientProtocol.h"
#include "../../client/ClientWorld.h"
#include "../../core/Command.h"
#include "../../core/CommandVerbs.h"
#include "../../core/Determinism.h"
#include "../../core/EffectQueue.h"
#include "../../core/Game.h"
#include "../../core/GameScript/GSUtils.h"
#include "../../core/Interface.h"
#include "../../core/Inventory.h"
#include "../../core/Map.h"
#include "../../core/PluginMgr.h"
#include "../../core/Scriptable/Actor.h"
#include "../../core/Scriptable/Container.h"
#include "../../core/SimulationSave.h"
#include "../../core/Spellbook.h"
#include "../../core/StateHash.h"
#include "../../core/Store.h"
#include "../../core/StoreMgr.h"
#include "../../core/Streams/FileStream.h"
#include "../../core/Strings/StringConversion.h"
#include "../../core/System/VFS.h"
#include "../../includes/ie_stats.h"
#include "../../sim/ValhallaServer.h"

#include <cstring>
#include <functional>
#include <gtest/gtest.h>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace GemRB {

using Valhalla::Server;
using Valhalla::ServerConfig;

namespace {

	void WriteText(const path_t& folder, const char* name, const std::string& text)
	{
		FileStream out;
		ASSERT_TRUE(out.Create(PathJoin(folder, name)));
		ASSERT_EQ(out.Write(text.data(), text.size()), static_cast<strret_t>(text.size()));
	}

	Command PC(CommandVerb verb, ieDword id, int32_t i0 = 0, int32_t i1 = 0, int32_t i2 = 0, int32_t i3 = 0)
	{
		Command cmd(verb);
		cmd.actors.push_back(id);
		cmd.ints = { i0, i1, i2, i3 };
		return cmd;
	}

	Command Fx(ieDword id, EffectOp op, const std::string& opcode, int32_t p1, int32_t p2, int32_t timing = FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES,
		   const char* res1 = "", const char* res2 = "", const char* res3 = "", const char* source = "")
	{
		Command cmd = PC(CommandVerb::ApplyEffect, id, int32_t(op), p1, p2, timing);
		cmd.resref = ResRef(res1);
		cmd.text = op == EffectOp::RemoveBySource ? std::string() : CommandDetail::MakeEffectText(opcode, ResRef(res2), ResRef(res3), ResRef(source));
		return cmd;
	}

	Command Peer(Command cmd, uint8_t seat = 1)
	{
		cmd.seat = seat;
		return cmd;
	}

	EffectRef hlaRef = { "HLA", -1 };

	// live HLA effects with resource ref (removed ones stay in the queue, expired, until the next update)
	unsigned int LiveHLAs(const Actor* actor, const char* ref)
	{
		const int opcode = EffectQueue::ResolveEffect(hlaRef);
		unsigned int count = 0;
		auto it = actor->fxqueue.GetFirstEffect();
		while (const Effect* fx = actor->fxqueue.GetNextEffect(it)) {
			if (fx->Opcode == ieDword(opcode) && fx->Resource == ResRef(ref) && fx->TimingMode != FX_DURATION_JUST_EXPIRED) ++count;
		}
		return count;
	}
	const ResRef WizSpell("tstwiz1");
	const ResRef WizSpell2("tstwiz2");
	const ResRef HighSpell("tstwiz5");
}

class GUICommandTest : public LiveGameTest {
public:
	static path_t ModFolder()
	{
		return PathJoin(testing::TempDir(), "gemrb-guicommands");
	}

	static void SetUpTestSuite()
	{
		const path_t folder = ModFolder();
		ASSERT_TRUE(MakeDirectories(folder));
		// the GUI's opcodes at bg2's numbers (Damage and FindTraps as the demo has them)
		WriteText(folder, "effects.ids",
			  "0xc Damage\n0x96 FindTraps\n0xe8 CastSpellOnCondition\n0xe9 Proficiency\n0xea CreateContingency\n"
			  "0xfb ChangeBardSong\n0x100 Sequencer:Store\n0x101 Sequencer:Create\n0x133 Reveal:Tracks\n0x139 HLA\n0x1f0 SpellFocus\n");
		WriteText(folder, "clastext.2da", "2DA V1.0\n*\n      CLASSID\nMAGE        1\nFIGHTER     2\nFIGHTER_MAGE 7\n");
		WriteText(folder, "luabbr.2da", "2DA V1.0\n*\n        ABBREV\nFIGHTER Tf0\nMAGE    Tm0\n");
		WriteText(folder, "lutf0.2da",
			  "2DA V1.0\n*\n   ABILITY ICON STRREF MIN_LEV MAX_LEVEL NUM_ALLOWED PREREQUISITE EXCLUDED_BY ALIGNMENT_RESTRICT\n"
			  "1  AP_DETECT * * 1 99 2 * * *\n"
			  "2  GA_SPCL901 * * 1 99 1 AP_DETECT * *\n"
			  "3  AP_SPCL902 * * 30 99 1 * * *\n"
			  "4  GA_SPCL903 * * 1 99 1 * GA_SPCL901 *\n");
		WriteText(folder, "lutm0.2da",
			  "2DA V1.0\n*\n   ABILITY ICON STRREF MIN_LEV MAX_LEVEL NUM_ALLOWED PREREQUISITE EXCLUDED_BY ALIGNMENT_RESTRICT\n"
			  "1  GA_SPWI999 * * 1 99 5 * * *\n");
		WriteText(folder, "conttarg.2da", "2DA V1.0\n*\n   NAME DESC\n0  1 1\n1  2 2\n2  3 3\n");
		WriteText(folder, "contcond.2da", "2DA V1.0\n*\n   NAME DESC\n0  1 1\n1  2 2\n2  3 3\n3  4 4\n");
		StartEngine({ { "ModPath", folder } });
		// the opcode numbers are process-wide, read from the first engine's effects.ids: read ours
		Globals::Get().Init(true);
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
	}

	static void TearDownTestSuite()
	{
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		LiveGameTest::TearDownTestSuite();
	}

protected:
	// test spells in the cache (a source searched first): wizard spells of level 1 and 5 made from detect.spl
	static void WriteSpells()
	{
		DataStream* in = gamedata->GetResourceStream("detect", IE_SPL_CLASS_ID);
		ASSERT_NE(in, nullptr);
		std::vector<char> bytes(in->Size());
		ASSERT_EQ(in->Read(bytes.data(), bytes.size()), static_cast<strret_t>(bytes.size()));
		delete in;
		for (const auto& spell : { std::make_pair("tstwiz1.spl", 1), std::make_pair("tstwiz2.spl", 1), std::make_pair("tstwiz5.spl", 5) }) {
			std::vector<char> copy = bytes;
			copy[0x1c] = 1; // wizard
			copy[0x1d] = 0;
			copy[0x34] = char(spell.second);
			std::unique_ptr<DataStream> out { core->GetCache().Create(spell.first) };
			ASSERT_TRUE(out);
			out->Write(copy.data(), copy.size());
		}
	}

	// makes pc a fighter of level 20 who knows and has memorised the test wizard spells
	static void Prepare(Game* game, Actor* pc)
	{
		WriteSpells();
		pc->SetBase(IE_CLASS, 2);
		pc->SetBase(IE_LEVEL, 20);
		const uint8_t host = game->GetCommandQueue().hostSeat;
		Command slots = PC(CommandVerb::SetStat, pc->GetGlobalID(), int32_t(CommandDetail::MemorizableSlotsStat | IE_SPELL_TYPE_WIZARD << 4 | 0), 4);
		slots.seat = host;
		ASSERT_TRUE(ApplyCommand(*game, slots));
		Command slots5 = PC(CommandVerb::SetStat, pc->GetGlobalID(), int32_t(CommandDetail::MemorizableSlotsStat | IE_SPELL_TYPE_WIZARD << 4 | 4), 1);
		slots5.seat = host;
		ASSERT_TRUE(ApplyCommand(*game, slots5));
		for (const ResRef& spell : { WizSpell, WizSpell, WizSpell2, HighSpell }) {
			Command learn = PC(CommandVerb::LearnSpell, pc->GetGlobalID(), LS_MEMO, IE_SPELL_TYPE_WIZARD, -1);
			learn.resref = spell;
			learn.seat = host;
			ApplyCommand(*game, learn);
		}
	}

	static Actor* Stranger(const Game* game)
	{
		for (Actor* actor : game->GetCurrentArea()->GetAllActors()) {
			if (!actor->InParty) return actor;
		}
		return nullptr;
	}

	/** Mutates serialised seeds (as seat 1) and checks and applies whatever still decodes. */
	static void Fuzz(Game* game, const std::vector<Command>& seeds, unsigned int seed)
	{
		std::mt19937 rng(seed);
		size_t decoded = 0;
		for (int i = 0; i < 6000; ++i) {
			std::vector<uint8_t> bytes = SerializeCommands({ Peer(seeds[size_t(i) % seeds.size()]) });
			const int edits = 1 + int(rng() % 4);
			for (int e = 0; e < edits; ++e) {
				switch (rng() % 3) {
					case 0:
						bytes[rng() % bytes.size()] = uint8_t(rng());
						break;
					case 1:
						bytes.insert(bytes.begin() + std::ptrdiff_t(rng() % bytes.size()), uint8_t(rng()));
						break;
					default:
						if (bytes.size() > 2) bytes.erase(bytes.begin() + std::ptrdiff_t(rng() % bytes.size()));
						break;
				}
			}
			std::vector<Command> cmds;
			if (!DeserializeCommands(bytes, cmds)) continue;
			++decoded;
			for (Command& cmd : cmds) {
				cmd.seat = 1;
				std::string reason;
				CheckPeerCommand(*game, cmd, &reason);
				ApplyCommand(*game, cmd);
			}
		}
		EXPECT_GT(decoded, 100u);
	}

	static ServerConfig Config()
	{
		ServerConfig config;
		config.seats = 2;
		config.hostTicksPerSimTick = 1;
		config.autoUnpause = false;
		return config;
	}

	/**
	 * Runs a two-seat server for ticks; plan(tick, server) gives (seat, commands) to send that
	 * tick, through the link if link, else straight to Server::Submit(); setup(server) runs
	 * after the start. Returns the state hash after every tick.
	 */
	using Plan = std::function<std::vector<std::pair<uint8_t, std::vector<Command>>>(unsigned int, Server&)>;
	static std::vector<uint64_t> RunSession(const std::function<void(Server&)>& setup, const Plan& plan, bool link, unsigned int ticks,
						const std::function<void(Server&, const ClientWorld*)>& done = nullptr)
	{
		std::vector<uint64_t> hashes;
		Server server;
		std::string error;
		EXPECT_TRUE(server.Start(Config(), &error)) << error;
		if (!server.Started()) return hashes;
		if (setup) setup(server);
		LinkServer host(server);
		std::vector<std::unique_ptr<LinkClient>> links;
		ClientWorld worlds[2];
		if (link) {
			for (uint8_t seat = 0; seat < 2; ++seat) {
				auto pair = LoopbackTransport::CreatePair();
				host.AddClient(std::move(pair.first));
				links.emplace_back(new LinkClient(std::move(pair.second), seat));
			}
			host.Poll();
			for (uint8_t seat = 0; seat < 2; ++seat) {
				links[seat]->Poll(worlds[seat], 0);
			}
		}
		for (unsigned int tick = 1; tick <= ticks; ++tick) {
			for (const auto& entry : plan(tick, server)) {
				const std::vector<uint8_t> bytes = SerializeCommands(entry.second);
				if (link) {
					EXPECT_TRUE(links[entry.first]->SendCommands(bytes));
				} else {
					server.Submit(entry.first, bytes.data(), bytes.size());
				}
			}
			if (link) host.Poll();
			server.HostTick();
			if (link) {
				host.Publish();
				for (uint8_t seat = 0; seat < 2; ++seat) {
					links[seat]->Poll(worlds[seat], tick * 66);
					worlds[seat].TakeEvents();
				}
			}
			hashes.push_back(server.StateHash());
		}
		if (done) done(server, link ? worlds : nullptr);
		return hashes;
	}
};

// --- 1. ApplyEffect -------------------------------------------------------------------------

// single player: the GUI's effects apply at once through the local queue, with what they do
TEST_F(GUICommandTest, EffectsApplyInSinglePlayer)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	DeterminismHarness::Tick(game);
	Actor* pc = game->GetPC(0, false);
	Prepare(game, pc);
	const ieDword id = pc->GetGlobalID();

	// a proficiency (LUProfsSelection), and dispelling it
	ASSERT_TRUE(game->RunCommand(Fx(id, EffectOp::Apply, "Proficiency", 3, IE_PROFICIENCYAXE)));
	EXPECT_EQ(pc->GetStat(IE_PROFICIENCYAXE), 3u);
	EXPECT_EQ(pc->fxqueue.CountEffects(hlaRef, ieDword(-1), ieDword(-1)), 0u);
	// an HLA (LUHLASelection): the counter effect and the spell
	game->RunCommand(Fx(id, EffectOp::Apply, "HLA", 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "DETECT"));
	EXPECT_EQ(pc->fxqueue.CountEffects(hlaRef, ieDword(-1), ieDword(-1), ResRef("DETECT")), 1u);
	Command spell = PC(CommandVerb::ApplySpell, id);
	spell.resref = "detect";
	EXPECT_EQ(game->RunCommand(spell), 0); // ApplySpell's result value is 0; it applied
	// dispel by parameter 2 (LUProfsSelection), remove by source (GUICommon)
	game->RunCommand(Fx(id, EffectOp::Dispel, "HLA", 0, 0));
	EXPECT_EQ(LiveHLAs(pc, "DETECT"), 0u);
	game->RunCommand(Fx(id, EffectOp::Apply, "HLA", 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "DETECT"));
	Command remove = Fx(id, EffectOp::RemoveBySource, "", 0, 0);
	remove.resref = "DETECT";
	game->RunCommand(remove);
	// the HLA effect's own source is empty, so it stays; the spell's effects went
	EXPECT_EQ(LiveHLAs(pc, "DETECT"), 1u);

	// a sequencer: the effect offers it, the window stores it, the spells are spent
	game->RunCommand(Fx(id, EffectOp::Apply, "Sequencer:Create", 4, 2, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "", "", "", "SPWI420"));
	const Game::SequencerOffer* offer = game->GetSequencerOffer(id);
	ASSERT_NE(offer, nullptr);
	EXPECT_EQ(offer->source, ResRef("SPWI420"));
	EXPECT_EQ(offer->param2, 2u | 2u << 16);
	const unsigned int ready = pc->spellbook.GetMemorizedSpellsCount(WizSpell, -1, true);
	ASSERT_GE(ready, 1u);
	EXPECT_TRUE(game->RunCommand(Fx(id, EffectOp::Apply, "Sequencer:Store", 0, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "tstwiz1", "tstwiz2", "", "SPWI420")));
	EXPECT_EQ(game->GetSequencerOffer(id), nullptr);
	EXPECT_EQ(pc->spellbook.GetMemorizedSpellsCount(WizSpell, -1, true), ready - 1);
	EffectRef store = { "Sequencer:Store", -1 };
	EXPECT_NE(pc->fxqueue.HasEffectWithSource(store, ResRef("SPWI420")), nullptr);
}

// what a peer may apply, and what it may not
TEST_F(GUICommandTest, PeerEffectsAreTheGUIsOnly)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	DeterminismHarness::Tick(game);
	Actor* pc = game->GetPC(0, false);
	Prepare(game, pc);
	const ieDword id = pc->GetGlobalID();
	const Actor* stranger = Stranger(game);
	ASSERT_NE(stranger, nullptr);
	std::string reason;

	// accepted: what the GUI flows send
	for (const Command& ok : {
		     Fx(id, EffectOp::Apply, "Proficiency", 2, IE_PROFICIENCYLONGSWORD),
		     Fx(id, EffectOp::Dispel, "Proficiency", 0, IE_PROFICIENCYLONGSWORD),
		     Fx(id, EffectOp::Apply, "Reveal:Tracks", 0, 0),
		     Fx(id, EffectOp::Apply, "HLA", 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "DETECT"),
		     Fx(id, EffectOp::Dispel, "CastSpellOnCondition", 0, 2),
	     }) {
		EXPECT_TRUE(CheckPeerCommand(*game, Peer(ok), &reason)) << reason << ": " << ok.dump();
	}
	Command hlaSpell = PC(CommandVerb::ApplySpell, id);
	hlaSpell.resref = "detect"; // AP_DETECT of the fighter's HLA table
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(hlaSpell), &reason)) << reason;

	const uint64_t before = ComputeStateHash(*game);
	std::vector<std::pair<const char*, Command>> refused;
	refused.emplace_back("arbitrary opcode", Fx(id, EffectOp::Apply, "Damage", 1000, 0));
	refused.emplace_back("unknown opcode", Fx(id, EffectOp::Apply, "NoSuchOpcode", 0, 0));
	refused.emplace_back("proficiency too high", Fx(id, EffectOp::Apply, "Proficiency", 6, IE_PROFICIENCYAXE));
	refused.emplace_back("proficiency of another stat", Fx(id, EffectOp::Apply, "Proficiency", 5, IE_STR));
	refused.emplace_back("proficiency with a resource", Fx(id, EffectOp::Apply, "Proficiency", 1, IE_PROFICIENCYAXE, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "SPWI112"));
	refused.emplace_back("proficiency timing", Fx(id, EffectOp::Apply, "Proficiency", 1, IE_PROFICIENCYAXE, 0));
	refused.emplace_back("HLA not in the tables", Fx(id, EffectOp::Apply, "HLA", 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "SPWI999"));
	refused.emplace_back("HLA above the level", Fx(id, EffectOp::Apply, "HLA", 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "SPCL902"));
	refused.emplace_back("HLA prerequisite", Fx(id, EffectOp::Apply, "HLA", 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "SPCL901"));
	refused.emplace_back("HLA path", Fx(id, EffectOp::Apply, "HLA", 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "../x"));
	refused.emplace_back("bard song not known", Fx(id, EffectOp::Apply, "ChangeBardSong", 0, 0, FX_DURATION_INSTANT_PERMANENT, "SPWI112"));
	refused.emplace_back("tracking with parameters", Fx(id, EffectOp::Apply, "Reveal:Tracks", 500, 0));
	refused.emplace_back("sequencer not offered", Fx(id, EffectOp::Apply, "Sequencer:Store", 0, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "tstwiz1", "", "", "SPWI420"));
	refused.emplace_back("sequencer create", Fx(id, EffectOp::Apply, "Sequencer:Create", 9, 3, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "", "", "", "SPWI420"));
	refused.emplace_back("dispel anything", Fx(id, EffectOp::Dispel, "Damage", 0, 0));
	refused.emplace_back("remove a source not a class ability", Fx(id, EffectOp::RemoveBySource, "", 0, 0, 0, "SPWI112"));
	refused.emplace_back("bad operation", Fx(id, EffectOp(7), "Proficiency", 1, IE_PROFICIENCYAXE));
	refused.emplace_back("someone else", Fx(stranger->GetGlobalID(), EffectOp::Apply, "Proficiency", 1, IE_PROFICIENCYAXE));
	refused.emplace_back("no actor", Command(CommandVerb::ApplyEffect));
	refused.emplace_back("spell focus", Fx(id, EffectOp::Apply, "SpellFocus", 4, 0, FX_DURATION_INSTANT_PERMANENT, "", "", "", "SPLFOCUS"));
	{
		Command lines = Fx(id, EffectOp::Apply, "Proficiency", 1, IE_PROFICIENCYAXE);
		lines.text += "\n\n\n\nextra";
		refused.emplace_back("too many lines", lines);
		lines.text = "Proficiency\n../../etc";
		refused.emplace_back("path in a resource", lines);
	}
	{
		Command any = PC(CommandVerb::ApplySpell, id);
		any.resref = "SPWI112";
		refused.emplace_back("arbitrary spell", any);
		any.resref = "detect";
		any.target = stranger->GetGlobalID();
		refused.emplace_back("another caster", any);
	}
	for (const auto& entry : refused) {
		EXPECT_FALSE(CheckPeerCommand(*game, Peer(entry.second), &reason)) << entry.first;
		EXPECT_FALSE(ApplyCommand(*game, Peer(entry.second))) << entry.first;
		EXPECT_EQ(ComputeStateHash(*game), before) << entry.first;
	}

	// a sequencer once offered: only spells memorised, of a level it takes, as many as it takes
	game->OfferSequencer(id, { ResRef("SPWI420"), 4, 2u | 2u << 16 });
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "Sequencer:Store", 0, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "tstwiz1", "tstwiz1", "", "SPWI420")), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "Sequencer:Store", 0, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "tstwiz1", "tstwiz2", "tstwiz1", "SPWI420")), &reason)) << "count";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "Sequencer:Store", 0, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "tstwiz5", "", "", "SPWI420")), &reason)) << "level";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "Sequencer:Store", 0, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "SPWI112", "", "", "SPWI420")), &reason)) << "not memorised";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "Sequencer:Store", 0, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "", "tstwiz1", "", "SPWI420")), &reason)) << "gap";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "Sequencer:Store", 0, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "tstwiz1", "", "", "SPWI999")), &reason)) << "another source";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "CastSpellOnCondition", 0, 1, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "tstwiz1", "", "", "SPWI420")), &reason)) << "a sequencer is no contingency";
	// a contingency: its condition and target rows
	game->OfferSequencer(id, { ResRef("SPWI617"), 6, 1u });
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "CastSpellOnCondition", 2, 3, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "tstwiz5", "", "", "SPWI617")), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "CastSpellOnCondition", 2, 4, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "tstwiz5", "", "", "SPWI617")), &reason)) << "condition";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "CastSpellOnCondition", 3, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "tstwiz5", "", "", "SPWI617")), &reason)) << "target";
	ASSERT_TRUE(ApplyCommand(*game, Peer(Fx(id, EffectOp::Apply, "CastSpellOnCondition", 2, 3, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "tstwiz5", "", "", "SPWI617"))));
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "CastSpellOnCondition", 2, 3, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "tstwiz1", "", "", "SPWI617")), &reason)) << "the offer is used up";

	// HLAs: taken as often as allowed, a prerequisite picked earlier in the same batch counts
	EXPECT_TRUE(ApplyCommand(*game, Peer(Fx(id, EffectOp::Apply, "HLA", 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "DETECT"))));
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "HLA", 2, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "DETECT")), &reason)) << reason;
	EXPECT_TRUE(ApplyCommand(*game, Peer(Fx(id, EffectOp::Apply, "HLA", 2, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "DETECT"))));
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "HLA", 3, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "DETECT")), &reason)) << "NUM_ALLOWED";
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Fx(id, EffectOp::Apply, "HLA", 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "SPCL901")), &reason)) << reason;
	{
		std::vector<Command> parts = { Fx(id, EffectOp::Apply, "HLA", 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "SPCL901"),
					       Fx(id, EffectOp::Apply, "HLA", 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "SPCL903") };
		Command batch(CommandVerb::Batch);
		const std::vector<uint8_t> bytes = SerializeCommands(parts);
		batch.text.assign(bytes.begin(), bytes.end());
		EXPECT_FALSE(CheckPeerCommand(*game, Peer(batch), &reason)) << "excluded by an HLA picked before it";
	}
}

// from a client seat over the link: the same game as the same commands fed straight in; the
// other seat's party member is refused
TEST_F(GUICommandTest, EffectsFromAClientSeatMatchTheDirectFeed)
{
	ieDword pc1 = 0;
	ieDword pc0 = 0;
	const auto setup = [&](Server& server) {
		Game* game = server.GetGame();
		pc0 = game->GetPC(0, false)->GetGlobalID();
		pc1 = game->GetPC(1, false)->GetGlobalID();
		game->GetPC(1, false)->SetBase(IE_CLASS, 2);
		game->GetPC(1, false)->SetBase(IE_LEVEL, 20);
	};
	const Plan plan = [&](unsigned int tick, Server&) -> std::vector<std::pair<uint8_t, std::vector<Command>>> {
		if (tick == 2) {
			return { { uint8_t(1), { Fx(pc1, EffectOp::Apply, "Proficiency", 4, IE_PROFICIENCYAXE), Fx(pc1, EffectOp::Apply, "HLA", 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "DETECT"), Fx(pc1, EffectOp::Apply, "Reveal:Tracks", 0, 0) } } };
		}
		if (tick == 4) {
			// not this seat's party member, and an arbitrary effect
			return { { uint8_t(1), { Fx(pc0, EffectOp::Apply, "Proficiency", 4, IE_PROFICIENCYAXE), Fx(pc1, EffectOp::Apply, "Damage", 50, 0) } } };
		}
		if (tick == 6) return { { uint8_t(1), { Fx(pc1, EffectOp::Dispel, "Proficiency", 0, IE_PROFICIENCYAXE) } } };
		return {};
	};
	bool checked = false;
	const auto viaLink = RunSession(setup, plan, true, 8, [&](Server& server, const ClientWorld*) {
		const Game* game = server.GetGame();
		EXPECT_EQ(game->GetPC(0, false)->GetStat(IE_PROFICIENCYAXE), 0u);
		EXPECT_EQ(game->GetPC(1, false)->fxqueue.CountEffects(hlaRef, ieDword(-1), ieDword(-1), ResRef("DETECT")), 1u);
		checked = true;
	});
	const auto direct = RunSession(setup, plan, false, 8);
	EXPECT_TRUE(checked);
	ASSERT_EQ(viaLink.size(), 8u);
	EXPECT_EQ(viaLink, direct);
	EXPECT_NE(viaLink[0], viaLink[1]); // the effects changed the game
}

// fuzzed ApplyEffect payloads: they decode or not, and checking and applying them never breaks
TEST_F(GUICommandTest, FuzzedEffectsCheckSafely)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	DeterminismHarness::Tick(game);
	Actor* pc = game->GetPC(0, false);
	Prepare(game, pc);
	game->OfferSequencer(pc->GetGlobalID(), { ResRef("SPWI420"), 4, 3u | 2u << 16 });
	const ieDword id = pc->GetGlobalID();
	const std::vector<Command> seeds = {
		Fx(id, EffectOp::Apply, "Proficiency", 2, IE_PROFICIENCYAXE),
		Fx(id, EffectOp::Apply, "Sequencer:Store", 0, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "tstwiz1", "tstwiz2", "", "SPWI420"),
		Fx(id, EffectOp::Apply, "HLA", 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES, "DETECT"),
		Fx(id, EffectOp::Dispel, "CastSpellOnCondition", 0, 2),
		Fx(id, EffectOp::RemoveBySource, "", 0, 0, 0, "DETECT"),
	};
	Fuzz(game, seeds, 77);
}

// --- 2. PrepareSpontaneousCast, ConsolidateLoot -----------------------------------------------

namespace {
	Command Spontaneous(ieDword id, const char* memorised, const char* replacement, int level = 0, int type = IE_SPELL_TYPE_WIZARD)
	{
		Command cmd = PC(CommandVerb::PrepareSpontaneousCast, id, type, level);
		cmd.resref = ResRef(memorised);
		cmd.text = replacement;
		return cmd;
	}

	// two piles away from pc (in the explored start area), to be gathered
	void DropPiles(Actor* pc)
	{
		Map* map = pc->GetCurrentArea();
		for (const Point& offset : { Point(60, 0), Point(0, 60) }) {
			auto* item = new CREItem();
			ASSERT_TRUE(CreateItemCore(item, ResRef("ruby"), 1, 0, 0));
			map->AddItemToLocation(pc->Pos + offset, item);
		}
	}

	unsigned int PileItems(const Actor* pc)
	{
		const Container* pile = pc->GetCurrentArea()->GetPile(pc->Pos);
		return pile ? unsigned(pile->inventory.CountItems(ResRef("ruby"), true)) : 0;
	}
}

TEST_F(GUICommandTest, SpontaneousCastAndLootInSinglePlayer)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	DeterminismHarness::Tick(game);
	Actor* pc = game->GetPC(0, false);
	Prepare(game, pc);
	const unsigned int ready = pc->spellbook.GetMemorizedSpellsCount(WizSpell, -1, true);
	EXPECT_EQ(game->RunCommand(Spontaneous(pc->GetGlobalID(), "tstwiz1", "tstwiz2")), 1);
	EXPECT_EQ(pc->spellbook.GetMemorizedSpellsCount(WizSpell, -1, true), ready - 1);

	DropPiles(pc);
	ASSERT_TRUE(pc->GetCurrentArea()->IsExplored(pc->Pos + Point(60, 0)));
	game->SelectActor(pc, true, SELECT_REPLACE); // the GUI's actor is the selected one
	game->RunCommand(PC(CommandVerb::ConsolidateLoot, pc->GetGlobalID()));
	EXPECT_EQ(PileItems(pc), 2u);
	EXPECT_EQ(core->GetCurrentContainer(), pc->GetCurrentArea()->GetPile(pc->Pos));
	core->CloseCurrentContainer();
}

TEST_F(GUICommandTest, PeerSpontaneousCastAndLootAreChecked)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	DeterminismHarness::Tick(game);
	Actor* pc = game->GetPC(0, false);
	Prepare(game, pc);
	const ieDword id = pc->GetGlobalID();
	const Actor* stranger = Stranger(game);
	ASSERT_NE(stranger, nullptr);
	std::string reason;
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Spontaneous(id, "tstwiz1", "tstwiz2")), &reason)) << reason;
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(PC(CommandVerb::ConsolidateLoot, id)), &reason)) << reason;
	const uint64_t before = ComputeStateHash(*game);
	const std::vector<std::pair<const char*, Command>> refused = {
		{ "replacement not known", Spontaneous(id, "tstwiz1", "SPWI112") },
		{ "replacement of another level", Spontaneous(id, "tstwiz1", "tstwiz5") },
		{ "original not memorised", Spontaneous(id, "SPWI112", "tstwiz2") },
		{ "wrong level", Spontaneous(id, "tstwiz1", "tstwiz2", 1) },
		{ "bad level", Spontaneous(id, "tstwiz1", "tstwiz2", -1) },
		{ "bad book", Spontaneous(id, "tstwiz1", "tstwiz2", 0, 99) },
		{ "path", Spontaneous(id, "tstwiz1", "../../x") },
		{ "someone else", Spontaneous(stranger->GetGlobalID(), "tstwiz1", "tstwiz2") },
		{ "loot for someone else", PC(CommandVerb::ConsolidateLoot, stranger->GetGlobalID()) },
		{ "loot with no actor", Command(CommandVerb::ConsolidateLoot) },
	};
	for (const auto& entry : refused) {
		EXPECT_FALSE(CheckPeerCommand(*game, Peer(entry.second), &reason)) << entry.first;
		EXPECT_FALSE(ApplyCommand(*game, Peer(entry.second))) << entry.first;
		EXPECT_EQ(ComputeStateHash(*game), before) << entry.first;
	}
	// the host's GUI is held to the same arguments (they come from the spellbook)
	EXPECT_FALSE(ApplyCommand(*game, Spontaneous(id, "tstwiz1", "SPWI112")));

	Fuzz(game, { Spontaneous(id, "tstwiz1", "tstwiz2"), PC(CommandVerb::ConsolidateLoot, id) }, 78);
}

TEST_F(GUICommandTest, LootFromAClientSeatMatchesTheDirectFeed)
{
	ieDword pc1 = 0;
	const auto setup = [&](Server& server) {
		Actor* pc = server.GetGame()->GetPC(1, false);
		pc1 = pc->GetGlobalID();
		DropPiles(pc);
	};
	const Plan plan = [&](unsigned int tick, Server&) -> std::vector<std::pair<uint8_t, std::vector<Command>>> {
		if (tick == 2) { // after the demo's chapter text screen, which pauses the first tick
			Command unpause(CommandVerb::Pause);
			unpause.ints[1] = PF_QUIET;
			return { { uint8_t(0), { unpause } } };
		}
		if (tick == 3) return { { uint8_t(1), { PC(CommandVerb::ConsolidateLoot, pc1) } } };
		return {};
	};
	bool checked = false;
	const auto viaLink = RunSession(setup, plan, true, 10, [&](Server& server, const ClientWorld* worlds) {
		const Actor* pc = server.GetGame()->GetPC(1, false);
		EXPECT_EQ(PileItems(pc), 2u);
		ASSERT_NE(worlds, nullptr);
		// the gathered pile's contents went to the seat that gathered it
		const Valhalla::DetailBlob* box = worlds[1].Detail(Valhalla::ContainerSubject(1));
		ASSERT_NE(box, nullptr);
		EXPECT_EQ(box->kind, uint8_t(Valhalla::DetailKind::Container));
		EXPECT_EQ(worlds[0].Detail(Valhalla::ContainerSubject(0)), nullptr);
		checked = true;
	});
	const auto direct = RunSession(setup, plan, false, 10);
	EXPECT_TRUE(checked);
	EXPECT_EQ(viaLink, direct);
	EXPECT_NE(viaLink[2], viaLink[3]);
	core->CloseCurrentContainer();
}

// --- 3. bags of holding ---------------------------------------------------------------------

namespace {
	// a bag item (a ruby of the BAG item type) and its store, and a shop, in the cache
	void WriteBagData()
	{
		DataStream* in = gamedata->GetResourceStream("ruby", IE_ITM_CLASS_ID);
		ASSERT_NE(in, nullptr);
		std::vector<char> bytes(in->Size());
		ASSERT_EQ(in->Read(bytes.data(), bytes.size()), static_cast<strret_t>(bytes.size()));
		delete in;
		bytes[0x1c] = 36; // BAG (itemtype.2da)
		bytes[0x1d] = 0;
		{
			std::unique_ptr<DataStream> out { core->GetCache().Create("tstbag.itm") };
			ASSERT_TRUE(out);
			out->Write(bytes.data(), bytes.size());
		}
		for (const auto& entry : { std::make_pair("tstbag.sto", StoreType::Bag), std::make_pair("tstshop.sto", StoreType::Store) }) {
			Store store;
			memset(store.unknown, 0, sizeof(store.unknown));
			memset(store.unknown2, 0, sizeof(store.unknown2));
			memset(store.unknown3, 0, sizeof(store.unknown3));
			store.version = STOVersion::V1_0;
			store.Type = entry.second;
			store.Flags = StoreActionFlags::Buy | StoreActionFlags::Sell;
			store.SellMarkup = 100;
			store.BuyMarkup = 100;
			store.RoomPrices.fill(0);
			auto* item = new STOItem();
			memset(item->unknown2, 0, sizeof(item->unknown2));
			item->ItemResRef = ResRef("ruby");
			item->Usages = { 1, 0, 0 };
			item->AmountInStock = 2;
			store.items.push_back(item);
			auto sm = MakePluginHolder<StoreMgr>(IE_STO_CLASS_ID);
			ASSERT_TRUE(sm);
			std::unique_ptr<DataStream> out { core->GetCache().Create(entry.first) };
			ASSERT_TRUE(out);
			ASSERT_TRUE(sm->PutStore(out.get(), &store));
		}
	}

	// gives pc the bag: its inventory slot
	int GiveBag(Actor* pc)
	{
		auto* item = new CREItem();
		if (!CreateItemCore(item, ResRef("tstbag"), 1, 0, 0)) return -1;
		if (pc->inventory.AddSlotItem(item, SLOT_ONLYINVENTORY) != ASI_SUCCESS) return -1;
		return pc->inventory.FindItem(ResRef("tstbag"), 0);
	}

	Command BagCmd(ieDword id, int slot, bool inventory, const char* bag = "tstbag")
	{
		Command cmd = PC(CommandVerb::Bag, id, slot, 1, inventory ? 1 : 0);
		cmd.resref = ResRef(bag);
		return cmd;
	}
}

TEST_F(GUICommandTest, BagsInSinglePlayer)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	DeterminismHarness::Tick(game);
	WriteBagData();
	Actor* pc = game->GetPC(0, false);
	const int slot = GiveBag(pc);
	ASSERT_GE(slot, 0);
	const uint64_t closed = ComputeStateHash(*game);

	// beside a store (GUISTORE.OpenBag): the right-hand store
	ASSERT_NE(core->SetCurrentStore(ResRef("tstshop"), 0), nullptr);
	game->RunCommand(BagCmd(pc->GetGlobalID(), slot, false));
	const Game::OpenBag* bag = game->GetOpenBag(0);
	ASSERT_NE(bag, nullptr);
	EXPECT_EQ(bag->store, ResRef("tstbag"));
	EXPECT_FALSE(bag->inventory);
	EXPECT_EQ(bag->owner, pc->GetGlobalID());
	// a store item command for the bag names it
	Command select(CommandVerb::StoreItem);
	select.resref = "tstshop";
	select.text = "tstbag";
	select.ints = { 0, 1, 1, 1 }; // one ruby of the bag's
	game->RunCommand(select);
	EXPECT_EQ(gamedata->GetStore(ResRef("tstbag"))->GetItem(0, true)->PurchasedAmount, 1u);
	// closing it (GUISTORE.CloseBag)
	game->RunCommand(Command(CommandVerb::Bag));
	EXPECT_EQ(game->GetOpenBag(0), nullptr);
	// leaving the store closes a bag left open beside it
	game->RunCommand(BagCmd(pc->GetGlobalID(), slot, false));
	ASSERT_NE(game->GetOpenBag(0), nullptr);
	game->RunCommand(Command(CommandVerb::LeaveStore));
	EXPECT_EQ(game->GetOpenBag(0), nullptr);
	EXPECT_EQ(core->GetCurrentStore(), nullptr);
	EXPECT_EQ(ComputeStateHash(*game), closed);

	// the inventory's bag window (GemRB.EnterStore): the bag is the current store
	game->RunCommand(BagCmd(pc->GetGlobalID(), slot, true));
	ASSERT_NE(core->GetCurrentStore(), nullptr);
	EXPECT_EQ(core->GetCurrentStore()->Name, ResRef("tstbag"));
	ASSERT_NE(game->GetOpenBag(0), nullptr);
	EXPECT_TRUE(game->GetOpenBag(0)->inventory);
	game->RunCommand(Command(CommandVerb::LeaveStore));
	EXPECT_EQ(game->GetOpenBag(0), nullptr);
}

TEST_F(GUICommandTest, PeerBagsAreTheirOwn)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	DeterminismHarness::Tick(game);
	WriteBagData();
	Actor* pc = game->GetPC(0, false);
	const ieDword id = pc->GetGlobalID();
	const int slot = GiveBag(pc);
	ASSERT_GE(slot, 0);
	Actor* stranger = Stranger(game);
	ASSERT_NE(stranger, nullptr);
	std::string reason;

	// no store open: a bag window may open, a right-hand bag may not
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(BagCmd(id, slot, true)), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(BagCmd(id, slot, false)), &reason));
	ASSERT_NE(core->SetCurrentStore(ResRef("tstshop"), 0), nullptr);
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(BagCmd(id, slot, false)), &reason)) << reason;
	const uint64_t before = ComputeStateHash(*game);
	Command generic(CommandVerb::Bag);
	generic.ints = { 0, 1, 1, 0 };
	generic.resref = "tstshop";
	Command badOp = BagCmd(id, slot, false);
	badOp.ints[1] = 7;
	const std::vector<std::pair<const char*, Command>> refused = {
		{ "another store open", BagCmd(id, slot, true) },
		{ "not carried", BagCmd(id, slot, false, "tstshop") },
		{ "another slot", BagCmd(id, slot + 1, false) },
		{ "bad slot", BagCmd(id, -1, false) },
		{ "path", BagCmd(id, slot, false, "../a") },
		{ "not a bag", BagCmd(id, pc->inventory.FindItem(ResRef("tstbag"), 0), false, "ruby") },
		{ "someone else's", BagCmd(stranger->GetGlobalID(), slot, false) },
		{ "any store (host only)", generic },
		{ "operation", badOp },
	};
	for (const auto& entry : refused) {
		EXPECT_FALSE(CheckPeerCommand(*game, Peer(entry.second), &reason)) << entry.first;
		EXPECT_FALSE(ApplyCommand(*game, Peer(entry.second))) << entry.first;
		EXPECT_EQ(ComputeStateHash(*game), before) << entry.first;
	}

	// store commands of a peer: the open store and its own open bag only
	Command select(CommandVerb::StoreItem);
	select.resref = "tstshop";
	select.ints = { 0, 1, 0, 1 };
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(select), &reason)) << reason;
	Command elsewhere = select;
	elsewhere.resref = "tstbag";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(elsewhere), &reason)) << "another store";
	Command unopened = select;
	unopened.text = "tstbag";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(unopened), &reason)) << "a bag not open";
	ASSERT_TRUE(ApplyCommand(*game, Peer(BagCmd(id, slot, false))));
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(unopened), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(unopened, 2), &reason)) << "another seat's bag";
	Command traversal = select;
	traversal.resref = "../../x";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(traversal), &reason));

	Fuzz(game, { BagCmd(id, slot, false), Command(CommandVerb::Bag), unopened }, 79);
	game->RunCommand(Command(CommandVerb::LeaveStore));
}

TEST_F(GUICommandTest, BagFromAClientSeatReachesItAndMatchesTheDirectFeed)
{
	ieDword pc1 = 0;
	int slot = -1;
	const auto setup = [&](Server& server) {
		WriteBagData();
		Actor* pc = server.GetGame()->GetPC(1, false);
		pc1 = pc->GetGlobalID();
		slot = GiveBag(pc);
		// what a merchant's StartStore() does
		ASSERT_NE(core->SetCurrentStore(ResRef("tstshop"), 0), nullptr);
	};
	const Plan plan = [&](unsigned int tick, Server&) -> std::vector<std::pair<uint8_t, std::vector<Command>>> {
		if (tick == 2) return { { uint8_t(1), { BagCmd(pc1, slot, false) } } };
		if (tick == 4) {
			Command select(CommandVerb::StoreItem);
			select.resref = "tstshop";
			select.text = "tstbag";
			select.ints = { 0, 2, 1, 1 };
			return { { uint8_t(1), { select } } };
		}
		if (tick == 6) return { { uint8_t(1), { Command(CommandVerb::Bag) } } };
		return {};
	};
	bool checked = false;
	std::vector<Valhalla::StoreDetail> seen;
	const auto viaLink = RunSession(setup, plan, true, 8, [&](Server&, const ClientWorld* worlds) {
		ASSERT_NE(worlds, nullptr);
		const Valhalla::DetailBlob* blob = worlds[1].Detail(Valhalla::BagSubject(1));
		ASSERT_NE(blob, nullptr);
		EXPECT_EQ(blob->kind, uint8_t(Valhalla::DetailKind::Store));
		EXPECT_GE(blob->version, 3u); // opened, an item selected, closed
		Valhalla::StoreDetail detail;
		ASSERT_TRUE(Valhalla::DecodeStoreDetail(blob->bytes, detail));
		EXPECT_TRUE(detail.name.empty()); // closed
		EXPECT_EQ(worlds[0].Detail(Valhalla::BagSubject(0)), nullptr);
		checked = true;
	});
	core->CloseCurrentStore();
	const auto direct = RunSession(setup, plan, false, 8);
	core->CloseCurrentStore();
	EXPECT_TRUE(checked);
	EXPECT_EQ(viaLink, direct);
	EXPECT_NE(viaLink[0], viaLink[1]);
}

// --- 4. journal notes -----------------------------------------------------------------------

namespace {
	// copies (the static members are not defined out of line: gtest binds them by reference)
	constexpr ieDword NoteBase = Game::PlayerNoteBase;
	constexpr size_t MaxNotes = Game::MaxPlayerNotes;
	constexpr size_t MaxNoteBytes = Game::MaxPlayerNoteBytes;

	Command Note(const std::string& text, int section = int(JournalSection::User), int chapter = -1, int feedback = -1)
	{
		Command cmd(CommandVerb::JournalEntry);
		cmd.text = text;
		cmd.ints = { section, chapter, feedback, 0 };
		return cmd;
	}

	const GAMJournalEntry* LastEntry(const Game* game)
	{
		const unsigned int count = game->GetJournalCount();
		return count ? game->GetJournalEntry(count - 1) : nullptr;
	}
}

TEST_F(GUICommandTest, JournalNotesInSinglePlayerAreSavedState)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	DeterminismHarness::Tick(game);
	const unsigned int entries = game->GetJournalCount();
	const uint64_t before = ComputeStateHash(*game);
	const std::string text = "Met a \xC3\xA4 dragon\n\tat the docks";
	game->RunCommand(Note(text));
	ASSERT_EQ(game->GetJournalCount(), entries + 1);
	const GAMJournalEntry* entry = LastEntry(game);
	ASSERT_NE(entry, nullptr);
	EXPECT_EQ(ieDword(entry->Text), NoteBase);
	EXPECT_EQ(entry->Section, uint8_t(JournalSection::User));
	ASSERT_NE(game->GetPlayerNote(entry->Text), nullptr);
	EXPECT_EQ(*game->GetPlayerNote(entry->Text), text);
	// the journal window shows it as any string
	EXPECT_EQ(core->GetString(entry->Text), StringFromUtf8(text.c_str()));
	const uint64_t withNote = ComputeStateHash(*game);
	EXPECT_NE(withNote, before);
	// the next note's strref follows from the notes alone
	game->RunCommand(Note("second"));
	EXPECT_EQ(ieDword(LastEntry(game)->Text), NoteBase + 1);

	// the simulation sidecar keeps the notes (the GAM only their strrefs), in every mode
	const path_t folder = PathJoin(testing::TempDir(), "gemrb-guicommands-notes");
	ASSERT_TRUE(MakeDirectories(folder));
	ASSERT_TRUE(SimulationSave::Write(folder, *game));
	const auto notes = game->GetPlayerNotes();
	game->SetPlayerNotes({});
	EXPECT_EQ(SimulationSave::ApplyRulesState(folder, *game), 2u);
	EXPECT_EQ(game->GetPlayerNotes(), notes);

	// the host deletes an entry by strref, the note with it
	Command remove(CommandVerb::JournalEntry);
	remove.ints = { -1, 0, -1, int32_t(NoteBase + 1) };
	game->RunCommand(remove);
	EXPECT_EQ(game->GetPlayerNotes().size(), 1u);
	EXPECT_EQ(ComputeStateHash(*game), withNote);
}

TEST_F(GUICommandTest, PeerJournalNotesAreBoundedText)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	DeterminismHarness::Tick(game);
	std::string reason;
	std::string longest;
	while (longest.size() + 2 <= MaxJournalNote) longest += "\xC3\xA9"; // two bytes each, over the 512 of other texts
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Note("A note")), &reason)) << reason;
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Note(longest)), &reason)) << reason;
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Note("\xF0\x9F\x90\x89 here", 0, 3, 61434)), &reason)) << reason;
	Command strref(CommandVerb::JournalEntry);
	strref.ints = { int(JournalSection::Main), -1, -1, 1234 };
	Command removeAll(CommandVerb::JournalEntry);
	removeAll.ints = { -1, -1, -1, -1 };
	Command withActor = Note("x");
	withActor.actors.push_back(game->GetPC(0, false)->GetGlobalID());
	const uint64_t before = ComputeStateHash(*game);
	const std::vector<std::pair<const char*, Command>> refused = {
		{ "empty", Note("") },
		{ "too long", Note(longest + "ab") },
		{ "overlong encoding", Note("a\xC0\x80") },
		{ "surrogate", Note("\xED\xA0\x80") },
		{ "past U+10FFFF", Note("\xF4\x90\x80\x80") },
		{ "lone continuation", Note("\x80"
					    "abc") },
		{ "truncated sequence", Note("abc\xE2\x82") },
		{ "control", Note("bell\x07") },
		{ "NUL", Note(std::string("a\0b", 3)) },
		{ "C1 control", Note("\xC2\x85") },
		{ "section", Note("x", 9) },
		{ "chapter", Note("x", 3, 300) },
		{ "feedback past the TLK", Note("x", 3, -1, int(NoteBase)) },
		{ "adding a strref (host only)", strref },
		{ "deleting the journal (host only)", removeAll },
		{ "arguments", withActor },
	};
	for (const auto& entry : refused) {
		EXPECT_FALSE(CheckPeerCommand(*game, Peer(entry.second), &reason)) << entry.first;
		EXPECT_FALSE(ApplyCommand(*game, Peer(entry.second))) << entry.first;
		EXPECT_EQ(ComputeStateHash(*game), before) << entry.first;
	}
	// the notes are bounded in number and size: a full journal refuses more
	size_t added = 0;
	while (ApplyCommand(*game, Peer(Note(longest)))) {
		++added;
		ASSERT_LE(added, MaxNotes);
	}
	EXPECT_LE(added * longest.size(), MaxNoteBytes);
	EXPECT_GT(added, 0u);

	Fuzz(game, { Note("a note"), Note(longest), strref }, 80);
}

TEST_F(GUICommandTest, JournalNotesFromAClientSeatReachEverySeat)
{
	const std::string text = "Ask \xC3\xA9lise about the key";
	const Plan plan = [&](unsigned int tick, Server&) -> std::vector<std::pair<uint8_t, std::vector<Command>>> {
		if (tick == 2) return { { uint8_t(1), { Note(text) } } };
		return {};
	};
	bool checked = false;
	const auto viaLink = RunSession(nullptr, plan, true, 5, [&](Server& server, const ClientWorld* worlds) {
		EXPECT_EQ(server.GetGame()->GetPlayerNotes().size(), 1u);
		ASSERT_NE(worlds, nullptr);
		for (uint8_t seat = 0; seat < 2; ++seat) {
			const Valhalla::DetailBlob* blob = worlds[seat].Detail(0);
			ASSERT_NE(blob, nullptr);
			Valhalla::GameDetail detail;
			ASSERT_TRUE(Valhalla::DecodeGameDetail(blob->bytes, detail));
			ASSERT_EQ(detail.notes.size(), 1u);
			EXPECT_EQ(detail.notes.begin()->first, NoteBase);
			EXPECT_EQ(detail.notes.begin()->second, text);
			ASSERT_FALSE(detail.journal.empty());
			EXPECT_EQ(detail.journal.back().strref, NoteBase);

			// malformed note sections decode safely (or not at all)
			std::mt19937 rng(seat + 81);
			for (int i = 0; i < 2000; ++i) {
				std::vector<uint8_t> bytes = blob->bytes;
				const size_t at = bytes.size() - 1 - rng() % std::min<size_t>(bytes.size() - 1, 60);
				if (rng() % 2) {
					bytes[at] = uint8_t(rng());
				} else {
					bytes.resize(at);
				}
				Valhalla::GameDetail fuzzed;
				if (Valhalla::DecodeGameDetail(bytes, fuzzed)) {
					for (const auto& note : fuzzed.notes) {
						EXPECT_TRUE(Game::ValidPlayerNote(note.second));
					}
				}
			}
		}
		checked = true;
	});
	const auto direct = RunSession(nullptr, plan, false, 5);
	EXPECT_TRUE(checked);
	EXPECT_EQ(viaLink, direct);
	EXPECT_NE(viaLink[1], viaLink[2]);
}

// --- 5. LeaveParty, EndCutScene: host only ----------------------------------------------------

TEST_F(GUICommandTest, LeavePartyAndEndCutSceneAreHostOnly)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	DeterminismHarness::Tick(game);
	Actor* pc1 = game->GetPC(1, false);
	const ieDword id = pc1->GetGlobalID();
	std::string reason;

	// a peer may not, in any form
	const uint64_t before = ComputeStateHash(*game);
	const std::vector<std::pair<const char*, Command>> refused = {
		{ "LeaveParty", PC(CommandVerb::LeaveParty, id) },
		{ "LeaveParty with dialogue", PC(CommandVerb::LeaveParty, id, 2) },
		{ "EndCutScene", Command(CommandVerb::EndCutScene) },
		{ "the LeaveParty action", Command::Action(id, "LeaveParty()") },
	};
	for (const auto& entry : refused) {
		EXPECT_FALSE(CheckPeerCommand(*game, Peer(entry.second), &reason)) << entry.first;
		EXPECT_FALSE(ApplyCommand(*game, Peer(entry.second))) << entry.first;
		EXPECT_EQ(ComputeStateHash(*game), before) << entry.first;
	}
	EXPECT_FALSE(IsPeerAllowedAction("LeaveParty"));
	{
		Command batch(CommandVerb::Batch);
		const std::vector<uint8_t> bytes = SerializeCommands({ PC(CommandVerb::LeaveParty, id) });
		batch.text.assign(bytes.begin(), bytes.end());
		EXPECT_FALSE(CheckPeerCommand(*game, Peer(batch), &reason)) << "in a batch";
	}

	// the host (single player) may: the GUI's commands apply at once
	core->SetCutSceneMode(true);
	ASSERT_TRUE(core->InCutSceneMode());
	game->RunCommand(Command(CommandVerb::EndCutScene));
	EXPECT_FALSE(core->InCutSceneMode());
	const int size = game->GetPartySize(false);
	EXPECT_FALSE(ApplyCommand(*game, PC(CommandVerb::LeaveParty, id, 3))); // no such dialogue mode
	game->RunCommand(PC(CommandVerb::LeaveParty, id));
	EXPECT_EQ(game->GetPartySize(false), size - 1);
	EXPECT_FALSE(pc1->InParty);
	EXPECT_FALSE(ApplyCommand(*game, PC(CommandVerb::LeaveParty, id))); // not in the party any more

	Fuzz(game, { PC(CommandVerb::LeaveParty, game->GetPC(0, false)->GetGlobalID()), Command(CommandVerb::EndCutScene) }, 82);
	EXPECT_EQ(game->GetPartySize(false), size - 1);
}

TEST_F(GUICommandTest, LeavePartyFromAClientSeatIsRefused)
{
	ieDword pc1 = 0;
	const auto setup = [&](Server& server) {
		pc1 = server.GetGame()->GetPC(1, false)->GetGlobalID();
	};
	const Plan plan = [&](unsigned int tick, Server&) -> std::vector<std::pair<uint8_t, std::vector<Command>>> {
		if (tick == 2) return { { uint8_t(1), { PC(CommandVerb::LeaveParty, pc1), Command(CommandVerb::EndCutScene) } } };
		return {};
	};
	bool checked = false;
	const auto viaLink = RunSession(setup, plan, true, 4, [&](Server& server, const ClientWorld*) {
		EXPECT_EQ(server.GetGame()->GetPartySize(false), 2);
		checked = true;
	});
	const auto direct = RunSession(setup, plan, false, 4);
	EXPECT_TRUE(checked);
	EXPECT_EQ(viaLink, direct);
}
}
