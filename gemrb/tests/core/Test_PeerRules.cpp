// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Peer hardening (fork/CLIENT.md §10): what a client seat may make the server do beyond the M4
// verbs. LearnSpell only teaches what a GUI flow teaches; level-up HLA picks stay within the total
// the levels allow and level gains need the experience; text screens are dismissed by serial; the
// sequencer window, the thief's penalty and rumours are server state. For every rule: it works in
// single player, from a client seat over the link it gives the same game as the same commands fed
// directly, refused commands leave the state hash unchanged, and fuzzed payloads decode and check
// safely.
//
// The demo has no class or spell tables: this suite starts the engine with a mod folder of its
// own (ModPath, searched before the demo's override) holding small ones.

#include "DeterminismHarness.h"
#include "LiveGameFixture.h"
#include "ValhallaSeats.h"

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
#include "../../core/Rules5e.h"
#include "../../core/Scriptable/Actor.h"
#include "../../core/Spellbook.h"
#include "../../core/StateHash.h"
#include "../../core/Streams/FileStream.h"
#include "../../core/System/VFS.h"
#include "../../includes/ie_stats.h"
#include "../../sim/ValhallaServer.h"

#include <cstdio>
#include <cstring>
#include <functional>
#include <gtest/gtest.h>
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

	Command Peer(Command cmd, uint8_t seat = 1)
	{
		cmd.seat = seat;
		return cmd;
	}

	Command Learn(ieDword id, const char* spell, int32_t flags = 0, int32_t book = -1, int32_t level = -1)
	{
		Command cmd = PC(CommandVerb::LearnSpell, id, flags, book, level);
		cmd.resref = ResRef(spell);
		return cmd;
	}

	Command Stat(ieDword id, unsigned int stat, int32_t value)
	{
		return PC(CommandVerb::SetStat, id, int32_t(stat), value);
	}

	Command Batch(const std::vector<Command>& parts)
	{
		Command batch(CommandVerb::Batch);
		const std::vector<uint8_t> bytes = SerializeCommands(parts);
		batch.text.assign(bytes.begin(), bytes.end());
		if (!parts.empty()) batch.actors = parts[0].actors;
		return batch;
	}

	Command Fx(ieDword id, EffectOp op, const std::string& opcode, int32_t p1, int32_t p2, const char* res1 = "", const char* source = "")
	{
		Command cmd = PC(CommandVerb::ApplyEffect, id, int32_t(op), p1, p2, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES);
		cmd.resref = ResRef(res1);
		cmd.text = CommandDetail::MakeEffectText(opcode, ResRef(), ResRef(), ResRef(source));
		return cmd;
	}

	constexpr ieDword MAGE = 1;
	constexpr ieDword FIGHTER = 2;
	constexpr ieDword CLERIC = 3;
	constexpr ieDword SORCERER = 19;
}

class PeerRulesTest : public LiveGameTest {
public:
	static path_t ModFolder()
	{
		return PathJoin(testing::TempDir(), "gemrb-peerrules");
	}

	static void SetUpTestSuite()
	{
		const path_t folder = ModFolder();
		ASSERT_TRUE(MakeDirectories(folder));
		// the class tables as the engine reads them (Actor: rows in class ID order, classes.2da with
		// what a class is made of, xpcap and clswpbon), BG2's classes with a few spell columns
		std::string skills = "2DA V1.0\n*\n         DRUIDSPELL CLERICSPELL MAGESPELL BOOKTYPE ABILITIES\n";
		const char* const rows[] = { "UNUSED", "MAGE", "FIGHTER", "CLERIC", "THIEF", "BARD", "PALADIN", "FIGHTER_MAGE", "FIGHTER_CLERIC",
					     "FIGHTER_THIEF", "FIGHTER_MAGE_THIEF", "DRUID", "RANGER", "MAGE_THIEF", "CLERIC_MAGE", "CLERIC_THIEF",
					     "FIGHTER_DRUID", "FIGHTER_MAGE_CLERIC", "CLERIC_RANGER", "SORCERER", "MONK" };
		std::string text = "2DA V1.0\n*\n CLASSID\n";
		std::string xpcap = "2DA V1.0\n0\n VALUE\n";
		std::string bonus = "2DA V1.0\n0\n ZERO_SKILL_THAC0\n";
		for (int id = 1; id < int(sizeof(rows) / sizeof(rows[0])); ++id) {
			const std::string row = rows[id];
			const char* spells = row == "MAGE" ? "*          *           MXSPLWIZ  1" : row == "CLERIC" ? "*          MXSPLPRS    *         1" :
				row == "SORCERER"                                                                   ? "*          *           MXSPLSRC  2" :
														      "*          *           *         0";
			skills += row + " " + spells + (row == "FIGHTER" ? " CLABTF\n" : " *\n");
			text += row + " " + std::to_string(id) + "\n";
			xpcap += row + " -1\n";
			bonus += row + " 0\n";
		}
		skills = std::string("2DA V1.0\n*\n         DRUIDSPELL CLERICSPELL MAGESPELL BOOKTYPE ABILITIES\nUNUSED * * * 0 *\n") +
			skills.substr(skills.find("ABILITIES\n") + 10);
		// level n from (n - 1) * 1000 XP, every class
		std::string xplevel = "2DA V1.0\n0\n ";
		for (int level = 1; level <= 30; ++level) {
			xplevel += " " + std::to_string(level);
		}
		xplevel += "\n";
		for (int id = 1; id < int(sizeof(rows) / sizeof(rows[0])); ++id) {
			xplevel += rows[id];
			for (int level = 1; level <= 30; ++level) {
				xplevel += " " + std::to_string((level - 1) * 1000);
			}
			xplevel += "\n";
		}
		WriteText(folder, "xplevel.2da", xplevel);
		WriteText(folder, "clskills.2da", skills);
		WriteText(folder, "clastext.2da", text);
		WriteText(folder, "xpcap.2da", xpcap);
		WriteText(folder, "clswpbon.2da", bonus);
		WriteText(folder, "classes.2da",
			  "2DA V1.0\n*\n                     SAVE       MULTI   MC_WAS_ID  CONBONLVL\n"
			  "FIGHTER              SAVEWAR    0       0x0008     9\n"
			  "RANGER               SAVEWAR    0       0x0100     9\n"
			  "PALADIN              SAVEWAR    0       -1         9\n"
			  "CLERIC               SAVEPRS    0       0x0020     9\n"
			  "DRUID                SAVEPRS    0       0x0080     9\n"
			  "MAGE                 SAVEWIZ    0       0x0010     10\n"
			  "THIEF                SAVEROG    0       0x0040     10\n"
			  "BARD                 SAVEROG    0       -1         10\n"
			  "FIGHTER_THIEF        *          10      -1         9\n"
			  "FIGHTER_CLERIC       *          6       -1         9\n"
			  "FIGHTER_MAGE         *          3       -1         9\n"
			  "MAGE_THIEF           *          9       -1         10\n"
			  "CLERIC_MAGE          *          5       -1         9\n"
			  "CLERIC_THIEF         *          12      -1         9\n"
			  "FIGHTER_DRUID        *          1026    -1         9\n"
			  "CLERIC_RANGER        *          2052    -1         9\n"
			  "FIGHTER_MAGE_THIEF   *          11      -1         9\n"
			  "FIGHTER_MAGE_CLERIC  *          7       -1         9\n"
			  "SORCERER             SAVEWIZ    0       -1         10\n"
			  "MONK                 SAVEMONK   0       -1         9\n");
		WriteText(folder, "effects.ids",
			  "0xc Damage\n0x93 Spell:Learn\n0xe8 CastSpellOnCondition\n0xe9 Proficiency\n0x100 Sequencer:Store\n0x101 Sequencer:Create\n0x139 HLA\n");
		WriteText(folder, "clabtf.2da", "2DA V1.0\n****\n          1          2\nABILITY1  GA_SPIN901 ****\nABILITY2  ****       SPIN902\n");
		// the sorcerer's spells to choose: 2 first-level spells at level 1, 3 at 2, a second-level one at 3
		WriteText(folder, "splsrckn.2da", "2DA V1.0\n0\n   1 2\n1  2 0\n2  3 0\n3  3 1\n");
		// the wizard's spells to learn (LUSpellSelection) and its slots: a second-level slot at 3
		WriteText(folder, "splwizkn.2da", "2DA V1.0\n0\n   1 2\n1  1 0\n2  2 0\n3  3 1\n");
		WriteText(folder, "mxsplwiz.2da", "2DA V1.0\n0\n   1 2\n1  1 0\n2  2 0\n3  2 1\n");
		WriteText(folder, "spells.2da", "2DA V1.0\n0\n       1 2\nMAGE   4 1\nPRIEST 2 0\n");
		WriteText(folder, "lutf0.2da",
			  "2DA V1.0\n*\n   ABILITY ICON STRREF MIN_LEV MAX_LEVEL NUM_ALLOWED PREREQUISITE EXCLUDED_BY ALIGNMENT_RESTRICT\n"
			  "1  GA_SPIN903 * * 10 99 1 * * *\n2  AP_SPIN904 * * 10 99 99 * * *\n");
		// HLAs from level 10, one per two levels (fighter/mages: their levels together, one per three)
		WriteText(folder, "lunumab.2da",
			  "2DA V1.0\n0\n              FIRST_LEVEL RATE\nFIGHTER       10          2\nFIGHTER_MAGE  0           3\n"
			  "MULTI2FIGHTER 10          3\nMULTI2MAGE    12          3\n");
		WriteText(folder, "luabbr.2da", "2DA V1.0\n*\n             ABBREV\nFIGHTER      Tf0\nFIGHTER_MAGE Tf0\n");
		StartEngine({ { "ModPath", folder } });
		Globals::Get().Init(true);
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
	}

	static void TearDownTestSuite()
	{
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		LiveGameTest::TearDownTestSuite();
	}

protected:
	static void WriteCached(const char* name, const std::vector<char>& bytes)
	{
		std::unique_ptr<DataStream> out { core->GetCache().Create(name) };
		ASSERT_TRUE(out);
		out->Write(bytes.data(), bytes.size());
	}

	static std::vector<char> ReadResource(const char* name, SClass_ID type)
	{
		DataStream* in = gamedata->GetResourceStream(StringView(name), type);
		EXPECT_NE(in, nullptr);
		if (!in) return {};
		std::vector<char> bytes(in->Size());
		in->Read(bytes.data(), bytes.size());
		delete in;
		return bytes;
	}

	// test spells from detect.spl: wizard SPWI101-104 and 201, priest SPPR101 (any) and 102
	// (druids only), innates SPIN901-903 and the sequencer's SPWI420D; a scroll of SPWI201
	static void WriteData()
	{
		const std::vector<char> detect = ReadResource("detect", IE_SPL_CLASS_ID);
		ASSERT_FALSE(detect.empty());
		struct Made {
			const char* name;
			int type;
			int level;
			int priestType;
		};
		const Made spells[] = {
			{ "spwi101.spl", 1, 1, 0 },
			{ "spwi102.spl", 1, 1, 0 },
			{ "spwi103.spl", 1, 1, 0 },
			{ "spwi104.spl", 1, 1, 0 },
			{ "spwi201.spl", 1, 2, 0 },
			{ "sppr101.spl", 2, 1, 0 },
			{ "sppr102.spl", 2, 1, 0x4000 },
			{ "spin901.spl", 4, 1, 0 },
			{ "spin902.spl", 4, 1, 0 },
			{ "spin903.spl", 4, 1, 0 },
			{ "spin904.spl", 4, 1, 0 },
			{ "spwi420d.spl", 4, 1, 0 },
		};
		for (const Made& made : spells) {
			std::vector<char> copy = detect;
			copy[0x1c] = char(made.type);
			copy[0x1d] = 0;
			copy[0x1e] = 0; // no exclusions
			copy[0x1f] = 0;
			copy[0x20] = char(made.priestType & 0xff);
			copy[0x21] = char(made.priestType >> 8);
			copy[0x34] = char(made.level);
			WriteCached(made.name, copy);
		}

		// a scroll (itemtype.2da SCROLL) whose second header teaches SPWI201 (opcode 147)
		std::vector<char> scroll = ReadResource("ruby", IE_ITM_CLASS_ID);
		ASSERT_EQ(scroll.size(), 0x72u);
		scroll[0x1c] = 11;
		scroll[0x1d] = 0;
		auto put16 = [](std::vector<char>& b, size_t at, unsigned v) {
			b[at] = char(v & 0xff);
			b[at + 1] = char(v >> 8);
		};
		auto put32 = [&](std::vector<char>& b, size_t at, unsigned v) {
			put16(b, at, v & 0xffff);
			put16(b, at + 2, v >> 16);
		};
		put32(scroll, 0x64, 0x72); // extended headers
		put16(scroll, 0x68, 2);
		put32(scroll, 0x6a, 0x72 + 2 * 56); // features
		put16(scroll, 0x6e, 0);
		put16(scroll, 0x70, 0);
		for (unsigned h = 0; h < 2; ++h) {
			std::vector<char> header(56, 0);
			header[0] = 3; // magical
			header[0xc] = 1; // self
			put16(header, 0x1e, 1);
			put16(header, 0x20, h);
			scroll.insert(scroll.end(), header.begin(), header.end());
		}
		for (unsigned f = 0; f < 2; ++f) {
			std::vector<char> feature(48, 0);
			put16(feature, 0, f == 0 ? 0xc : 0x93);
			feature[2] = 1;
			feature[0xc] = 1;
			feature[0x12] = 100;
			const char* spell = f == 0 ? "" : "SPWI201";
			memcpy(feature.data() + 0x14, spell, strlen(spell));
			scroll.insert(scroll.end(), feature.begin(), feature.end());
		}
		WriteCached("tstscrl.itm", scroll);
	}

	static int GiveItem(Actor* pc, const char* name)
	{
		auto* item = new CREItem();
		if (!CreateItemCore(item, ResRef(name), 1, 0, 0)) return -1;
		if (pc->inventory.AddSlotItem(item, SLOT_ONLYINVENTORY) != ASI_SUCCESS) return -1;
		return pc->inventory.FindItem(ResRef(name), 0);
	}

	static EffectRef& HLARef()
	{
		static EffectRef ref = { "HLA", -1 };
		return ref;
	}

	static unsigned int HLAs(const Actor* actor)
	{
		return actor->fxqueue.CountEffects(HLARef(), ieDword(-1), ieDword(-1));
	}

	static void MakeClass(Actor* actor, ieDword cls, ieDword level)
	{
		actor->SetBase(IE_CLASS, cls);
		actor->SetBase(IE_LEVEL, level);
		actor->SetBase(IE_LEVEL2, 0);
		actor->SetBase(IE_LEVEL3, 0);
		actor->SetBase(IE_XP, 99999999);
	}

	static Game* Load()
	{
		Game* game = DeterminismHarness::LoadDemoGame();
		if (!game) return nullptr;
		DeterminismHarness::Tick(game);
		WriteData();
		return game;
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
	 * after the start; done(server, worlds) at the end (worlds only with the link). Returns the
	 * state hash after every tick.
	 */
	using Plan = std::function<std::vector<std::pair<uint8_t, std::vector<Command>>>(unsigned int, Server&)>;
	static std::vector<uint64_t> RunSession(const std::function<void(Server&)>& setup, const Plan& plan, bool link, unsigned int ticks,
						const std::function<void(Server&, ClientWorld*)>& done = nullptr,
						const std::function<void(unsigned int, Server&, ClientWorld*)>& afterTick = nullptr)
	{
		std::vector<uint64_t> hashes;
		Server server;
		std::string error;
		EXPECT_TRUE(server.Start(Config(), &error)) << error;
		if (!server.Started()) return hashes;
		HandOutParty(server);
		WriteData();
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
				}
			}
			if (afterTick) afterTick(tick, server, link ? worlds : nullptr);
			if (link) {
				for (uint8_t seat = 0; seat < 2; ++seat) worlds[seat].TakeEvents();
			}
			hashes.push_back(server.StateHash());
		}
		if (done) done(server, link ? worlds : nullptr);
		return hashes;
	}
};

// --- 1. LearnSpell --------------------------------------------------------------------------

// single player (the host seat): any spell, as the console can; scribing a scroll uses it up
TEST_F(PeerRulesTest, LearnSpellInSinglePlayer)
{
	Game* game = Load();
	ASSERT_NE(game, nullptr);
	Actor* pc = game->GetPC(0, false);
	MakeClass(pc, MAGE, 5);
	const ieDword id = pc->GetGlobalID();

	EXPECT_EQ(game->RunCommand(Learn(id, "SPWI104")), LSR_OK);
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("SPWI104")));

	const int slot = GiveItem(pc, "tstscrl");
	ASSERT_GE(slot, 0);
	EXPECT_EQ(CommandDetail::ScrollSpell(pc, slot), ResRef("SPWI201"));
	EXPECT_EQ(CommandDetail::ScrollSpell(pc, slot + 1), ResRef());
	Command scribe = Batch({ Learn(id, "SPWI201", LS_ADDXP), PC(CommandVerb::InventoryItem, id, slot, 1, 0, 1) });
	scribe.seat = game->GetCommandQueue().hostSeat;
	ASSERT_TRUE(ApplyCommand(*game, scribe));
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("SPWI201")));
	EXPECT_EQ(pc->inventory.GetSlotItem(unsigned(slot)), nullptr);
}

// what a peer may learn, and what it may not
TEST_F(PeerRulesTest, PeerLearnSpellIsWhatTheGUITeaches)
{
	Game* game = Load();
	ASSERT_NE(game, nullptr);
	ASSERT_GE(game->GetPartySize(false), 2);
	Actor* sorcerer = game->GetPC(0, false);
	Actor* mage = game->GetPC(1, false);
	MakeClass(sorcerer, SORCERER, 1);
	MakeClass(mage, MAGE, 5);
	const ieDword sid = sorcerer->GetGlobalID();
	const ieDword mid = mage->GetGlobalID();
	const int scroll = GiveItem(mage, "tstscrl");
	ASSERT_GE(scroll, 0);
	const int sorcererScroll = GiveItem(sorcerer, "tstscrl");
	ASSERT_GE(sorcererScroll, 0);
	const Actor* stranger = Stranger(game);
	ASSERT_NE(stranger, nullptr);
	std::string reason;

	const uint64_t before = ComputeStateHash(*game);
	std::vector<std::pair<const char*, Command>> refused;
	refused.emplace_back("any spell", Learn(mid, "SPWI104"));
	refused.emplace_back("a scroll not used up", Learn(mid, "SPWI201", LS_STATS | LS_ADDXP));
	refused.emplace_back("a scroll of another spell", Batch({ Learn(mid, "SPWI104", LS_STATS), PC(CommandVerb::InventoryItem, mid, scroll, 1, 0, 1) }));
	refused.emplace_back("a scroll in no slot", Batch({ Learn(mid, "SPWI201", LS_STATS), PC(CommandVerb::InventoryItem, mid, scroll + 1, 1, 0, 1) }));
	refused.emplace_back("the stack used up", Batch({ Learn(mid, "SPWI201", LS_STATS), PC(CommandVerb::InventoryItem, mid, scroll, 0, 0, 1) }));
	refused.emplace_back("a scroll memorised", Batch({ Learn(mid, "SPWI201", LS_MEMO), PC(CommandVerb::InventoryItem, mid, scroll, 1, 0, 1) }));
	refused.emplace_back("a sorcerer's scroll", Batch({ Learn(sid, "SPWI201", LS_STATS), PC(CommandVerb::InventoryItem, sid, sorcererScroll, 1, 0, 1) }));
	refused.emplace_back("a mage's level-up pick", Learn(mid, "SPWI101"));
	refused.emplace_back("a pick of a level not given", Learn(sid, "SPWI201"));
	refused.emplace_back("a pick not in the lists", Learn(sid, "detect"));
	refused.emplace_back("a pick with flags", Learn(sid, "SPWI101", LS_MEMO));
	refused.emplace_back("a priest spell for a sorcerer", Learn(sid, "SPPR101"));
	refused.emplace_back("an innate not due", Learn(sid, "SPIN901", LS_MEMO));
	refused.emplace_back("a sequencer not stored", Learn(mid, "SPWI420D", LS_MEMO));
	refused.emplace_back("someone else", Learn(stranger->GetGlobalID(), "SPWI101"));
	refused.emplace_back("a path", Learn(sid, "../x"));
	refused.emplace_back("bad book", Learn(sid, "SPWI101", 0, 9));
	refused.emplace_back("bad flags", Learn(sid, "SPWI101", 0x100));
	refused.emplace_back("no actor", Command(CommandVerb::LearnSpell));
	{
		Command three = Learn(sid, "SPWI101");
		three.ints[3] = 7;
		refused.emplace_back("a fourth argument", three);
	}
	for (const auto& entry : refused) {
		EXPECT_FALSE(CheckPeerCommand(*game, Peer(entry.second), &reason)) << entry.first;
		EXPECT_FALSE(ApplyCommand(*game, Peer(entry.second))) << entry.first;
		EXPECT_EQ(ComputeStateHash(*game), before) << entry.first;
	}

	// scribing: learnt and the scroll used, in one batch
	EXPECT_TRUE(ApplyCommand(*game, Peer(Batch({ Learn(mid, "SPWI201", LS_ADDXP), PC(CommandVerb::InventoryItem, mid, scroll, 1, 0, 1) }))));
	EXPECT_TRUE(mage->spellbook.KnowSpell(ResRef("SPWI201")));
	EXPECT_EQ(mage->inventory.GetSlotItem(unsigned(scroll)), nullptr);

	// a sorcerer of level 1 chooses two first-level spells, no more (the known table)
	EXPECT_TRUE(ApplyCommand(*game, Peer(Learn(sid, "SPWI101"))));
	EXPECT_TRUE(ApplyCommand(*game, Peer(Learn(sid, "SPWI102"))));
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Learn(sid, "SPWI103")), &reason)) << "the table is full";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Learn(sid, "SPWI101")), &reason)) << "known";
	// its level-up to 2 gives one more, to 3 another first-level one and a second-level one
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Batch({ Stat(sid, IE_LEVEL, 2), Learn(sid, "SPWI103") })), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Batch({ Stat(sid, IE_LEVEL, 2), Learn(sid, "SPWI103"), Learn(sid, "SPWI104") })), &reason)) << "two picks for one";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Batch({ Stat(sid, IE_LEVEL, 2), Learn(sid, "SPWI201") })), &reason)) << "no second level yet";
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Batch({ Stat(sid, IE_LEVEL, 3), Learn(sid, "SPWI103"), Learn(sid, "SPWI201") })), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Batch({ Learn(sid, "SPWI103"), Learn(sid, "SPWI104") })), &reason)) << "no level-up";
	ASSERT_TRUE(ApplyCommand(*game, Peer(Batch({ Stat(sid, IE_LEVEL, 2), Learn(sid, "SPWI103") }))));
	EXPECT_TRUE(sorcerer->spellbook.KnowSpell(ResRef("SPWI103")));

	// a memorising priest learns its list up to the level it has slots for, not the druids' spells
	MakeClass(sorcerer, CLERIC, 1);
	sorcerer->spellbook.SetMemorizableSpellsCount(0, IE_SPELL_TYPE_PRIEST, 0, false);
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Learn(sid, "SPPR101")), &reason)) << "no slots";
	Command slots = Stat(sid, CommandDetail::MemorizableSlotsStat | IE_SPELL_TYPE_PRIEST << 4 | 0, 1);
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Batch({ slots, Learn(sid, "SPPR101") })), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Batch({ slots, Learn(sid, "SPPR102") })), &reason)) << "a druid spell";

	// innates: a class ability at its level (GA_ and SPIN entries), an HLA, a stored sequencer's
	MakeClass(sorcerer, FIGHTER, 1);
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Learn(sid, "SPIN901", LS_MEMO)), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Learn(sid, "SPIN902", LS_MEMO)), &reason)) << "level 2's";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Learn(sid, "SPIN903", LS_MEMO)), &reason)) << "no HLA below level";
	MakeClass(sorcerer, FIGHTER, 20);
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Learn(sid, "SPIN902", LS_MEMO)), &reason)) << reason;
	// an HLA innate goes with its HLA effect (LUHLASelection), which counts the pick
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Learn(sid, "SPIN903", LS_MEMO)), &reason)) << "an HLA without its count";
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Batch({ Learn(sid, "SPIN903", LS_MEMO), Fx(sid, EffectOp::Apply, "HLA", 1, 0, "SPIN903") })), &reason)) << reason;
	// the engine grants the clab's abilities with the level (Actor::ApplyClab); else the GUI's learn
	if (!sorcerer->spellbook.KnowSpell(ResRef("SPIN901"))) {
		ASSERT_TRUE(ApplyCommand(*game, Peer(Learn(sid, "SPIN901", LS_MEMO))));
	}
	ASSERT_TRUE(sorcerer->spellbook.KnowSpell(ResRef("SPIN901")));
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Learn(sid, "SPIN901", LS_MEMO)), &reason)) << "known: another use is a memorisation";
	Command store = Fx(mid, EffectOp::Apply, "Sequencer:Store", 0, 0, "SPWI101", "SPWI420");
	store.seat = game->GetCommandQueue().hostSeat;
	ASSERT_TRUE(ApplyCommand(*game, store));
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Learn(mid, "SPWI420D", LS_MEMO)), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Learn(mid, "SPWI420D", LS_ADDXP)), &reason)) << "flags";
}

// a memorising mage's level-up picks (LevelUp.py's LUSpellSelection, BG2 and the EEs): the known
// table's increase at the levels its slots reach, a newly castable level's whole count
TEST_F(PeerRulesTest, MemorisingMageLevelUpPicksFollowTheKnownTable)
{
	Game* game = Load();
	ASSERT_NE(game, nullptr);
	Actor* mage = game->GetPC(1, false);
	MakeClass(mage, MAGE, 1);
	const ieDword mid = mage->GetGlobalID();
	const std::string gameType = core->config.GameType;
	core->config.GameType = "bg2";
	std::string reason;

	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Batch({ Stat(mid, IE_LEVEL, 2), Learn(mid, "SPWI101") })), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Batch({ Stat(mid, IE_LEVEL, 2), Learn(mid, "SPWI101"), Learn(mid, "SPWI102") })), &reason)) << "two picks for one";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Batch({ Stat(mid, IE_LEVEL, 2), Learn(mid, "SPWI201") })), &reason)) << "no second-level slot yet";
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Batch({ Stat(mid, IE_LEVEL, 3), Learn(mid, "SPWI101"), Learn(mid, "SPWI102"), Learn(mid, "SPWI201") })), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Batch({ Stat(mid, IE_LEVEL, 3), Learn(mid, "SPWI101"), Learn(mid, "SPWI102"), Learn(mid, "SPWI103") })), &reason)) << "three first-level picks";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Learn(mid, "SPWI101")), &reason)) << "no level-up";
	// another game's mage learns from scrolls only (LevelUp.py leaves it out)
	core->config.GameType = "iwd";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Batch({ Stat(mid, IE_LEVEL, 2), Learn(mid, "SPWI101") })), &reason)) << "not BG2";
	core->config.GameType = "bg2";
	EXPECT_TRUE(ApplyCommand(*game, Peer(Batch({ Stat(mid, IE_LEVEL, 2), Learn(mid, "SPWI101") }))));
	EXPECT_TRUE(mage->spellbook.KnowSpell(ResRef("SPWI101")));
	core->config.GameType = gameType;
}

// from a client seat over the link: the same game as the same commands fed straight in
TEST_F(PeerRulesTest, LearnSpellFromAClientSeatMatchesTheDirectFeed)
{
	ieDword pc1 = 0;
	ieDword pc0 = 0;
	const auto setup = [&](Server& server) {
		Game* game = server.GetGame();
		pc0 = game->GetPC(0, false)->GetGlobalID();
		pc1 = game->GetPC(1, false)->GetGlobalID();
		MakeClass(game->GetPC(1, false), SORCERER, 1);
		MakeClass(game->GetPC(0, false), SORCERER, 1);
	};
	const Plan plan = [&](unsigned int tick, Server&) -> std::vector<std::pair<uint8_t, std::vector<Command>>> {
		if (tick == 2) return { { uint8_t(1), { Learn(pc1, "SPWI101"), Learn(pc1, "SPWI102"), Learn(pc1, "SPWI103") } } };
		if (tick == 4) return { { uint8_t(1), { Learn(pc0, "SPWI101"), Learn(pc1, "SPWI104", LS_MEMO) } } };
		if (tick == 6) return { { uint8_t(1), { Batch({ Stat(pc1, IE_LEVEL, 2), Learn(pc1, "SPWI104") }) } } };
		return {};
	};
	bool checked = false;
	const auto viaLink = RunSession(setup, plan, true, 8, [&](Server& server, ClientWorld*) {
		const Game* game = server.GetGame();
		const Actor* actor = game->GetPC(1, false);
		EXPECT_TRUE(actor->spellbook.KnowSpell(ResRef("SPWI101")));
		EXPECT_TRUE(actor->spellbook.KnowSpell(ResRef("SPWI102")));
		EXPECT_FALSE(actor->spellbook.KnowSpell(ResRef("SPWI103"))); // over the table
		EXPECT_TRUE(actor->spellbook.KnowSpell(ResRef("SPWI104"))); // the level-up's
		EXPECT_FALSE(game->GetPC(0, false)->spellbook.KnowSpell(ResRef("SPWI101"))); // another seat's
		checked = true;
	});
	const auto direct = RunSession(setup, plan, false, 8);
	EXPECT_TRUE(checked);
	ASSERT_EQ(viaLink.size(), 8u);
	EXPECT_EQ(viaLink, direct);
	EXPECT_NE(viaLink[0], viaLink[2]);
}

// fuzzed LearnSpell payloads and scroll batches: they decode or not, and checking and applying them never breaks
TEST_F(PeerRulesTest, FuzzedLearnSpellChecksSafely)
{
	Game* game = Load();
	ASSERT_NE(game, nullptr);
	Actor* pc = game->GetPC(0, false);
	MakeClass(pc, SORCERER, 3);
	const ieDword id = pc->GetGlobalID();
	const int scroll = GiveItem(pc, "tstscrl");
	ASSERT_GE(scroll, 0);
	const std::vector<Command> seeds = {
		Learn(id, "SPWI101"),
		Learn(id, "SPIN901", LS_MEMO),
		Batch({ Learn(id, "SPWI201", LS_ADDXP), PC(CommandVerb::InventoryItem, id, scroll, 1, 0, 1) }),
		Batch({ Stat(id, IE_LEVEL, 4), Learn(id, "SPWI102"), Learn(id, "SPWI201") }),
	};
	Fuzz(game, seeds, 91);
}


// --- 2. Level-up: HLAs within the total the levels allow ------------------------------------

// lunumab.2da: a fighter has (level - 9) / 2 HLAs in all; a level-up batch's levels count
TEST_F(PeerRulesTest, HLAPicksStayWithinTheLevelsAllowance)
{
	Game* game = Load();
	ASSERT_NE(game, nullptr);
	Actor* pc = game->GetPC(0, false);
	MakeClass(pc, FIGHTER, 11);
	const ieDword id = pc->GetGlobalID();
	const Command hla = Fx(id, EffectOp::Apply, "HLA", 1, 0, "SPIN904");
	std::string reason;

	// level 11: one
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(hla), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Batch({ hla, hla })), &reason)) << "two for level 11";
	ASSERT_TRUE(ApplyCommand(*game, Peer(hla)));
	const uint64_t before = ComputeStateHash(*game);
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(hla), &reason)) << "the allowance is used";
	EXPECT_FALSE(ApplyCommand(*game, Peer(hla)));
	Command spell = PC(CommandVerb::ApplySpell, id);
	spell.resref = ResRef("SPIN904");
	EXPECT_FALSE(ApplyCommand(*game, Peer(Batch({ spell, hla })))) << "the spell with its count";
	EXPECT_FALSE(ApplyCommand(*game, Peer(spell))) << "the spell without its count";
	EXPECT_EQ(ComputeStateHash(*game), before);

	// the level-up to 13 gives one more, in the same batch as its levels
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Batch({ Stat(id, IE_LEVEL, 13), spell, hla })), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Batch({ Stat(id, IE_LEVEL, 13), hla, hla })), &reason)) << "two for two levels";
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Batch({ Stat(id, IE_LEVEL, 12), hla })), &reason)) << "one level";
	ASSERT_TRUE(ApplyCommand(*game, Peer(Batch({ Stat(id, IE_LEVEL, 13), hla }))));
	EXPECT_EQ(HLAs(pc), 2u);

	// a fighter/mage 12/12: (3 + 1) / 3; none while the mage is below its first level
	ASSERT_GE(game->GetPartySize(false), 2);
	Actor* multi = game->GetPC(1, false);
	const ieDword mid = multi->GetGlobalID();
	const Command multiHLA = Fx(mid, EffectOp::Apply, "HLA", 1, 0, "SPIN904");
	MakeClass(multi, 7, 12); // FIGHTER_MAGE
	multi->SetBase(IE_LEVEL2, 11);
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(multiHLA), &reason)) << "the mage below 12";
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Batch({ Stat(mid, IE_LEVEL2, 12), multiHLA })), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Batch({ Stat(mid, IE_LEVEL2, 12), multiHLA, multiHLA })), &reason)) << "one for 12/12";

	// the host keeps full rights (the console)
	Command host = hla;
	host.seat = game->GetCommandQueue().hostSeat;
	MakeClass(pc, FIGHTER, 1);
	EXPECT_TRUE(ApplyCommand(*game, host));
}

// over the link: the HLA picks a seat sends give the same game as the same commands fed in
TEST_F(PeerRulesTest, HLAPicksFromAClientSeatMatchTheDirectFeed)
{
	ieDword pc1 = 0;
	const auto setup = [&](Server& server) {
		Actor* actor = server.GetGame()->GetPC(1, false);
		pc1 = actor->GetGlobalID();
		MakeClass(actor, FIGHTER, 11);
	};
	const Plan plan = [&](unsigned int tick, Server&) -> std::vector<std::pair<uint8_t, std::vector<Command>>> {
		const Command hla = Fx(pc1, EffectOp::Apply, "HLA", 1, 0, "SPIN904");
		if (tick == 2) return { { uint8_t(1), { hla, hla } } };
		if (tick == 4) return { { uint8_t(1), { Batch({ Stat(pc1, IE_LEVEL, 13), hla, hla }) } } };
		if (tick == 6) return { { uint8_t(1), { Batch({ Stat(pc1, IE_LEVEL, 13), hla }) } } };
		return {};
	};
	bool checked = false;
	const auto viaLink = RunSession(setup, plan, true, 8, [&](Server& server, ClientWorld*) {
		const Actor* actor = server.GetGame()->GetPC(1, false);
		EXPECT_EQ(HLAs(actor), 2u);
		EXPECT_EQ(actor->GetBase(IE_LEVEL), 13u);
		checked = true;
	});
	const auto direct = RunSession(setup, plan, false, 8);
	EXPECT_TRUE(checked);
	EXPECT_EQ(viaLink, direct);
}

TEST_F(PeerRulesTest, FuzzedHLAPicksCheckSafely)
{
	Game* game = Load();
	ASSERT_NE(game, nullptr);
	Actor* pc = game->GetPC(0, false);
	MakeClass(pc, FIGHTER, 15);
	const ieDword id = pc->GetGlobalID();
	Command spell = PC(CommandVerb::ApplySpell, id);
	spell.resref = ResRef("SPIN904");
	const Command hla = Fx(id, EffectOp::Apply, "HLA", 1, 0, "SPIN904");
	Fuzz(game, { hla, Batch({ Stat(id, IE_LEVEL, 17), spell, hla }), Batch({ Learn(id, "SPIN903", LS_MEMO), Fx(id, EffectOp::Apply, "HLA", 1, 0, "SPIN903") }) }, 92);
}


// a level gain from a peer only to a level the experience gives (xplevel.2da)
TEST_F(PeerRulesTest, LevelGainsNeedTheExperience)
{
	Game* game = Load();
	ASSERT_NE(game, nullptr);
	Actor* pc = game->GetPC(0, false);
	MakeClass(pc, FIGHTER, 2);
	pc->SetBase(IE_XP, 2500);
	const ieDword id = pc->GetGlobalID();
	std::string reason;
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Stat(id, IE_LEVEL, 3)), &reason)) << reason;
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Stat(id, IE_LEVEL, 1)), &reason)) << reason;
	const uint64_t before = ComputeStateHash(*game);
	EXPECT_FALSE(ApplyCommand(*game, Peer(Stat(id, IE_LEVEL, 4)))) << "4000 XP needed";
	EXPECT_FALSE(ApplyCommand(*game, Peer(Batch({ Stat(id, IE_XP, 1500), Stat(id, IE_LEVEL, 3) })))) << "the batch's XP counts";
	EXPECT_EQ(ComputeStateHash(*game), before);
	// a fighter/mage: a class's level from all the XP at most
	MakeClass(pc, 7, 2);
	pc->SetBase(IE_LEVEL2, 2);
	pc->SetBase(IE_XP, 2500);
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Batch({ Stat(id, IE_LEVEL, 3), Stat(id, IE_LEVEL2, 3) })), &reason)) << reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Stat(id, IE_LEVEL2, 4)), &reason));
	// the host keeps full rights
	Command host = Stat(id, IE_LEVEL, 9);
	host.seat = game->GetCommandQueue().hostSeat;
	EXPECT_TRUE(ApplyCommand(*game, host));
	EXPECT_EQ(pc->GetBase(IE_LEVEL), 9u);
}

// --- 3. Text screens: dismissed by serial, once -------------------------------------------

namespace {
	Command Dismiss(uint32_t serial)
	{
		Command cmd(CommandVerb::DismissTextScreen);
		cmd.ints[0] = int32_t(serial);
		return cmd;
	}

	Command Pause(bool on, uint8_t seat)
	{
		Command cmd(CommandVerb::Pause);
		cmd.ints[0] = on;
		cmd.ints[1] = PF_QUIET | PF_FORCED;
		cmd.seat = seat;
		return cmd;
	}
}

// single player: the screen pauses, its Done lifts that pause once; a late Done lifts nothing
TEST_F(PeerRulesTest, TextScreenDismissalLiftsItsPauseOnce)
{
	Game* game = Load();
	ASSERT_NE(game, nullptr);
	// the demo's first script (IncrementChapter) opened the chapter screen: the first serial
	const uint32_t serial = game->OpenTextScreen();
	EXPECT_EQ(serial, 1u);
	EXPECT_TRUE(game->IsPaused());
	const uint32_t first = serial - 1;
	// a wrong serial, the old one, or a malformed one from a peer: nothing
	const uint64_t before = ComputeStateHash(*game);
	EXPECT_FALSE(ApplyCommand(*game, Peer(Dismiss(serial + 1))));
	EXPECT_FALSE(ApplyCommand(*game, Peer(Dismiss(first))));
	std::string reason;
	Command malformed = Dismiss(serial);
	malformed.actors.push_back(game->GetPC(0, false)->GetGlobalID());
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(malformed), &reason));
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(Dismiss(0)), &reason));
	EXPECT_TRUE(game->IsPaused());
	EXPECT_EQ(ComputeStateHash(*game), before);

	// the first Done (any seat: co-op)
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(Dismiss(serial)), &reason)) << reason;
	EXPECT_TRUE(ApplyCommand(*game, Peer(Dismiss(serial))));
	EXPECT_FALSE(game->IsPaused());
	EXPECT_EQ(game->OpenTextScreen(), 0u);
	// another player pauses; the second seat's late Done does not lift it
	ASSERT_TRUE(ApplyCommand(*game, Pause(true, 0)));
	EXPECT_TRUE(game->IsPaused());
	const uint64_t paused = ComputeStateHash(*game);
	EXPECT_FALSE(ApplyCommand(*game, Peer(Dismiss(serial), 2)));
	EXPECT_TRUE(game->IsPaused());
	EXPECT_EQ(ComputeStateHash(*game), paused);
	ASSERT_TRUE(ApplyCommand(*game, Pause(false, 0)));

	// an unpause closes the open screen too: its Done after that lifts no later pause
	game->StartTextScreen();
	const uint32_t third = game->OpenTextScreen();
	ASSERT_TRUE(ApplyCommand(*game, Pause(false, 0)));
	EXPECT_EQ(game->OpenTextScreen(), 0u);
	ASSERT_TRUE(ApplyCommand(*game, Pause(true, 0)));
	EXPECT_FALSE(ApplyCommand(*game, Peer(Dismiss(third))));
	EXPECT_TRUE(game->IsPaused());
}

// over the link: the screen reaches both seats (and one that joins later) with its serial; the
// first seat's Done closes it, the other's later Done and a pause between them are as fed directly
TEST_F(PeerRulesTest, TextScreenFromClientSeatsMatchesTheDirectFeed)
{
	// the demo's chapter screen (its first script, IncrementChapter) opens within the first ticks
	uint32_t serial = 0;
	const Plan plan = [&](unsigned int tick, Server& server) -> std::vector<std::pair<uint8_t, std::vector<Command>>> {
		if (tick == 5) {
			serial = server.GetGame()->OpenTextScreen();
			return { { uint8_t(1), { Dismiss(serial) } } };
		}
		if (tick == 6) return { { uint8_t(0), { Pause(true, 0) } } };
		if (tick == 7) return { { uint8_t(0), { Dismiss(serial) } } }; // the late Done
		return {};
	};
	bool shown = false;
	bool checked = false;
	const auto viaLink = RunSession(
		nullptr, plan, true, 9,
		[&](Server& server, ClientWorld* worlds) {
			EXPECT_TRUE(server.GetGame()->IsPaused()) << "the late Done lifted the pause seat 0 made";
			EXPECT_EQ(server.GetGame()->OpenTextScreen(), 0u);
			for (int seat = 0; seat < 2; ++seat) {
				EXPECT_EQ(worlds[seat].LatestTextScreen().serial, serial);
				EXPECT_FALSE(worlds[seat].LatestTextScreen().open);
				EXPECT_EQ(worlds[seat].LatestTextScreen().count, 1u);
			}
			checked = true;
		},
		[&](unsigned int tick, Server& server, ClientWorld* worlds) {
			if (tick == 4 && worlds) {
				const uint32_t open = server.GetGame()->OpenTextScreen();
				shown = open && worlds[0].LatestTextScreen().open && worlds[0].LatestTextScreen().serial == open && worlds[1].LatestTextScreen().open;
			}
		});
	const auto direct = RunSession(nullptr, plan, false, 9);
	EXPECT_NE(serial, 0u);
	EXPECT_TRUE(shown);
	EXPECT_TRUE(checked);
	EXPECT_EQ(viaLink, direct);
}

// a client that connects while a screen is open gets it from the game detail (no event reached it)
TEST_F(PeerRulesTest, ALateClientIsShownTheOpenTextScreen)
{
	Server server;
	std::string error;
	ASSERT_TRUE(server.Start(Config(), &error)) << error;
	HandOutParty(server);
	server.HostTick();
	server.GetGame()->StartTextScreen();
	const uint32_t serial = server.GetGame()->OpenTextScreen();
	ASSERT_NE(serial, 0u);
	LinkServer host(server);
	for (int i = 0; i < 2; ++i) {
		host.Poll();
		server.HostTick();
		host.Publish();
	}
	auto pair = LoopbackTransport::CreatePair();
	host.AddClient(std::move(pair.first));
	LinkClient link(std::move(pair.second), 1);
	ClientWorld world;
	for (unsigned int tick = 1; tick <= 4; ++tick) {
		host.Poll();
		server.HostTick();
		host.Publish();
		link.Poll(world, tick * 66);
	}
	EXPECT_TRUE(world.LatestTextScreen().open);
	EXPECT_EQ(world.LatestTextScreen().serial, serial);
	EXPECT_EQ(world.LatestTextScreen().count, 1u);
}

TEST_F(PeerRulesTest, FuzzedTextScreenDismissalsAreSafe)
{
	Game* game = Load();
	ASSERT_NE(game, nullptr);
	game->StartTextScreen();
	Fuzz(game, { Dismiss(game->OpenTextScreen()), Pause(false, 1), Batch({ Dismiss(1), Dismiss(game->OpenTextScreen()) }) }, 93);
	// game details with a text screen section, mutated: they decode or not, never past the bytes
	std::vector<uint8_t> bytes = { 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 7, 0, 0, 0, 3, 0, 0, 0, 2, 0, 'a', 'b' };
	Valhalla::GameDetail detail;
	ASSERT_TRUE(Valhalla::DecodeGameDetail(bytes, detail));
	EXPECT_EQ(detail.textScreen, 7u);
	EXPECT_EQ(detail.textScreenResource, "ab");
	std::mt19937 rng(94);
	for (int i = 0; i < 20000; ++i) {
		std::vector<uint8_t> copy = bytes;
		copy[rng() % copy.size()] = uint8_t(rng());
		if (rng() % 2) copy.resize(rng() % (copy.size() + 1));
		Valhalla::GameDetail out;
		if (Valhalla::DecodeGameDetail(copy, out)) {
			EXPECT_LE(out.textScreenResource.size(), 8u);
		}
	}
}

// --- 4. The sequencer window: the offer reaches the seat owning the actor -------------------

TEST_F(PeerRulesTest, ASequencerOfferOpensTheWindowOnTheOwningSeat)
{
	ieDword pc1 = 0;
	const auto setup = [&](Server& server) {
		pc1 = server.GetGame()->GetPC(1, false)->GetGlobalID();
	};
	// the effect (a host command here: a spell's in play) offers seat 1's party member a sequencer
	const Plan plan = [&](unsigned int tick, Server& server) -> std::vector<std::pair<uint8_t, std::vector<Command>>> {
		if (tick == 2) {
			Game* game = server.GetGame();
			Command create = Fx(pc1, EffectOp::Apply, "Sequencer:Create", 4, 2, "", "SPWI420");
			create.seat = game->GetCommandQueue().hostSeat;
			EXPECT_TRUE(ApplyCommand(*game, create));
			EXPECT_NE(game->GetSequencerOffer(pc1), nullptr);
		}
		return {};
	};
	unsigned int offers[2] = {};
	Valhalla::EventData seen;
	const auto viaLink = RunSession(setup, plan, true, 5, nullptr, [&](unsigned int, Server&, ClientWorld* worlds) {
		if (!worlds) return;
		for (int seat = 0; seat < 2; ++seat) {
			for (const Valhalla::EventData& event : worlds[seat].TakeEvents()) {
				if (event.type != Valhalla::EventType::SequencerOffer) continue;
				++offers[seat];
				seen = event;
			}
		}
	});
	const auto direct = RunSession(setup, plan, false, 5);
	EXPECT_EQ(viaLink, direct);
	EXPECT_EQ(offers[0], 0u) << "another seat's actor";
	EXPECT_EQ(offers[1], 1u) << "once, while it stands";
	EXPECT_EQ(seen.actor, pc1);
	EXPECT_EQ(seen.level, 4u);
	EXPECT_EQ(seen.param2, 2u | 2u << 16);
	EXPECT_EQ(seen.resource, "SPWI420");

	// mutated offer events decode or not, safely
	std::vector<uint8_t> bytes = { uint8_t(Valhalla::EventType::SequencerOffer), Valhalla::EventVersion, 1, 0, 0, 0, 7, 0, 0, 0, 4, 0, 0, 0, 2, 0, 2, 0,
				       'S', 'P', 'W', 'I', '4', '2', '0', 0 };
	Valhalla::EventData event;
	ASSERT_TRUE(Valhalla::DecodeEvent(bytes.data(), bytes.size(), event));
	EXPECT_EQ(event.actor, 7u);
	std::mt19937 rng(95);
	for (int i = 0; i < 20000; ++i) {
		std::vector<uint8_t> copy = bytes;
		copy[2 + rng() % (copy.size() - 2)] = uint8_t(rng());
		if (rng() % 2) copy.resize(rng() % (copy.size() + 1));
		Valhalla::EventData out;
		if (Valhalla::DecodeEvent(copy.data(), copy.size(), out)) {
			EXPECT_LE(out.resource.size(), 8u);
		}
	}
}

// --- 5. Rumours: text, from the cosmetic RNG -----------------------------------------------

// GemRB.GetRumour after a drink or donation: the simulation's RNG, its script state and the
// state hash stay as they were, so a replay of the commands gives the same game
TEST_F(PeerRulesTest, RumoursLeaveTheSimulationAlone)
{
	Game* game = Load();
	ASSERT_NE(game, nullptr);
	const auto rng = game->GetSimRNG().GetState();
	const uint64_t before = ComputeStateHash(*game);
	bool some = false;
	for (int i = 0; i < 50; ++i) {
		some |= core->GetRumour(ResRef("riddler")) != ieStrRef(-1);
	}
	EXPECT_TRUE(some) << "the demo's riddler has states without conditions";
	EXPECT_EQ(core->GetRumour(ResRef("nosuchdl")), ieStrRef(-1));
	EXPECT_EQ(game->GetSimRNG().GetState(), rng);
	EXPECT_EQ(ComputeStateHash(*game), before);
}
// free preparation (5e, CommandVerb::Prepare5e): only the seat commanding the caster, within its hotlist
TEST_F(PeerRulesTest, PrepareFromAPeerSeatIsTheOwnersAndBounded)
{
	Game* game = Load();
	ASSERT_NE(game, nullptr);
	ASSERT_GE(game->GetPartySize(false), 2);
	Actor* mage = game->GetPC(0, false);
	Actor* other = game->GetPC(1, false);
	MakeClass(mage, MAGE, 3);
	const FifthEditionRules saved = game->rules5e;
	game->rules5e.loaded = true;
	game->rules5e.upcasting = true;
	game->rules5e.freePreparation = true;
	constexpr int wizard = IE_SPELL_TYPE_WIZARD;
	Spellbook& book = mage->spellbook;
	book.SetMemorizableSpellsCount(1, wizard, 0, false);
	for (const char* name : { "SPWI101", "SPWI102" }) {
		auto known = MakeHolder<CREKnownSpell>();
		known->SpellResRef = ResRef(name);
		known->Level = 0;
		known->Type = wizard;
		book.GetSpellMemorization(wizard, 0)->knownSpells.push_back(known);
	}
	book.GetSpellMemorization(wizard, 0)->memorizedSpells.clear();
	CommandQueue& queue = game->GetCommandQueue();
	queue.seatOwnership = true;
	game->AssignSeat(mage->GetGlobalID(), 1);
	game->AssignSeat(other->GetGlobalID(), 2);

	Command prepare = PC(CommandVerb::Prepare5e, mage->GetGlobalID(), wizard, 0, 1);
	prepare.resref = ResRef("SPWI101");
	std::string reason;
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(prepare, 2), &reason)) << "another seat's caster";
	EXPECT_FALSE(ApplyCommand(*game, Peer(prepare, 2)));
	EXPECT_EQ(book.GetMemorizedSpellsCount(wizard, 0, false), 0u);
	Command stranger = prepare;
	stranger.actors[0] = Stranger(game)->GetGlobalID();
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(stranger), &reason)) << "not a party member";
	EXPECT_TRUE(CheckPeerCommand(*game, Peer(prepare), &reason)) << reason;
	const uint64_t before = ComputeStateHash(*game);
	ASSERT_TRUE(ApplyCommand(*game, Peer(prepare)));
	EXPECT_NE(ComputeStateHash(*game), before);
	Command second = prepare;
	second.resref = ResRef("SPWI102");
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(second), &reason)) << "one first-level slot: one prepared";
	EXPECT_FALSE(ApplyCommand(*game, Peer(second)));
	EXPECT_FALSE(ApplyCommand(*game, Peer(Batch({ prepare, second })))) << "nor in a batch";
	second.resref = ResRef("SPWI104");
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(second), &reason)) << "not in the spellbook";

	// fuzzed: never more than the slots, never another seat's or an unknown spell
	Command unprepare = prepare;
	unprepare.ints[2] = 0;
	Fuzz(game, { prepare, unprepare, second }, 5);
	EXPECT_LE(book.GetMemorizedSpellsCount(wizard, 0, false), 1u);
	for (unsigned int level = 0; level < book.GetSpellLevelCount(wizard); ++level) {
		for (unsigned int i = 0; i < book.GetMemorizedSpellsCount(wizard, level, false); ++i) {
			EXPECT_TRUE(book.KnowSpell(book.GetMemorizedSpell(wizard, level, i)->SpellResRef, wizard, int(level)));
		}
	}
	EXPECT_EQ(other->spellbook.GetMemorizedSpellsCount(wizard, 0, false), 0u);

	game->AssignSeat(mage->GetGlobalID(), Game::HostSeat);
	game->AssignSeat(other->GetGlobalID(), Game::HostSeat);
	queue.seatOwnership = false;
	game->rules5e = saved;
}

// the 5e turn-based mode is a whole-run setting (user decision 2026-12-19): SwitchTurnBased5e (64) stays a known verb
// and is refused from every seat, the host's too, and where it is applied, changing nothing; fuzzed ones are safe
TEST_F(PeerRulesTest, TurnBasedModeIsNotSwitchedDuringTheGame)
{
	Game* game = Load();
	ASSERT_NE(game, nullptr);
	const FifthEditionRules saved = game->rules5e;
	game->rules5e.loaded = true;
	const FifthEditionRules::HostOptions options = game->options5e;
	const uint64_t before = ComputeStateHash(*game);
	Command on(CommandVerb::SwitchTurnBased5e);
	on.ints[0] = 1;
	std::string reason;
	for (uint8_t seat : { uint8_t(Game::HostSeat), uint8_t(1) }) {
		EXPECT_FALSE(CheckPeerCommand(*game, Peer(on, seat), &reason)) << int(seat);
		EXPECT_FALSE(ApplyCommand(*game, Peer(on, seat))) << int(seat);
	}
	EXPECT_EQ(reason, "host only");
	EXPECT_FALSE(CheckPeerCommand(*game, Peer(on, Game::HostSeat), &reason));
	EXPECT_EQ(reason, "the turn-based mode is chosen when the game starts, for the whole game");
	// the verb still decodes (its number is reserved, the enum append-only)
	std::vector<Command> decoded;
	ASSERT_TRUE(DeserializeCommands(SerializeCommands({ Peer(on) }), decoded));
	ASSERT_EQ(decoded.size(), 1u);
	EXPECT_EQ(decoded[0].verb, CommandVerb::SwitchTurnBased5e);
	EXPECT_EQ(uint8_t(CommandVerb::SwitchTurnBased5e), 64u);

	EXPECT_TRUE(game->options5e == options);
	EXPECT_EQ(ComputeStateHash(*game), before);

	// fuzzed ones are checked safely (Fuzz applies whatever decodes, other verbs too, so only safety is asked here)
	Command off = on;
	off.ints[0] = 0;
	Fuzz(game, { on, off }, 7);
	game->rules5e = saved;
}
}
