// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// A new game in a Valhalla session (fork/VALHALLA.md, "A new game"): the session's lobby and
// character creation commands, their peer rules, the character description's wire format, and,
// on the real BG2:EE data (GEMRB_TEST_BG2EE: the game's folder; skipped without it), the whole
// start: a new game, server rolls, characters checked against the rules and made, the game
// started and saved for the seats, a late join.

#include "ie_stats.h"

#include "HitPoints5e.h"
#include "LiveGameFixture.h"
#include "SessionAssetsSamples.h"

#include "../../client/ClientLink.h"
#include "../../client/ClientWorld.h"
#include "../../core/ActorMgr.h"
#include "../../core/CacheDir.h"
#include "../../core/Campaign.h"
#include "../../core/Command.h"
#include "../../core/CommandVerbs.h"
#include "../../core/Determinism.h"
#include "../../core/Dialog.h"
#include "../../core/DialogHandler.h"
#include "../../core/DialogMgr.h"
#include "../../core/EffectQueue.h"
#include "../../core/Features5e.h"
#include "../../core/GUI/GameControl.h"
#include "../../core/Game.h"
#include "../../core/GameData.h"
#include "../../core/GameScript/GSUtils.h"
#include "../../core/GameScript/GameScript.h"
#include "../../core/Geometry.h"
#include "../../core/Interface.h"
#include "../../core/Inventory.h"
#include "../../core/Item.h"
#include "../../core/Map.h"
#include "../../core/PluginMgr.h"
#include "../../core/Rules5e.h"
#include "../../core/SaveGameIterator.h"
#include "../../core/Scriptable/Actor.h"
#include "../../core/SessionAssets.h"
#include "../../core/SessionCharGen.h"
#include "../../core/SessionLevelUp.h"
#include "../../core/SessionRules.h"
#include "../../core/SimulationSave.h"
#include "../../core/Spell.h"
#include "../../core/Spellbook.h"
#include "../../core/StateHash.h"
#include "../../core/Streams/FileStream.h"
#include "../../core/Strings/StringConversion.h"
#include "../../core/System/VFS.h"
#include "../../core/TableMgr.h"
#include "../../core/TurnBased5e.h"
#include "../../core/Unique5e.h"
#include "../../core/WorldMap.h"
#include "../../sim/ValhallaServer.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <dirent.h>
#include <gtest/gtest.h>
#include <random>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

namespace GemRB {

using Valhalla::RejectReason;
using Valhalla::Server;
using Valhalla::ServerConfig;
using Valhalla::SessionPhase;

namespace {

	Valhalla::SubmitResult Send(Server& server, uint8_t seat, const std::vector<Command>& cmds)
	{
		const std::vector<uint8_t> bytes = SerializeCommands(cmds);
		return server.Submit(seat, bytes.data(), bytes.size());
	}

	std::vector<Valhalla::EventData> SeatEvents(const Server& server, int seat)
	{
		std::vector<Valhalla::EventData> out;
		for (const Valhalla::OutEvent& event : server.Events()) {
			if (event.seat != -1 && event.seat != seat) continue;
			Valhalla::EventData decoded;
			EXPECT_TRUE(Valhalla::DecodeEvent(event.bytes.data(), event.bytes.size(), decoded));
			out.push_back(decoded);
		}
		return out;
	}

	bool HasEvent(const Server& server, int seat, Valhalla::EventType type, Valhalla::EventData* found = nullptr)
	{
		for (const Valhalla::EventData& event : SeatEvents(server, seat)) {
			if (event.type != type) continue;
			if (found) *found = event;
			return true;
		}
		return false;
	}

	ServerConfig Lobby(uint8_t seats = 3)
	{
		ServerConfig config;
		config.seats = seats;
		config.hostTicksPerSimTick = 1;
		config.demoParty = false; // no game loaded: the lobby
		return config;
	}

	Command NewGame(bool tob)
	{
		Command cmd(CommandVerb::NewGame);
		cmd.ints[0] = tob ? 1 : 0;
		return cmd;
	}

	Command Roll(const std::string& race, const std::string& cls, int kit = 0)
	{
		Command cmd(CommandVerb::RollAbilities);
		cmd.text = race + "," + cls;
		cmd.ints[0] = kit;
		return cmd;
	}

	Command Character(const SessionCharGen::Description& description)
	{
		Command cmd(CommandVerb::CreateCharacter);
		cmd.text = SessionCharGen::Encode(description);
		return cmd;
	}

}

// --- the peer rules and the description (no game data) ----------------------------------------

TEST(SessionCommands, HostOnlyVerbsAndBounds)
{
	std::string why;
	Command cmd = NewGame(false);
	cmd.seat = Game::HostSeat;
	EXPECT_TRUE(CheckSessionCommand(cmd, &why)) << why;
	cmd.seat = 1;
	EXPECT_FALSE(CheckSessionCommand(cmd, &why));
	cmd = NewGame(true);
	cmd.seat = Game::HostSeat;
	EXPECT_TRUE(CheckSessionCommand(cmd));
	cmd.ints[0] = 2; // Baldur's Gate: the server checks that the game has it
	EXPECT_TRUE(CheckSessionCommand(cmd));
	cmd.ints[0] = 3; // Siege of Dragonspear: the server checks that the game has it
	EXPECT_TRUE(CheckSessionCommand(cmd));
	cmd.ints[0] = 4; // no such campaign
	EXPECT_FALSE(CheckSessionCommand(cmd));
	cmd = NewGame(false);
	cmd.seat = Game::HostSeat;
	cmd.actors.push_back(1); // a session command names no actors
	EXPECT_FALSE(CheckSessionCommand(cmd));

	Command start(CommandVerb::StartGame);
	start.seat = Game::HostSeat;
	EXPECT_TRUE(CheckSessionCommand(start));
	start.seat = 3;
	EXPECT_FALSE(CheckSessionCommand(start));

	// any seat rolls and creates; the server checks the content when it runs them
	Command roll = Roll("HUMAN", "FIGHTER");
	roll.seat = 2;
	EXPECT_TRUE(CheckSessionCommand(roll, &why)) << why;
	roll.text = "HUMAN,FIGHTER;rm -rf";
	EXPECT_FALSE(CheckSessionCommand(roll));
	roll.text = std::string(65, 'A');
	EXPECT_FALSE(CheckSessionCommand(roll));
	roll.text = "HUMAN,FIGHTER";
	roll.ints[0] = -1;
	EXPECT_FALSE(CheckSessionCommand(roll));

	Command create(CommandVerb::CreateCharacter);
	create.seat = 4;
	create.text = "v=1";
	EXPECT_TRUE(CheckSessionCommand(create));
	create.text = std::string(MaxCharacterDescription + 1, 'x');
	EXPECT_FALSE(CheckSessionCommand(create));
	create.text = std::string("v=1\0x", 5);
	EXPECT_FALSE(CheckSessionCommand(create));
	create.text.clear();
	EXPECT_FALSE(CheckSessionCommand(create));

	EXPECT_TRUE(IsSessionVerb(CommandVerb::NewGame));
	EXPECT_TRUE(IsSessionVerb(CommandVerb::LoadGame));
	EXPECT_FALSE(IsSessionVerb(CommandVerb::Action));
}

TEST(SessionCommands, DescriptionRoundTripAndFuzz)
{
	SessionCharGen::Description d;
	d.sex = 2;
	d.race = "HALF_ELF";
	d.classRow = "FIGHTER_MAGE";
	d.kit = 0;
	d.alignment = 0x22;
	d.abilities = { 17, 16, 15, 14, 13, 12 };
	d.strExtra = 0;
	d.skills = { { "STEALTH", 0 } };
	d.profs = { { 8, 2 }, { 12, 1 } };
	d.wizardSpells = { ResRef("SPWI112"), ResRef("SPWI104") };
	d.colors = { 1, 2, 3, 4, 5, 6, 7 };
	d.portraitLarge = "NCERNDL";
	d.portraitSmall = "NCERNDS";
	d.sound = "MALE001";
	d.name = "Gr\xc3\xbcnhilde";
	d.bio = "A wanderer, = and , and ; in the text.\nSecond line.";
	d.importFrom = "MYHERO";
	const std::string text = SessionCharGen::Encode(d);
	EXPECT_LE(text.size(), MaxCharacterDescription);
	SessionCharGen::Description back;
	std::string why;
	ASSERT_TRUE(SessionCharGen::Decode(text, back, &why)) << why;
	EXPECT_TRUE(back == d);

	// malformed: refused, never a crash
	const char* bad[] = { "", "v=2", "v=1\nimp=\nsex=1\n", "v=2\nimp=../x\n", "v=2\nimp=TOOLONGNAME\n", "v=2\nimp=a b\n", "v=2\nimp=a.chr\n", "v=1;sex=3", "v=1;ab=99,1,1,1,1,1", "v=1;name=\x01x", "v=1;ws=1", "v=1;col=1,2", "v=1;pf=8:9", "v=1;name=\xc0\xaf" };
	for (const char* sample : bad) {
		SessionCharGen::Description out;
		EXPECT_FALSE(SessionCharGen::Decode(sample, out, &why)) << sample;
	}
	for (const char* name : { "", "../X", "A/B", "A\\B", "A.B", "NINECHARS", "A B", ".A" }) {
		EXPECT_FALSE(SessionCharGen::ValidImportName(name)) << name;
	}
	for (const char* name : { "A", "MYHERO", "my_hero", "HERO-2", "#1" }) {
		EXPECT_TRUE(SessionCharGen::ValidImportName(name)) << name;
	}

	std::mt19937 rng(1234);
	for (int i = 0; i < 20000; ++i) {
		std::string mutated = text;
		const int edits = 1 + int(rng() % 4);
		for (int e = 0; e < edits; ++e) {
			const size_t at = rng() % mutated.size();
			switch (rng() % 3) {
				case 0:
					mutated[at] = char(rng() & 0xFF);
					break;
				case 1:
					mutated.erase(at, 1 + rng() % 8);
					break;
				default:
					mutated.insert(at, 1, char(rng() & 0xFF));
			}
			if (mutated.empty()) mutated = "v";
		}
		SessionCharGen::Description out;
		if (SessionCharGen::Decode(mutated, out, &why)) {
			// what decodes encodes within the command's limit and decodes the same
			const std::string again = SessionCharGen::Encode(out);
			EXPECT_LE(again.size(), MaxCharacterDescription + 64);
			SessionCharGen::Description twice;
			EXPECT_TRUE(SessionCharGen::Decode(again, twice, &why)) << why;
			EXPECT_TRUE(twice == out);
		}
	}
}

namespace {
	// a client's upload as one large message (ValhallaClientExports.cpp's PumpMessage builds it alike)
	std::vector<uint8_t> UploadMessage(const std::vector<Command>& parts)
	{
		std::vector<uint8_t> out { 'G', 'R', 'B', 'U', 1 };
		for (const Command& part : parts) {
			const std::vector<uint8_t> bytes = SerializeCommands({ part });
			out.push_back(uint8_t(bytes.size()));
			out.push_back(uint8_t(bytes.size() >> 8));
			out.insert(out.end(), bytes.begin(), bytes.end());
		}
		return out;
	}

	std::vector<Command> UploadParts(SessionAssets::Kind kind, const std::vector<uint8_t>& bytes, char suffix = 0, size_t count = 0)
	{
		std::vector<Command> parts;
		for (const SessionAssets::Chunk& chunk : SessionAssets::Chunks(kind, bytes, suffix, count)) {
			Command cmd(CommandVerb::CharacterAsset);
			cmd.ints = { chunk.kind, chunk.offset, chunk.total, chunk.clip };
			cmd.text = chunk.bytes;
			parts.push_back(std::move(cmd));
		}
		return parts;
	}
}

TEST(SessionCommands, UploadMessagesDecodeStrictlyAndFuzz)
{
	// a full size portrait pair as one message: every part comes back as it went
	std::vector<Command> parts = UploadParts(SessionAssets::Kind::LargePortrait, AssetSamples::Bmp(210, 330, 24, 3));
	const std::vector<Command> small = UploadParts(SessionAssets::Kind::SmallPortrait, AssetSamples::Bmp(54, 84, 24, 3));
	parts.insert(parts.end(), small.begin(), small.end());
	const std::vector<uint8_t> message = UploadMessage(parts);
	std::vector<Command> back;
	std::string why;
	ASSERT_TRUE(Valhalla::DecodeUploadMessage(message.data(), message.size(), 1024, back, &why)) << why;
	ASSERT_EQ(back.size(), parts.size());
	for (size_t i = 0; i < parts.size(); ++i) {
		EXPECT_EQ(back[i].verb, CommandVerb::CharacterAsset);
		EXPECT_EQ(back[i].ints, parts[i].ints) << i;
		EXPECT_EQ(back[i].text, parts[i].text) << i;
	}
	// refused: no magic, another version, nothing in it, a part cut short, an empty part, a part over
	// command_max, a part that is another command (or two), bytes left over, more than its size
	std::vector<uint8_t> bad = message;
	bad[0] = 'X';
	EXPECT_FALSE(Valhalla::DecodeUploadMessage(bad.data(), bad.size(), 1024, back, &why));
	bad = message;
	bad[4] = 2;
	EXPECT_FALSE(Valhalla::DecodeUploadMessage(bad.data(), bad.size(), 1024, back, &why));
	EXPECT_FALSE(Valhalla::DecodeUploadMessage(message.data(), 5, 1024, back, &why));
	EXPECT_FALSE(Valhalla::DecodeUploadMessage(message.data(), message.size() - 1, 1024, back, &why));
	EXPECT_FALSE(Valhalla::DecodeUploadMessage(nullptr, 0, 1024, back, &why));
	bad = { 'G', 'R', 'B', 'U', 1, 0, 0 };
	EXPECT_FALSE(Valhalla::DecodeUploadMessage(bad.data(), bad.size(), 1024, back, &why));
	EXPECT_FALSE(Valhalla::DecodeUploadMessage(message.data(), message.size(), 100, back, &why));
	Command other(CommandVerb::StartGame);
	bad = UploadMessage({ other });
	EXPECT_FALSE(Valhalla::DecodeUploadMessage(bad.data(), bad.size(), 1024, back, &why));
	const std::vector<uint8_t> two = SerializeCommands({ parts[0], parts[1] });
	bad = { 'G', 'R', 'B', 'U', 1, uint8_t(two.size()), uint8_t(two.size() >> 8) };
	bad.insert(bad.end(), two.begin(), two.end());
	EXPECT_FALSE(Valhalla::DecodeUploadMessage(bad.data(), bad.size(), 1024, back, &why));
	bad = message;
	bad.push_back(0);
	EXPECT_FALSE(Valhalla::DecodeUploadMessage(bad.data(), bad.size(), 1024, back, &why));
	std::vector<uint8_t> huge(Valhalla::MaxUploadMessage + 1, 0);
	std::copy(message.begin(), message.begin() + 5, huge.begin());
	EXPECT_FALSE(Valhalla::DecodeUploadMessage(huge.data(), huge.size(), 1024, back, &why));
	// 20000 mutated messages: refused, or every part is a CharacterAsset within command_max
	std::mt19937 rng(41);
	for (int i = 0; i < 20000; ++i) {
		std::vector<uint8_t> m = message;
		const int edits = 1 + int(rng() % 8);
		for (int e = 0; e < edits; ++e) {
			switch (rng() % 4) {
				case 0:
					m[rng() % m.size()] = uint8_t(rng());
					break;
				case 1:
					m.resize(rng() % (m.size() + 1));
					break;
				case 2:
					m.insert(m.begin() + std::ptrdiff_t(rng() % (m.size() + 1)), uint8_t(rng()));
					break;
				default:
					if (m.size() > 7) m[5 + rng() % 2] = uint8_t(rng());
					break;
			}
			if (m.empty()) break;
		}
		std::vector<Command> got;
		if (!Valhalla::DecodeUploadMessage(m.data(), m.size(), 1024, got, &why)) continue;
		ASSERT_FALSE(got.empty());
		for (const Command& cmd : got) {
			ASSERT_EQ(cmd.verb, CommandVerb::CharacterAsset);
		}
	}
}

TEST(SessionCommands, LevelUpChoicesRoundTripAndFuzz)
{
	SessionLevelUp::Choices choices;
	choices.profs = { { 9, 2 }, { 14, 5 } };
	choices.skills = { { "OPEN_LOCKS", 25 }, { "PICK_POCKETS", 10 } };
	const std::string text = SessionLevelUp::Encode(choices);
	EXPECT_EQ(text, "v=1\npf=9:2,14:5\nsk=OPEN_LOCKS:25,PICK_POCKETS:10\n");
	SessionLevelUp::Choices back;
	std::string why;
	ASSERT_TRUE(SessionLevelUp::Decode(text, back, &why)) << why;
	EXPECT_EQ(back, choices);
	ASSERT_TRUE(SessionLevelUp::Decode("v=1\npf=\nsk=\n", back, &why)) << why;
	EXPECT_TRUE(back.profs.empty() && back.skills.empty());

	for (const char* bad : { "", "v=1\npf=\nsk=", "v=2\npf=\nsk=\n", "v=1\nsk=\npf=\n", "v=1\npf=\nsk=\nx=1\n", "v=1\npf=7:1\nsk=\n",
				 "v=1\npf=9:6\nsk=\n", "v=1\npf=9:1,9:2\nsk=\n", "v=1\npf=9:-1\nsk=\n", "v=1\npf=9\nsk=\n", "v=1\npf=256:1\nsk=\n",
				 "v=1\npf=\nsk=OPEN_LOCKS:0\n", "v=1\npf=\nsk=OPEN_LOCKS:251\n", "v=1\npf=\nsk=open_locks:5\n", "v=1\npf=\nsk=A:1,A:2\n",
				 "v=1\npf=\nsk=A:1:2\n", "v=1\npf=,\nsk=\n", "v=1\npf=00009:1\nsk=\n", "v=01\npf=\nsk=\n" }) {
		EXPECT_FALSE(SessionLevelUp::Decode(bad, back, &why)) << bad;
	}
	std::string many = "v=1\npf=\nsk=";
	for (int i = 0; i < 17; ++i) {
		many += fmt::format("{}S{}:1", i ? "," : "", i);
	}
	EXPECT_FALSE(SessionLevelUp::Decode(many + "\n", back, &why)) << "too many skills";
	EXPECT_FALSE(SessionLevelUp::Decode(std::string(600, 'v'), back, &why)) << "too long";

	// mutated texts: refused or decoded to bounded choices that encode back the same
	std::mt19937 rng(4321);
	const std::string alphabet = "v=1pfsk:,\n0123456789ABZ_-x";
	for (int round = 0; round < 20000; ++round) {
		std::string mutated = text;
		const int edits = 1 + int(rng() % 4);
		for (int e = 0; e < edits; ++e) {
			const size_t at = mutated.empty() ? 0 : rng() % mutated.size();
			switch (rng() % 3) {
				case 0:
					if (!mutated.empty()) mutated[at] = alphabet[rng() % alphabet.size()];
					break;
				case 1:
					mutated.insert(mutated.begin() + std::ptrdiff_t(at), alphabet[rng() % alphabet.size()]);
					break;
				default:
					if (!mutated.empty()) mutated.erase(at, 1);
					break;
			}
		}
		SessionLevelUp::Choices decoded;
		if (!SessionLevelUp::Decode(mutated, decoded, nullptr)) continue;
		for (const auto& prof : decoded.profs) {
			EXPECT_TRUE(prof.first >= 8 && prof.first <= 255 && prof.second >= 0 && prof.second <= 5) << mutated;
		}
		for (const auto& skill : decoded.skills) {
			EXPECT_TRUE(skill.second >= 1 && skill.second <= 250 && !skill.first.empty() && skill.first.size() <= 32) << mutated;
		}
		SessionLevelUp::Choices again;
		EXPECT_TRUE(SessionLevelUp::Decode(SessionLevelUp::Encode(decoded), again, nullptr)) << mutated;
		EXPECT_EQ(again, decoded) << mutated;
	}
}

TEST(SessionCommands, EventsDecode)
{
	// the decoders refuse truncated Session and AbilityRoll events
	std::vector<uint8_t> session = { uint8_t(Valhalla::EventType::Session), Valhalla::EventVersion, 0, 0, 0, 0, 1, 2, 0, 1, 6, 1, 0, 0, 0, 7, 0, 0, 0, 1, 3, 'a', 'b', 'c', 5, 0 };
	Valhalla::EventData event;
	ASSERT_TRUE(Valhalla::DecodeEvent(session.data(), session.size(), event));
	EXPECT_EQ(event.phase, SessionPhase::Lobby);
	EXPECT_EQ(event.campaign, Valhalla::SessionCampaign::ThroneOfBhaal);
	EXPECT_EQ(event.partyMax, 6);
	EXPECT_EQ(event.serial, 7u);
	ASSERT_EQ(event.saves.size(), 1u);
	EXPECT_EQ(event.saves[0], "abc");
	EXPECT_EQ(event.convertedSeats, 5u); // seats 0 and 2 hold converted characters
	for (size_t n = 0; n < session.size(); ++n) {
		EXPECT_FALSE(Valhalla::DecodeEvent(session.data(), n, event)) << n;
	}
	session[6] = 9; // no such phase
	EXPECT_FALSE(Valhalla::DecodeEvent(session.data(), session.size(), event));
	std::vector<uint8_t> roll = { uint8_t(Valhalla::EventType::AbilityRoll), Valhalla::EventVersion, 0, 0, 0, 0, 3, 0, 0, 0, 18, 17, 16, 15, 14, 13, 55, 93, 0 };
	ASSERT_TRUE(Valhalla::DecodeEvent(roll.data(), roll.size(), event));
	EXPECT_EQ(event.serial, 3u);
	EXPECT_EQ(event.scores[0], 18);
	EXPECT_EQ(event.strExtra, 55);
	EXPECT_EQ(event.rollTotal, 93);
	roll.pop_back();
	EXPECT_FALSE(Valhalla::DecodeEvent(roll.data(), roll.size(), event));

	// an import conversion preview: serial, kind, file, species, kit, scores, 18/xx, background, summary
	std::vector<uint8_t> conversion = { uint8_t(Valhalla::EventType::ImportConversion), Valhalla::EventVersion, 0, 0, 0, 0, 4, 0, 0, 0, 0,
					    2, 'a', 'b', 3, 'E', 'L', 'F', 0, 0, 15, 14, 13, 12, 10, 8, 0, 4, 'S', 'A', 'G', 'E', 2, 0, 'o', 'k' };
	ASSERT_TRUE(Valhalla::DecodeEvent(conversion.data(), conversion.size(), event));
	EXPECT_EQ(event.serial, 4u);
	EXPECT_EQ(event.kind, 0);
	EXPECT_EQ(event.importName, "ab");
	EXPECT_EQ(event.race, "ELF");
	EXPECT_EQ(event.background, "SAGE");
	EXPECT_EQ(event.text, "ok");
	for (size_t n = 0; n < conversion.size(); ++n) {
		EXPECT_FALSE(Valhalla::DecodeEvent(conversion.data(), n, event)) << n;
	}
	conversion[10] = 3; // no such kind
	EXPECT_FALSE(Valhalla::DecodeEvent(conversion.data(), conversion.size(), event));
	conversion[10] = 0;
	conversion[20] = 26; // an ability score out of range
	EXPECT_FALSE(Valhalla::DecodeEvent(conversion.data(), conversion.size(), event));
}

// --- the lobby on the demo game ---------------------------------------------------------------

class SessionLobbyTest : public LiveGameTest {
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

protected:
	static void StartLobby(Server& server, const ServerConfig& config)
	{
		core->StopGameControl();
		core->SetGame(nullptr);
		std::string error;
		ASSERT_TRUE(server.Start(config, &error)) << error;
		ASSERT_EQ(server.Phase(), SessionPhase::Lobby);
	}
};

TEST_F(SessionLobbyTest, LobbyTakesOnlyTheSessionsCommands)
{
	Server server;
	StartLobby(server, Lobby());
	EXPECT_TRUE(server.Started());
	EXPECT_EQ(server.GetGame(), nullptr);
	server.SimTick();
	// every seat hears what the session does; views are headers
	Valhalla::EventData session;
	ASSERT_TRUE(HasEvent(server, 1, Valhalla::EventType::Session, &session));
	EXPECT_EQ(session.phase, SessionPhase::Lobby);
	EXPECT_EQ(session.partySize, 0);
	Valhalla::ViewData view;
	ASSERT_TRUE(Valhalla::DecodeView(server.View(2).data(), server.View(2).size(), view));
	EXPECT_EQ(view.seat, 2);
	EXPECT_TRUE(view.party.empty());
	EXPECT_TRUE(view.areas.empty());

	// no game: game commands are refused, so are the host's verbs from another seat
	Command move(CommandVerb::Action);
	move.text = "MoveToPoint([10.10])";
	EXPECT_EQ(Send(server, 0, { move }).rejected, 1u);
	EXPECT_EQ(Send(server, 1, { NewGame(false) }).rejected, 1u);
	EXPECT_EQ(Send(server, 2, { Command(CommandVerb::StartGame) }).rejected, 1u);
	// the host's StartGame and a roll are taken, then refused when they run: no new game yet
	EXPECT_EQ(Send(server, 0, { Command(CommandVerb::StartGame) }).accepted, 1u);
	EXPECT_EQ(Send(server, 1, { Roll("HUMAN", "FIGHTER") }).accepted, 1u);
	server.SimTick();
	EXPECT_EQ(server.Phase(), SessionPhase::Lobby);
	EXPECT_TRUE(HasEvent(server, 0, Valhalla::EventType::CommandRejected));
	EXPECT_TRUE(HasEvent(server, 1, Valhalla::EventType::CommandRejected));
	EXPECT_TRUE(server.Rolls(1).empty());
}

TEST_F(SessionLobbyTest, NewGameRunsBetweenTicksAndReplicasAgree)
{
	// two replicas given the same input: the same phase, the same hashes, tick by tick
	std::vector<uint64_t> hashes[2];
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		StartLobby(server, Lobby());
		server.SimTick();
		hashes[replica].push_back(server.StateHash());
		ASSERT_EQ(Send(server, 0, { NewGame(false) }).accepted, 1u);
		server.SimTick();
		EXPECT_EQ(server.Phase(), SessionPhase::CharGen);
		ASSERT_NE(server.GetGame(), nullptr);
		EXPECT_EQ(server.GetGame()->GetPartySize(false), 0);
		Valhalla::EventData session;
		ASSERT_TRUE(HasEvent(server, 2, Valhalla::EventType::Session, &session));
		EXPECT_EQ(session.phase, SessionPhase::CharGen);
		hashes[replica].push_back(server.StateHash());
		// a second new game is refused: the lobby is over
		ASSERT_EQ(Send(server, 0, { NewGame(true) }).accepted, 1u);
		server.SimTick();
		EXPECT_TRUE(HasEvent(server, 0, Valhalla::EventType::CommandRejected));
		// game commands still wait for the game's start
		Command move(CommandVerb::Action);
		EXPECT_EQ(Send(server, 0, { move }).rejected, 1u);
		// without the protagonist there is nothing to start
		ASSERT_EQ(Send(server, 0, { Command(CommandVerb::StartGame) }).accepted, 1u);
		server.SimTick();
		EXPECT_EQ(server.Phase(), SessionPhase::CharGen);
		hashes[replica].push_back(server.StateHash());
	}
	EXPECT_EQ(hashes[0], hashes[1]);
}

// --- the whole start on BG2:EE --------------------------------------------------------------------

class SessionRealDataTest : public testing::Test {
public:
	static std::unique_ptr<Interface>& Engine()
	{
		static std::unique_ptr<Interface> engine;
		return engine;
	}

	static path_t& SaveRoot()
	{
		static path_t root;
		return root;
	}

	static path_t CharactersDir()
	{
		return PathJoin(SaveRoot(), "characters");
	}

	/** Writes a party member as characters/<name>.chr (ExportFile.py's GemRB.SaveCharacter). */
	static bool Export(const Actor& actor, const char* name)
	{
		auto exporter = GetImporter<ActorMgr>(IE_CRE_CLASS_ID);
		FileStream stream;
		if (!exporter || !stream.Create(CharactersDir(), name, IE_CHR_CLASS_ID)) return false;
		return exporter->PutActor(&stream, &actor, true) >= 0;
	}

	/** A folder of symbolic links to the game folder's entries: the engine writes beside the game (GemRB.log, and
	 * gemrb_path.txt for WeiDU), so given this folder it writes into the test's own and the install stays untouched.
	 * Those two files of an earlier run are not linked (the engine would write through the link). */
	static bool LinkGame(const path_t& game, const path_t& to)
	{
		if (!MakeDirectories(to)) return false;
		DIR* dir = opendir(game.c_str());
		if (!dir) return false;
		bool ok = true;
		while (const dirent* entry = readdir(dir)) {
			std::string name = entry->d_name;
			std::string lower = name;
			std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(tolower(c)); });
			if (name == "." || name == ".." || lower == "gemrb.log" || lower == "gemrb_path.txt") continue;
			if (symlink(PathJoin(game, name).c_str(), PathJoin(to, name).c_str()) != 0) ok = false;
		}
		closedir(dir);
		return ok;
	}

	/** GemRB keeps values from the game's data in statics (one game per process), so a real game's
	 * engine changes the demo tests after it: these tests run only when the filter picks them. */
	/** to, as a path relative to from (both absolute; no symbolic links resolved). */
	static std::string RelativePath(const std::string& to, const std::string& from)
	{
		auto parts = [](const std::string& path) {
			std::vector<std::string> list;
			size_t start = 0;
			while (start <= path.size()) {
				size_t end = path.find('/', start);
				if (end == std::string::npos) end = path.size();
				std::string part = path.substr(start, end - start);
				if (!part.empty() && part != ".") list.push_back(part);
				start = end + 1;
			}
			return list;
		};
		if (to.empty() || from.empty() || to[0] != '/' || from[0] != '/') return {};
		const std::vector<std::string> a = parts(to);
		const std::vector<std::string> b = parts(from);
		size_t common = 0;
		while (common < a.size() && common < b.size() && a[common] == b[common]) ++common;
		std::string result;
		for (size_t i = common; i < b.size(); ++i) result += "../";
		for (size_t i = common; i < a.size(); ++i) result += a[i] + (i + 1 < a.size() ? "/" : "");
		return result;
	}

	static bool RunAlone(const char* suite)
	{
		const std::string filter = GTEST_FLAG_GET(filter);
		return filter.find(suite) != std::string::npos;
	}

	static void SetUpTestSuite()
	{
		StartEngine(std::getenv("GEMRB_TEST_BG2EE"), "bg2ee", "SessionRealData");
	}

	/** Starts the engine on the game folder (of this game type) when the filter runs only the suite. */
	static void StartEngine(const char* game, const char* gameType, const char* suite)
	{
		if (!game || !*game || !FileExists(PathJoin(path_t(game), "chitin.key")) || !RunAlone(suite)) return;
		setlocale(LC_ALL, "C.utf8");
		InterfaceConfig settings = LoadFromCFG("../../tester.cfg");
		settings.Set("GameType", gameType);
		settings.Set("GameLanguagePath", "lang/en_US");
		SaveRoot() = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-session-newgame-{}", getpid()));
		if (!MakeDirectories(PathJoin(SaveRoot(), "cache"))) return;
		// the game through links in the test's folder: the engine's own files land there, not in the install
		const path_t linked = PathJoin(SaveRoot(), "game");
		if (!LinkGame(path_t(game), linked)) return;
		settings.Set("GamePath", linked);
		settings.Set("CachePath", PathJoin(SaveRoot(), "cache"));
		settings.Set("SavePath", SaveRoot());
		// the characters folder to import from: a folder of the test's, as the game folder sees it
		if (!MakeDirectories(CharactersDir())) return;
		const std::string relative = RelativePath(CharactersDir(), linked);
		if (relative.empty()) return;
		settings.Set("GameCharactersPath", relative);
		if (const char* mod = std::getenv("GEMRB_TEST_MODPATH")) settings.Set("ModPath", mod); // the 5e rules' tables
		ToggleLogging(true);
		SetMainLogLevel(ERROR);
		Engine() = std::make_unique<Interface>(LoadFromDictionary(std::move(settings)));
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
	}

	static void TearDownTestSuite()
	{
		if (!Engine()) return;
		core->StopGameControl();
		core->SetGame(nullptr);
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		VideoDriver.reset();
		Engine().reset();
		core = nullptr;
		PluginMgr::Get()->RunCleanup();
	}

	void SetUp() override
	{
		if (!Engine()) {
			GTEST_SKIP() << "set GEMRB_TEST_BG2EE to a BG2:EE folder and run these tests on their own "
					"(--gtest_filter='SessionRealData*')";
		}
	}

protected:
	static void StartLobby(Server& server, uint8_t seats = 3)
	{
		core->StopGameControl();
		core->SetGame(nullptr);
		std::string error;
		ASSERT_TRUE(server.Start(Lobby(seats), &error)) << error;
		server.SimTick();
	}

	static void NewCampaign(Server& server, bool tob)
	{
		ASSERT_EQ(Send(server, 0, { NewGame(tob) }).accepted, 1u);
		server.SimTick();
		ASSERT_EQ(server.Phase(), SessionPhase::CharGen);
	}

	/** Rolls for seat and returns the roll the AbilityRoll event announced. */
	static SessionCharGen::Roll RollFor(Server& server, uint8_t seat, const std::string& race, const std::string& cls, int kit = 0)
	{
		const size_t before = server.Rolls(seat).size();
		EXPECT_EQ(Send(server, seat, { Roll(race, cls, kit) }).accepted, 1u);
		server.SimTick();
		Valhalla::EventData event;
		EXPECT_TRUE(HasEvent(server, seat, Valhalla::EventType::AbilityRoll, &event));
		EXPECT_EQ(server.Rolls(seat).size(), std::min(before + 1, SessionCharGen::MaxRolls));
		SessionCharGen::Roll roll = server.Rolls(seat).back();
		EXPECT_EQ(int(event.rollTotal), roll.total);
		for (size_t i = 0; i < 6; ++i) {
			EXPECT_EQ(int(event.scores[i]), roll.scores[i]);
		}
		return roll;
	}

	static void Portraits(SessionCharGen::Description& d)
	{
		for (const char* name : { "NCERND", "NKELDOR", "NANOMEN", "NEDWIN" }) {
			for (const char* large : { "L", "M" }) {
				const ResRef l(std::string(name) + large);
				const ResRef s(std::string(name) + "S");
				if (gamedata->Exists(l, IE_BMP_CLASS_ID, true) && gamedata->Exists(s, IE_BMP_CLASS_ID, true)) {
					d.portraitLarge = l;
					d.portraitSmall = s;
					return;
				}
			}
		}
	}

	static SessionCharGen::Description Describe(const std::string& race, const std::string& cls, int alignment, const SessionCharGen::Roll& roll, bool tob, const std::string& name, int kit = 0)
	{
		SessionCharGen::Description d;
		d.sex = 1;
		d.race = race;
		d.classRow = cls;
		d.kit = kit;
		d.alignment = alignment;
		d.abilities = roll.scores;
		d.strExtra = roll.strExtra;
		// a 5e game with backgrounds (the mod's component 95): the Sage's +1 to CON, INT and WIS (not STR, which
		// may carry exceptional strength)
		if (const FifthEditionRules::Background* sage = FifthEditionRules::Active().GetBackground("SAGE")) {
			d.background.background = "SAGE";
			for (int ability : sage->abilities) {
				if (ability < 0 || ability > 5) continue;
				d.background.increases[size_t(ability)] = 1;
				d.abilities[size_t(ability)] += 1;
			}
		}
		d.colors = { 30, 31, 32, 33, 34, 35, 36 };
		Portraits(d);
		d.sound = "MALE001";
		d.name = name;
		d.bio = "Raised in Candlekeep, more or less.";
		std::string why;
		EXPECT_TRUE(SessionCharGen::Complete(d, SessionCharGen::Campaign { tob }, &why)) << why;
		return d;
	}

	static bool Refused(Server& server, uint8_t seat, const SessionCharGen::Description& d)
	{
		const int before = server.GetGame()->GetPartySize(false);
		const size_t pending = server.PendingCharacters();
		if (Send(server, seat, { Character(d) }).accepted != 1) return true;
		server.SimTick();
		const bool rejected = HasEvent(server, seat, Valhalla::EventType::CommandRejected);
		return rejected && server.GetGame()->GetPartySize(false) == before && server.PendingCharacters() == pending;
	}
};

TEST_F(SessionRealDataTest, RollsComeFromTheSimulationAndRepeat)
{
	std::vector<SessionCharGen::Roll> rolls[2];
	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		StartLobby(server);
		NewCampaign(server, false);
		for (int i = 0; i < 5; ++i) {
			rolls[replica].push_back(RollFor(server, uint8_t(i % 3), "HUMAN", "FIGHTER"));
		}
		rolls[replica].push_back(RollFor(server, 1, "DWARF", "FIGHTER"));
		hashes[replica] = server.StateHash();
		for (const SessionCharGen::Roll& roll : rolls[replica]) {
			EXPECT_GE(roll.total, 75);
			EXPECT_GE(roll.strExtra, 1); // fighters have exceptional strength
			EXPECT_LE(roll.strExtra, 100);
		}
		// a dwarf's constitution is at least 11, its charisma at most 17 (abracerq, abracead)
		EXPECT_GE(rolls[replica].back().scores[2], 11);
		EXPECT_LE(rolls[replica].back().scores[5], 17);
		// bad rolls are refused
		EXPECT_EQ(Send(server, 1, { Roll("NOBODY", "FIGHTER") }).accepted, 1u);
		server.SimTick();
		EXPECT_TRUE(HasEvent(server, 1, Valhalla::EventType::CommandRejected));
	}
	EXPECT_EQ(hashes[0], hashes[1]);
	ASSERT_EQ(rolls[0].size(), rolls[1].size());
	for (size_t i = 0; i < rolls[0].size(); ++i) {
		EXPECT_EQ(rolls[0][i].scores, rolls[1][i].scores) << i;
		EXPECT_EQ(rolls[0][i].strExtra, rolls[1][i].strExtra) << i;
	}
	// not all the same: the rolls go on
	EXPECT_NE(rolls[0][0].scores, rolls[0][1].scores);

	// a seat asking for many rolls at once gets two a tick, and the others theirs
	Server server;
	StartLobby(server);
	NewCampaign(server, false);
	const std::vector<Command> many(6, Roll("HUMAN", "FIGHTER"));
	EXPECT_EQ(Send(server, 1, many).accepted, 6u);
	EXPECT_EQ(Send(server, 2, { Roll("ELF", "MAGE") }).accepted, 1u);
	server.SimTick();
	EXPECT_EQ(server.Rolls(1).size(), Valhalla::MaxCharGenRequestsPerSeat);
	EXPECT_EQ(server.Rolls(2).size(), 1u);
	EXPECT_TRUE(HasEvent(server, 1, Valhalla::EventType::CommandRejected));
	EXPECT_FALSE(HasEvent(server, 2, Valhalla::EventType::CommandRejected));
}

TEST_F(SessionRealDataTest, IllegalCharactersAreRefused)
{
	Server server;
	StartLobby(server);
	NewCampaign(server, false);
	const SessionCharGen::Roll roll = RollFor(server, 0, "HUMAN", "PALADIN");
	const SessionCharGen::Description good = Describe("HUMAN", "PALADIN", 0x11, roll, false, "Keldorn II");
	std::string why;
	ASSERT_TRUE(SessionCharGen::Validate(good, SessionCharGen::Campaign { false }, server.Rolls(0), &why)) << why;

	SessionCharGen::Description d = good;
	d.alignment = 0x33; // a chaotic evil paladin
	EXPECT_TRUE(Refused(server, 0, d));
	d = good;
	d.race = "HALFLING"; // halflings cannot be paladins
	EXPECT_TRUE(Refused(server, 0, d));
	d = good;
	d.abilities[5] = 3; // paladins need charisma 17
	EXPECT_TRUE(Refused(server, 0, d));
	d = good;
	d.abilities[0] = std::max(3, d.abilities[0] - 1); // not the rolled total
	if (d.abilities[0] != good.abilities[0]) {
		EXPECT_TRUE(Refused(server, 0, d));
	}
	d = good;
	d.strExtra = good.strExtra == 100 ? 99 : good.strExtra + 1;
	EXPECT_TRUE(Refused(server, 0, d));
	d = good;
	if (!d.profs.empty()) {
		d.profs[0].second += 1; // a point too many
		EXPECT_TRUE(Refused(server, 0, d));
	}
	d = good;
	d.skills = { { "STEALTH", 20 } }; // paladins learn no thief skills
	EXPECT_TRUE(Refused(server, 0, d));
	d = good;
	d.kit = 1; // not a paladin kit
	EXPECT_TRUE(Refused(server, 0, d));
	d = good;
	d.wizardSpells = { ResRef("SPWI112") };
	EXPECT_TRUE(Refused(server, 0, d));
	d = good;
	d.portraitLarge = "NOSUCHPT";
	EXPECT_TRUE(Refused(server, 0, d));
	d = good;
	d.name.clear();
	EXPECT_TRUE(Refused(server, 0, d));
	d = good;
	d.name = "Bad\x07Name";
	EXPECT_TRUE(Refused(server, 0, d));
	d = good;
	d.name = std::string(SessionCharGen::MaxName + 1, 'x');
	EXPECT_TRUE(Refused(server, 0, d));

	// a mage picks exactly its spells, from what it may learn
	const SessionCharGen::Roll mageRoll = RollFor(server, 0, "ELF", "MAGE");
	const SessionCharGen::Description mage = Describe("ELF", "MAGE", 0x22, mageRoll, false, "Xan II");
	ASSERT_TRUE(SessionCharGen::Validate(mage, SessionCharGen::Campaign { false }, server.Rolls(0), &why)) << why;
	ASSERT_FALSE(mage.wizardSpells.empty());
	d = mage;
	d.wizardSpells.pop_back();
	EXPECT_FALSE(SessionCharGen::Validate(d, SessionCharGen::Campaign { false }, server.Rolls(0), &why));
	d = mage;
	d.wizardSpells.push_back(d.wizardSpells.front()); // twice
	EXPECT_FALSE(SessionCharGen::Validate(d, SessionCharGen::Campaign { false }, server.Rolls(0), &why));
	d = mage;
	d.wizardSpells.back() = ResRef("SPWI901"); // ninth level at the start
	EXPECT_FALSE(SessionCharGen::Validate(d, SessionCharGen::Campaign { false }, server.Rolls(0), &why));
	// a level-1 mage casts only 1st-level spells, so it learns only those (splwizkn.2da offers
	// some of every level at every level)
	for (const ResRef& spell : mage.wizardSpells) {
		EXPECT_TRUE(spell.BeginsWith("SPWI1")) << spell.c_str();
	}
	d = mage;
	d.wizardSpells.back() = ResRef("SPWI201");
	EXPECT_FALSE(SessionCharGen::Validate(d, SessionCharGen::Campaign { false }, server.Rolls(0), &why));

	// fuzzed descriptions: refused or valid, the server never falls over
	std::mt19937 rng(99);
	const std::string text = SessionCharGen::Encode(good);
	for (int i = 0; i < 300; ++i) {
		std::string mutated = text;
		const size_t at = rng() % mutated.size();
		mutated[at] = char(' ' + rng() % 90);
		SessionCharGen::Description out;
		if (!SessionCharGen::Decode(mutated, out, &why)) continue;
		(void) SessionCharGen::Validate(out, SessionCharGen::Campaign { false }, server.Rolls(0), &why);
	}
	// nothing was made
	EXPECT_EQ(server.GetGame()->GetPartySize(false), 0);
}

TEST_F(SessionRealDataTest, SeatsCreateTheirCharactersAndTheHostStarts)
{
	uint64_t startHash[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		StartLobby(server);
		NewCampaign(server, false);
		// seat 1 is done first: its character waits for the protagonist
		const SessionCharGen::Roll roll1 = RollFor(server, 1, "DWARF", "FIGHTER");
		ASSERT_EQ(Send(server, 1, { Character(Describe("DWARF", "FIGHTER", 0x12, roll1, false, "Korgan II")) }).accepted, 1u);
		server.SimTick();
		ASSERT_EQ(server.PendingCharacters(), 1u);
		Valhalla::EventData session;
		ASSERT_TRUE(HasEvent(server, 1, Valhalla::EventType::Session, &session));
		EXPECT_EQ(session.pendingSeats, 1u << 1);
		// a second character of seat 1 is refused
		const SessionCharGen::Roll again = RollFor(server, 1, "HUMAN", "FIGHTER");
		EXPECT_TRUE(Refused(server, 1, Describe("HUMAN", "FIGHTER", 0x11, again, false, "Twice")));
		// the game cannot start yet
		ASSERT_EQ(Send(server, 0, { Command(CommandVerb::StartGame) }).accepted, 1u);
		server.SimTick();
		EXPECT_EQ(server.Phase(), SessionPhase::CharGen);

		const SessionCharGen::Roll roll0 = RollFor(server, 0, "HUMAN", "MAGE");
		ASSERT_EQ(Send(server, 0, { Character(Describe("HUMAN", "MAGE", 0x22, roll0, false, "Gorion's Ward")) }).accepted, 1u);
		server.SimTick();
		Game* game = server.GetGame();
		ASSERT_EQ(game->GetPartySize(false), 2);
		EXPECT_EQ(server.PendingCharacters(), 0u);
		const Actor* protagonist = game->FindPC(1);
		const Actor* second = game->FindPC(2);
		ASSERT_TRUE(protagonist && second);
		EXPECT_EQ(protagonist->GetName(), StringFromUtf8("Gorion's Ward"));
		EXPECT_EQ(server.OwnerOf(protagonist), int(Game::HostSeat));
		EXPECT_EQ(server.OwnerOf(second), 1);
		EXPECT_EQ(protagonist->GetBase(IE_CLASS), 1u);
		EXPECT_EQ(second->GetBase(IE_RACE), 4u); // DWARF
		// made at level 1 with no experience: the campaign's comes with the start
		EXPECT_EQ(protagonist->GetBase(IE_XP), 0u);
		EXPECT_EQ(protagonist->GetBase(IE_LEVEL), 1u);
		EXPECT_EQ(second->GetBase(IE_XP), 0u);
		EXPECT_EQ(second->GetBase(IE_LEVEL), 1u);
		EXPECT_GT(protagonist->GetBase(IE_MAXHITPOINTS), 0u);
		EXPECT_GT(protagonist->spellbook.GetKnownSpellsCount(IE_SPELL_TYPE_WIZARD, 0), 0u);

		ASSERT_EQ(Send(server, 0, { Command(CommandVerb::StartGame) }).accepted, 1u);
		server.SimTick();
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		game = server.GetGame();
		ASSERT_NE(game->GetCurrentArea(), nullptr);
		EXPECT_EQ(game->GetCurrentArea()->GetScriptRef(), ResRef("AR0602")); // Irenicus' dungeon
		EXPECT_FALSE(server.SessionSave().empty());
		EXPECT_EQ(server.SavesDone(), 1u);
		// every character the seats made gets the campaign's experience (clskills STARTXP: BG2
		// starts at level 7-8) and stays at level 1 until it levels up in the game
		for (unsigned int slot : { 1u, 2u }) {
			const Actor* pc = game->FindPC(slot);
			ASSERT_NE(pc, nullptr);
			EXPECT_EQ(pc->GetBase(IE_XP), 89000u);
			EXPECT_EQ(pc->GetBase(IE_LEVEL), 1u);
		}
		startHash[replica] = server.StateHash();
		// the session's save goes to every seat as a Join
		bool joined = false;
		for (int i = 0; i < 40 && !joined; ++i) {
			for (const Valhalla::EventData& event : SeatEvents(server, 2)) {
				joined = joined || (event.type == Valhalla::EventType::SaveReady && event.kind == uint8_t(Valhalla::SaveAction::Join));
			}
			if (!joined) server.SimTick();
		}
		EXPECT_TRUE(joined);
		for (int i = 0; i < 30; ++i) {
			server.SimTick();
		}
		// the views show the party with its owners
		Valhalla::ViewData view;
		ASSERT_TRUE(Valhalla::DecodeView(server.View(1).data(), server.View(1).size(), view));
		ASSERT_EQ(view.party.size(), 2u);
		EXPECT_EQ(view.party[1].owner, 1);
	}
	EXPECT_EQ(startHash[0], startHash[1]);
}

TEST_F(SessionRealDataTest, PortraitsAndVoiceSetsTravelThroughTheSession)
{
	// a seat's own portrait and voice set (made up here): uploaded in parts, checked, kept in the
	// cache under their content's names, sent to every seat and kept by the game's saves
	const std::vector<uint8_t> large = AssetSamples::Bmp(210, 330, 24, 7);
	const std::vector<uint8_t> small = AssetSamples::Bmp(54, 84, 8, 7);
	const std::map<char, std::vector<uint8_t>> clips { { 'a', AssetSamples::Ogg(9000, 1) }, { 'b', AssetSamples::Ogg(5000, 2) }, { '0', AssetSamples::Wav(4000, 3) } };
	const std::string largeName = SessionAssets::PortraitName(large, true);
	const std::string smallName = SessionAssets::PortraitName(small, false);
	const std::string setName = SessionAssets::VoiceSetName(clips);
	std::vector<Command> upload;
	const auto add = [&upload](const std::vector<SessionAssets::Chunk>& chunks) {
		for (const SessionAssets::Chunk& chunk : chunks) {
			Command cmd(CommandVerb::CharacterAsset);
			cmd.ints = { chunk.kind, chunk.offset, chunk.total, chunk.clip };
			cmd.text = chunk.bytes;
			upload.push_back(std::move(cmd));
		}
	};
	add(SessionAssets::Chunks(SessionAssets::Kind::LargePortrait, large));
	add(SessionAssets::Chunks(SessionAssets::Kind::SmallPortrait, small));
	for (const auto& clip : clips) {
		add(SessionAssets::Chunks(SessionAssets::Kind::VoiceClip, clip.second, clip.first, clips.size()));
	}

	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		StartLobby(server);
		NewCampaign(server, false);
		CacheDir& cache = core->GetCache();
		for (const std::string& file : { largeName + ".bmp", smallName + ".bmp", setName + "a.wav", setName + "b.wav", setName + "0.wav" }) {
			cache.Remove(file);
		}
		const SessionCharGen::Roll roll1 = RollFor(server, 1, "ELF", "THIEF");
		SessionCharGen::Description d = Describe("ELF", "THIEF", 0x13, roll1, false, "Upload");
		d.portraitLarge = ResRef(largeName);
		d.portraitSmall = ResRef(smallName);
		d.sound = setName;
		// before the files: refused (and nothing kept)
		EXPECT_TRUE(Refused(server, 1, d));
		// the parts, one a command (Valhalla's command_max), a few a tick
		for (size_t i = 0; i < upload.size(); ++i) {
			ASSERT_EQ(Send(server, 1, { upload[i] }).accepted, 1u) << i;
			if (i % 4 != 3 && i + 1 < upload.size()) continue;
			server.SimTick();
			ASSERT_FALSE(HasEvent(server, 1, Valhalla::EventType::CommandRejected)) << i;
		}
		// a fifth part in a tick is refused
		for (size_t i = 0; i < 5; ++i) {
			Send(server, 2, { upload[i] });
		}
		server.SimTick();
		EXPECT_TRUE(HasEvent(server, 2, Valhalla::EventType::CommandRejected));
		// a bad part is refused when it runs
		Command bad = upload[1];
		ASSERT_EQ(Send(server, 1, { bad }).accepted, 1u);
		server.SimTick();
		EXPECT_TRUE(HasEvent(server, 1, Valhalla::EventType::CommandRejected));
		// another seat cannot use seat 1's uploads
		const SessionCharGen::Roll roll2 = RollFor(server, 2, "ELF", "THIEF");
		SessionCharGen::Description other = Describe("ELF", "THIEF", 0x13, roll2, false, "Borrower");
		other.portraitLarge = d.portraitLarge;
		other.portraitSmall = d.portraitSmall;
		EXPECT_TRUE(Refused(server, 2, other));
		EXPECT_FALSE(cache.Exists(largeName + ".bmp"));

		ASSERT_EQ(Send(server, 1, { Character(d) }).accepted, 1u);
		server.SimTick();
		ASSERT_FALSE(HasEvent(server, 1, Valhalla::EventType::CommandRejected));
		ASSERT_EQ(server.PendingCharacters(), 1u);
		for (const std::string& file : { largeName + ".bmp", smallName + ".bmp", setName + "a.wav", setName + "b.wav", setName + "0.wav" }) {
			EXPECT_TRUE(cache.Exists(file)) << file;
			EXPECT_EQ(core->SavedExtension(file), 2) << file;
		}
		// every seat gets them on the save channel, as assets
		bool sent = false;
		for (int i = 0; i < 20 && !sent; ++i) {
			for (const Valhalla::EventData& event : SeatEvents(server, 2)) {
				sent = sent || (event.type == Valhalla::EventType::SaveReady && event.kind == uint8_t(Valhalla::SaveAction::Assets) && event.chunks == 5);
			}
			if (!sent) server.SimTick();
		}
		EXPECT_TRUE(sent);

		const SessionCharGen::Roll roll0 = RollFor(server, 0, "HUMAN", "FIGHTER");
		ASSERT_EQ(Send(server, 0, { Character(Describe("HUMAN", "FIGHTER", 0x11, roll0, false, "Host")) }).accepted, 1u);
		server.SimTick();
		ASSERT_EQ(Send(server, 0, { Command(CommandVerb::StartGame) }).accepted, 1u);
		server.SimTick();
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		const Actor* pc = server.GetGame()->FindPC(2);
		ASSERT_NE(pc, nullptr);
		EXPECT_EQ(pc->SmallPortrait, ResRef(smallName));
		EXPECT_EQ(pc->LargePortrait, ResRef(largeName));
		ASSERT_NE(pc->PCStats, nullptr);
		EXPECT_EQ(MBStringFromString(pc->GetSoundFolder(0, ResRef())), setName);
		// the game's save keeps them (its .sav names its files in the clear)
		std::vector<uint8_t> sav;
		ASSERT_TRUE(SaveGameIterator::ReadSaveFile(server.SessionSave(), "BALDUR.SAV", sav, 64u << 20));
		const std::string savText(sav.begin(), sav.end());
		for (const std::string& file : { largeName + ".bmp", smallName + ".bmp", setName + "a.wav", setName + "0.wav" }) {
			EXPECT_NE(savText.find(file), std::string::npos) << file;
		}
		hashes[replica] = server.StateHash();
	}
	EXPECT_EQ(hashes[0], hashes[1]);
}

TEST_F(SessionRealDataTest, AnUploadComesAsOneMessage)
{
	// a seat's own full size portraits (BG2:EE's 210x330 and 54x84, 24-bit) and a voice set of
	// 37 clips (about 1.8 MiB) as one large message (Valhalla SPEC §20.11a): taken whole at the next
	// tick, before that tick's commands, past the per tick limit on parts, checked as the parts
	// always are; the character made with them right after; both replicas equal
	const std::vector<uint8_t> large = AssetSamples::Bmp(210, 330, 24, 9);
	const std::vector<uint8_t> small = AssetSamples::Bmp(54, 84, 24, 9);
	std::map<char, std::vector<uint8_t>> clips;
	for (size_t i = 0; i < SessionAssets::MaxClips; ++i) {
		clips[SessionAssets::ClipSuffixes[i]] = AssetSamples::Ogg(48000, uint8_t(i + 1));
	}
	const std::string largeName = SessionAssets::PortraitName(large, true);
	const std::string smallName = SessionAssets::PortraitName(small, false);
	const std::string setName = SessionAssets::VoiceSetName(clips);
	std::vector<Command> parts = UploadParts(SessionAssets::Kind::LargePortrait, large);
	for (const std::vector<Command>& more : { UploadParts(SessionAssets::Kind::SmallPortrait, small) }) {
		parts.insert(parts.end(), more.begin(), more.end());
	}
	size_t voiceBytes = 0;
	for (const auto& clip : clips) {
		const std::vector<Command> more = UploadParts(SessionAssets::Kind::VoiceClip, clip.second, clip.first, clips.size());
		parts.insert(parts.end(), more.begin(), more.end());
		voiceBytes += clip.second.size();
	}
	EXPECT_GT(voiceBytes, 1700000u);
	const std::vector<uint8_t> message = UploadMessage(parts);
	ASSERT_LE(message.size(), Valhalla::MaxUploadMessage);

	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		StartLobby(server);
		NewCampaign(server, false);
		CacheDir& cache = core->GetCache();
		const std::vector<std::string> files { largeName + ".bmp", smallName + ".bmp", setName + "a.wav", setName + "0.wav" };
		for (const std::string& file : files) {
			cache.Remove(file);
		}
		const SessionCharGen::Roll roll1 = RollFor(server, 1, "ELF", "THIEF");
		SessionCharGen::Description d = Describe("ELF", "THIEF", 0x13, roll1, false, "Message");
		d.portraitLarge = ResRef(largeName);
		d.portraitSmall = ResRef(smallName);
		d.sound = setName;
		// a mangled message is refused whole, and nothing of it is kept
		std::vector<uint8_t> mangled = message;
		mangled[message.size() / 2] ^= 0x5A;
		mangled.resize(message.size() - 3);
		EXPECT_EQ(server.SubmitUpload(1, mangled.data(), mangled.size()).accepted, 0u);
		server.SimTick();
		EXPECT_TRUE(HasEvent(server, 1, Valhalla::EventType::CommandRejected));
		EXPECT_TRUE(Refused(server, 1, d));
		// the whole message at once, then the character in the next tick
		ASSERT_EQ(server.SubmitUpload(1, message.data(), message.size()).accepted, parts.size());
		server.SimTick();
		ASSERT_FALSE(HasEvent(server, 1, Valhalla::EventType::CommandRejected));
		ASSERT_EQ(Send(server, 1, { Character(d) }).accepted, 1u);
		server.SimTick();
		ASSERT_FALSE(HasEvent(server, 1, Valhalla::EventType::CommandRejected));
		ASSERT_EQ(server.PendingCharacters(), 1u);
		for (const std::string& file : files) {
			EXPECT_TRUE(cache.Exists(file)) << file;
		}
		// a seat that is not in the session sends nothing
		server.SetSeatActive(3, false);
		EXPECT_EQ(server.SubmitUpload(3, message.data(), message.size()).accepted, 0u);
		hashes[replica] = server.StateHash();
	}
	EXPECT_EQ(hashes[0], hashes[1]);
}

TEST_F(SessionRealDataTest, ThroneOfBhaalStartsWithItsExperienceAndGear)
{
	Server server;
	StartLobby(server);
	NewCampaign(server, true);
	EXPECT_EQ(server.Campaign(), Valhalla::SessionCampaign::ThroneOfBhaal);
	const SessionCharGen::Roll roll = RollFor(server, 0, "HUMAN", "FIGHTER");
	ASSERT_EQ(Send(server, 0, { Character(Describe("HUMAN", "FIGHTER", 0x11, roll, true, "Bhaalspawn")) }).accepted, 1u);
	server.SimTick();
	ASSERT_EQ(server.GetGame()->GetPartySize(false), 1);
	ASSERT_EQ(Send(server, 0, { Command(CommandVerb::StartGame) }).accepted, 1u);
	server.SimTick();
	ASSERT_EQ(server.Phase(), SessionPhase::Playing);
	Game* game = server.GetGame();
	const Actor* pc = game->FindPC(1);
	ASSERT_NE(pc, nullptr);
	EXPECT_EQ(pc->GetBase(IE_XP), 2500000u); // clskills STARTXP2, given at the start
	EXPECT_EQ(pc->GetBase(IE_LEVEL), 1u); // to level up in the game
	EXPECT_GE(game->Expansion, 5u);
	EXPECT_EQ(core->GlobalScript, ResRef("BALDUR25"));
	const auto intob = game->locals.find("INTOB");
	ASSERT_NE(intob, game->locals.end());
	EXPECT_EQ(intob->second, 1u);
	// 25stweap's gear (GiveEquipment) and the expansion's innates (FixInnates)
	EXPECT_GT(pc->inventory.CountItems(ResRef(), false), 4);
	EXPECT_TRUE(pc->spellbook.KnowSpell(ResRef("SPIN822")));
	EXPECT_EQ(game->GetCurrentArea()->GetScriptRef(), ResRef("AR4000")); // the pocket plane
}

TEST_F(SessionRealDataTest, UnmoddedEEKitsMatchTheirOwnKitIDs)
{
	// an EE kit stat holds KITIDS: matched exactly, a Kensai is no Berserker (usability bit 1), a Sun Soul
	// monk no Dark Moon one (both usability 0x4000), in the unmodded game
	Server server;
	StartLobby(server, 1);
	NewCampaign(server, false);
	const SessionCharGen::Roll roll = RollFor(server, 0, "HUMAN", "FIGHTER");
	ASSERT_EQ(Send(server, 0, { Character(Describe("HUMAN", "FIGHTER", 0x11, roll, false, "Kit Reader")) }).accepted, 1u);
	server.SimTick();
	Actor* pc = server.GetGame()->FindPC(1);
	ASSERT_NE(pc, nullptr);
	AutoTable kitlist = gamedata->LoadTable("kitlist");
	ASSERT_TRUE(kitlist);
	int checked = 0;
	std::set<ieDword> seen;
	const TableMgr::index_t idsColumn = kitlist->GetColumnIndex("KITIDS");
	ASSERT_TRUE(idsColumn != TableMgr::npos);
	for (TableMgr::index_t index = 0; index < kitlist->GetRowCount(); ++index) {
		// the EE kits (Sun Soul, Dark Moon, Dragon Disciple...): usability 0x4000 and their own KITIDS
		const ieDword usability = strtounsigned<ieDword>(kitlist->QueryField(index, kitlist->GetColumnIndex("UNUSABLE")).c_str(), nullptr, 16);
		const ieDword kitId = strtounsigned<ieDword>(kitlist->QueryField(index, idsColumn).c_str(), nullptr, 0);
		if ((kitId & 0xffffc000) != 0x4000 || usability == 0xffffffff) continue; // KITIDS form; not the creature kits
		if (!seen.insert(kitId).second) continue; // LATHANDER_X shares Lathander's ID: the first row
		const ieDword cls = ieDword(kitlist->QueryFieldSigned<int>(index, kitlist->GetColumnIndex("CLASS")));
		pc->SetBase(IE_CLASS, cls);
		pc->SetBase(IE_KIT, kitId);
		pc->RefreshEffects();
		EXPECT_EQ(pc->ClassKitIndex(), index) << kitlist->QueryField(index, kitlist->GetColumnIndex("ROWNAME"));
		++checked;
	}
	EXPECT_GE(checked, 20);
}

TEST_F(SessionRealDataTest, ALateSeatCreatesItsCharacterInTheRunningGame)
{
	Server server;
	StartLobby(server, 3);
	server.SetSeatActive(2, false);
	NewCampaign(server, false);
	const SessionCharGen::Roll roll = RollFor(server, 0, "HUMAN", "THIEF");
	ASSERT_EQ(Send(server, 0, { Character(Describe("HUMAN", "THIEF", 0x22, roll, false, "Protagonist")) }).accepted, 1u);
	server.SimTick();
	ASSERT_EQ(Send(server, 0, { Command(CommandVerb::StartGame) }).accepted, 1u);
	server.SimTick();
	ASSERT_EQ(server.Phase(), SessionPhase::Playing);
	for (int i = 0; i < 20; ++i) {
		server.SimTick();
	}
	// seat 2 joins: the session's state, then its character next to the protagonist
	server.SetSeatActive(2, true);
	server.SimTick();
	Valhalla::EventData session;
	ASSERT_TRUE(HasEvent(server, 2, Valhalla::EventType::Session, &session));
	EXPECT_EQ(session.phase, SessionPhase::Playing);
	EXPECT_EQ(session.partySize, 1);
	const SessionCharGen::Roll late = RollFor(server, 2, "ELF", "RANGER");
	ASSERT_EQ(Send(server, 2, { Character(Describe("ELF", "RANGER", 0x21, late, false, "Latecomer")) }).accepted, 1u);
	server.SimTick();
	Game* game = server.GetGame();
	ASSERT_EQ(game->GetPartySize(false), 2);
	const Actor* protagonist = game->FindPC(1);
	const Actor* pc = game->FindPC(2);
	ASSERT_TRUE(protagonist && pc);
	EXPECT_EQ(server.OwnerOf(pc), 2);
	EXPECT_EQ(pc->GetCurrentArea(), protagonist->GetCurrentArea());
	EXPECT_LT(Distance(pc->Pos, protagonist->Pos), 400u);
	// level 1 with the campaign's experience, as the others started
	EXPECT_EQ(pc->GetBase(IE_XP), 89000u);
	EXPECT_EQ(pc->GetBase(IE_LEVEL), 1u);
	for (int i = 0; i < 10; ++i) {
		server.SimTick();
	}
	// seat 2 leaves: its character stays, the host's now
	server.SetSeatActive(2, false);
	server.SimTick();
	server.SimTick();
	EXPECT_EQ(game->GetPartySize(false), 2);
	EXPECT_EQ(server.OwnerOf(pc), int(Game::HostSeat));
}


TEST_F(SessionRealDataTest, ImportedCharactersStartAsNewOnes)
{
	// a character played a while: far more experience, gold and an item than a start allows
	Server first;
	StartLobby(first);
	NewCampaign(first, false);
	const SessionCharGen::Roll roll = RollFor(first, 0, "HALF_ELF", "FIGHTER_MAGE");
	ASSERT_EQ(Send(first, 0, { Character(Describe("HALF_ELF", "FIGHTER_MAGE", 0x22, roll, false, "Veteran")) }).accepted, 1u);
	first.SimTick();
	Actor* veteran = first.GetGame()->FindPC(1);
	ASSERT_NE(veteran, nullptr);
	veteran->SetBase(IE_XP, 3000000);
	veteran->SetBase(IE_GOLD, 50000);
	veteran->SetBase(IE_LEVEL, 17);
	veteran->SetBase(IE_LEVEL2, 16);
	veteran->inventory.AddSlotItemRes(ResRef("SW1H08"), -3, 1); // a long sword +2
	ASSERT_TRUE(Export(*veteran, "VETERAN"));
	// one with impossible strength, one dual-classed
	const ieDword strength = veteran->GetBase(IE_STR);
	const ieDword veteranClass = veteran->GetBase(IE_CLASS);
	veteran->SetBase(IE_STR, 25);
	ASSERT_TRUE(Export(*veteran, "TOOSTRNG"));
	veteran->SetBase(IE_STR, strength);
	veteran->SetBase(IE_MC_FLAGS, veteran->GetBase(IE_MC_FLAGS) | MC_WAS_FIGHTER);
	ASSERT_TRUE(Export(*veteran, "DUALED"));
	veteran->SetBase(IE_MC_FLAGS, veteran->GetBase(IE_MC_FLAGS) & ~MC_WAS_FIGHTER);

	const std::vector<std::string> files = SessionCharGen::CharacterFiles();
	EXPECT_NE(std::find(files.begin(), files.end(), "VETERAN"), files.end());
	std::string why;
	SessionCharGen::Description file;
	ASSERT_TRUE(SessionCharGen::ReadCharacterFile("veteran", file, &why)) << why; // any case
	EXPECT_EQ(file.importFrom, "veteran");
	EXPECT_EQ(file.race, "HALF_ELF");
	EXPECT_EQ(file.classRow, "FIGHTER_MAGE");
	EXPECT_EQ(file.abilities, roll.scores);
	EXPECT_EQ(file.name, "Veteran");
	EXPECT_FALSE(file.portraitSmall.IsEmpty());
	EXPECT_FALSE(SessionCharGen::ReadCharacterFile("DUALED", file, &why));
	EXPECT_FALSE(SessionCharGen::ReadCharacterFile("NOSUCH", file, &why));
	EXPECT_FALSE(SessionCharGen::ReadCharacterFile("../cache", file, &why));
	ASSERT_TRUE(SessionCharGen::ReadCharacterFile("TOOSTRNG", file, &why)) << why;
	EXPECT_FALSE(SessionCharGen::ValidateIdentity(file, SessionCharGen::Campaign { false }, &why));

	// the client's import: the scratch character has the file's identity at the start's levels
	ASSERT_TRUE(SessionCharGen::ReadCharacterFile("VETERAN", file, &why)) << why;
	ASSERT_TRUE(SessionCharGen::ValidateIdentity(file, SessionCharGen::Campaign { false }, &why)) << why;
	ASSERT_TRUE(SessionCharGen::PrepareImport(*first.GetGame(), file, 2, SessionCharGen::Campaign { false }, &why)) << why;
	const Actor* scratch = first.GetGame()->FindPC(2);
	ASSERT_NE(scratch, nullptr);
	EXPECT_EQ(scratch->GetBase(IE_XP), 0u);
	EXPECT_EQ(scratch->GetBase(IE_LEVEL), 1u);
	EXPECT_EQ(scratch->GetBase(IE_LEVEL2), 1u);
	core->GetTokenDictionary()["ValhallaImport"] = u"VETERAN";
	core->GetTokenDictionary()["CHARNAME"] = u"Veteran";
	core->GetTokenDictionary()["LargePortrait"] = StringFromUtf8(file.portraitLarge.c_str());
	core->GetTokenDictionary()["SmallPortrait"] = StringFromUtf8(file.portraitSmall.c_str());
	SessionCharGen::Description described;
	ASSERT_TRUE(SessionCharGen::Describe(*scratch, "FIGHTER_MAGE", described, &why)) << why;
	core->GetTokenDictionary()["ValhallaImport"] = u"";
	EXPECT_EQ(described.importFrom, "VETERAN");
	EXPECT_EQ(described.sex, file.sex);
	EXPECT_EQ(described.race, file.race);
	EXPECT_EQ(described.kit, file.kit);
	EXPECT_EQ(described.alignment, file.alignment);
	EXPECT_EQ(described.abilities, file.abilities);
	EXPECT_EQ(described.strExtra, file.strExtra);

	// a new game imports it: no roll, a new character of the start
	Server server;
	StartLobby(server);
	NewCampaign(server, false);
	SessionCharGen::Description d = file;
	d.bio = "Back again.";
	ASSERT_TRUE(SessionCharGen::Complete(d, SessionCharGen::Campaign { false }, &why)) << why;
	ASSERT_TRUE(server.Rolls(0).empty());
	ASSERT_TRUE(SessionCharGen::Validate(d, SessionCharGen::Campaign { false }, server.Rolls(0), &why)) << why;
	// not the file's: refused
	SessionCharGen::Description wrong = d;
	wrong.abilities[1] = wrong.abilities[1] > 10 ? wrong.abilities[1] - 1 : wrong.abilities[1] + 1;
	EXPECT_TRUE(Refused(server, 0, wrong));
	wrong = d;
	wrong.alignment = wrong.alignment == 0x22 ? 0x11 : 0x22;
	EXPECT_TRUE(Refused(server, 0, wrong));
	wrong = d;
	wrong.importFrom = "NOSUCH";
	EXPECT_TRUE(Refused(server, 0, wrong));
	wrong = d;
	wrong.importFrom = "TOOSTRNG";
	EXPECT_TRUE(Refused(server, 0, wrong));
	wrong = d;
	wrong.importFrom.clear(); // then it needs a roll
	EXPECT_TRUE(Refused(server, 0, wrong));
	// its skills and proficiencies are a new character's
	wrong = d;
	wrong.profs.emplace_back(10, 1);
	EXPECT_TRUE(Refused(server, 0, wrong));

	ASSERT_EQ(Send(server, 0, { Character(d) }).accepted, 1u);
	server.SimTick();
	EXPECT_FALSE(HasEvent(server, 0, Valhalla::EventType::CommandRejected));
	const Actor* pc = server.GetGame()->FindPC(1);
	ASSERT_NE(pc, nullptr);
	EXPECT_EQ(pc->GetName(), StringFromUtf8("Veteran"));
	EXPECT_EQ(pc->GetBase(IE_XP), 0u); // level 1, as a new character
	EXPECT_EQ(pc->GetBase(IE_LEVEL), 1u);
	EXPECT_EQ(pc->GetBase(IE_LEVEL2), 1u);
	EXPECT_LT(pc->GetBase(IE_GOLD), 50000u);
	EXPECT_EQ(pc->inventory.FindItem(ResRef("SW1H08"), 0), -1);
	EXPECT_EQ(pc->GetBase(IE_STR), ieDword(file.abilities[0]));
	EXPECT_EQ(pc->GetBase(IE_ALIGNMENT), ieDword(file.alignment));
	EXPECT_EQ(pc->GetBase(IE_CLASS), veteranClass); // veteran was a different game's
	// the start gives it the campaign's experience, as a new character's
	ASSERT_EQ(Send(server, 0, { Command(CommandVerb::StartGame) }).accepted, 1u);
	server.SimTick();
	ASSERT_EQ(server.Phase(), SessionPhase::Playing);
	pc = server.GetGame()->FindPC(1);
	ASSERT_NE(pc, nullptr);
	EXPECT_EQ(pc->GetBase(IE_XP), 89000u);
	EXPECT_EQ(pc->GetBase(IE_LEVEL), 1u);
}

TEST_F(SessionRealDataTest, APickedCharacterFileTravelsThroughTheSession)
{
	// a character exported elsewhere, picked by seat 1's player (Valhalla's players' own files):
	// not in the game's characters folder, so its bytes go to the server in CharacterAsset parts
	Server first;
	StartLobby(first);
	NewCampaign(first, false);
	const SessionCharGen::Roll roll = RollFor(first, 0, "DWARF", "FIGHTER");
	ASSERT_EQ(Send(first, 0, { Character(Describe("DWARF", "FIGHTER", 0x11, roll, false, "Picked")) }).accepted, 1u);
	first.SimTick();
	Actor* made = first.GetGame()->FindPC(1);
	ASSERT_NE(made, nullptr);
	made->SetBase(IE_XP, 500000);
	ASSERT_TRUE(Export(*made, "PICKED"));
	const ieDword madeRace = made->GetBase(IE_RACE);
	std::vector<uint8_t> bytes;
	{
		FileStream file;
		ASSERT_TRUE(file.Open(PathJoin(CharactersDir(), "PICKED.chr")) || file.Open(PathJoin(CharactersDir(), "picked.chr")));
		bytes.resize(size_t(file.Size()));
		ASSERT_EQ(file.Read(bytes.data(), bytes.size()), static_cast<strret_t>(bytes.size()));
	}
	std::string why;
	ASSERT_TRUE(SessionAssets::CheckCharacterFile(bytes.data(), bytes.size(), &why)) << why;
	const std::string name = SessionAssets::CharacterFileName(bytes);
	// the client's side: the identity from the bytes (none of the folder's files has this name)
	SessionCharGen::Description file;
	EXPECT_FALSE(SessionCharGen::ReadCharacterFile(name, file, &why)); // no bytes: not arrived
	ASSERT_TRUE(SessionCharGen::ReadCharacterFile(name, file, &why, &bytes)) << why;
	EXPECT_EQ(file.importFrom, name);
	EXPECT_EQ(file.race, "DWARF");
	EXPECT_EQ(file.abilities, roll.scores);
	std::vector<uint8_t> other = bytes;
	other.back() ^= 1;
	EXPECT_FALSE(SessionCharGen::ReadCharacterFile(name, file, &why, &other)); // not the file named
	ASSERT_TRUE(SessionCharGen::ReadCharacterFile(name, file, &why, &bytes)) << why;
	SessionCharGen::Description d = file;
	ASSERT_TRUE(SessionCharGen::Complete(d, SessionCharGen::Campaign { false }, &why)) << why;

	std::vector<Command> upload;
	for (const SessionAssets::Chunk& chunk : SessionAssets::Chunks(SessionAssets::Kind::CharacterFile, bytes)) {
		Command cmd(CommandVerb::CharacterAsset);
		cmd.ints = { chunk.kind, chunk.offset, chunk.total, chunk.clip };
		cmd.text = chunk.bytes;
		upload.push_back(std::move(cmd));
	}
	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		StartLobby(server);
		NewCampaign(server, false);
		// before the file: refused; another seat cannot use seat 1's
		EXPECT_TRUE(Refused(server, 1, d));
		for (size_t i = 0; i < upload.size(); ++i) {
			ASSERT_EQ(Send(server, 1, { upload[i] }).accepted, 1u) << i;
			server.SimTick();
			ASSERT_FALSE(HasEvent(server, 1, Valhalla::EventType::CommandRejected)) << i;
		}
		EXPECT_TRUE(Refused(server, 2, d));
		// a description that is not the file's: refused
		SessionCharGen::Description wrong = d;
		wrong.alignment = wrong.alignment == 0x11 ? 0x22 : 0x11;
		EXPECT_TRUE(Refused(server, 1, wrong));
		ASSERT_EQ(Send(server, 1, { Character(d) }).accepted, 1u);
		server.SimTick();
		ASSERT_FALSE(HasEvent(server, 1, Valhalla::EventType::CommandRejected));
		ASSERT_EQ(server.PendingCharacters(), 1u);
		const SessionCharGen::Roll host = RollFor(server, 0, "HUMAN", "FIGHTER");
		ASSERT_EQ(Send(server, 0, { Character(Describe("HUMAN", "FIGHTER", 0x11, host, false, "Host")) }).accepted, 1u);
		server.SimTick();
		ASSERT_EQ(Send(server, 0, { Command(CommandVerb::StartGame) }).accepted, 1u);
		server.SimTick();
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		const Actor* pc = server.GetGame()->FindPC(2);
		ASSERT_NE(pc, nullptr);
		EXPECT_EQ(pc->GetBase(IE_RACE), madeRace);
		EXPECT_EQ(pc->GetBase(IE_STR), ieDword(roll.scores[0]));
		EXPECT_EQ(pc->GetBase(IE_LEVEL), 1u); // a new character with the file's identity
		EXPECT_EQ(pc->GetBase(IE_XP), 89000u);
		hashes[replica] = server.StateHash();
	}
	EXPECT_EQ(hashes[0], hashes[1]);

	// fuzzed files the importer might see: checked first, read or refused, never a crash
	std::mt19937 rng(17);
	for (int i = 0; i < 2000; ++i) {
		std::vector<uint8_t> bad = bytes;
		const int edits = 1 + int(rng() % 4);
		for (int e = 0; e < edits; ++e) {
			bad[rng() % bad.size()] = uint8_t(rng());
		}
		if (rng() % 4 == 0) bad.resize(rng() % bad.size());
		if (!SessionAssets::CheckCharacterFile(bad.data(), bad.size(), nullptr)) continue;
		SessionCharGen::Description out;
		SessionCharGen::ReadCharacterFile(SessionAssets::CharacterFileName(bad), out, nullptr, &bad);
	}
}

namespace {

	Command PeerCommand(CommandVerb verb, ieDword id, int32_t a = 0, int32_t b = 0, int32_t c = 0, int32_t d = 0)
	{
		Command cmd(verb);
		cmd.actors.push_back(id);
		cmd.seat = 1;
		cmd.ints = { a, b, c, d };
		return cmd;
	}

	Command PeerBatch(const std::vector<Command>& parts)
	{
		Command batch(CommandVerb::Batch);
		const std::vector<uint8_t> bytes = SerializeCommands(parts);
		batch.text.assign(bytes.begin(), bytes.end());
		batch.actors = parts.empty() ? std::vector<ieDword>() : parts[0].actors;
		batch.seat = 1;
		return batch;
	}

	Command LevelUpCommand(ieDword id, const SessionLevelUp::Choices& choices)
	{
		Command cmd = PeerCommand(CommandVerb::LevelUp, id);
		cmd.text = SessionLevelUp::Encode(choices);
		return cmd;
	}

	// every proficiency point on the first rows that take them
	SessionLevelUp::Choices SpendAll(const SessionLevelUp::Offer& offer)
	{
		SessionLevelUp::Choices choices;
		int points = offer.profPoints;
		for (const auto& entry : offer.profMax) {
			const int base = offer.profBase.at(entry.first);
			const int add = std::min(points, entry.second - base);
			if (add <= 0) continue;
			choices.profs.emplace_back(entry.first, base + add);
			points -= add;
		}
		auto skill = offer.skills.begin();
		for (int left = offer.skillPoints; left > 0 && skill != offer.skills.end(); ++skill) {
			const int add = std::min(left, 20);
			choices.skills.emplace_back(*skill, add);
			left -= add;
		}
		return choices;
	}
}

TEST_F(SessionRealDataTest, LevelUpsAreComputedFromTheChoices)
{
	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		StartLobby(server);
		NewCampaign(server, false);
		const SessionCharGen::Roll roll0 = RollFor(server, 0, "HUMAN", "MAGE");
		ASSERT_EQ(Send(server, 0, { Character(Describe("HUMAN", "MAGE", 0x22, roll0, false, "Gorion's Ward")) }).accepted, 1u);
		const SessionCharGen::Roll roll1 = RollFor(server, 1, "HUMAN", "THIEF");
		ASSERT_EQ(Send(server, 1, { Character(Describe("HUMAN", "THIEF", 0x33, roll1, false, "Yoshimo II")) }).accepted, 1u);
		server.SimTick();
		ASSERT_EQ(Send(server, 0, { Command(CommandVerb::StartGame) }).accepted, 1u);
		server.SimTick();
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		Game* game = server.GetGame();
		Actor* thief = game->FindPC(2);
		ASSERT_NE(thief, nullptr);
		ASSERT_EQ(server.OwnerOf(thief), 1);
		const ieDword id = thief->GetGlobalID();
		std::string reason;

		// the start's experience is due at level 1 (89000 XP: thief level 9), one level at a time
		SessionLevelUp::Offer offer;
		const ieDword level = thief->GetBase(IE_LEVEL);
		EXPECT_EQ(level, 1u);
		EXPECT_EQ(thief->GetBase(IE_XP), 89000u);
		ASSERT_TRUE(SessionLevelUp::Offered(*thief, offer, &reason)) << reason;
		EXPECT_EQ(offer.levels[0], 2);
		EXPECT_FALSE(CheckPeerCommand(*game, LevelUpCommand(id, {}), &reason)) << "the level's points unspent";
		thief->SetBase(IE_XP, 250000); // as the game gives it
		ASSERT_TRUE(SessionLevelUp::Offered(*thief, offer, &reason)) << reason;
		EXPECT_EQ(offer.levels[0], int(level) + 1);
		EXPECT_GT(offer.skillPoints, 0);
		EXPECT_FALSE(offer.skills.empty());
		EXPECT_EQ(offer.hlaCount, 0);

		// the old ways of raising the stats are closed to the seats
		EXPECT_FALSE(CheckPeerCommand(*game, PeerCommand(CommandVerb::SetStat, id, IE_LEVEL, offer.levels[0]), &reason));
		EXPECT_FALSE(CheckPeerCommand(*game, PeerCommand(CommandVerb::SetStat, id, IE_MAXHITPOINTS, int32_t(thief->GetBase(IE_MAXHITPOINTS)) + 10), &reason));
		EXPECT_FALSE(CheckPeerCommand(*game, PeerCommand(CommandVerb::SetStat, id, IE_TOHIT, int32_t(thief->GetBase(IE_TOHIT)) - 1), &reason));
		EXPECT_FALSE(CheckPeerCommand(*game, PeerCommand(CommandVerb::SetStat, id, IE_LOCKPICKING, int32_t(thief->GetBase(IE_LOCKPICKING)) + 5), &reason));
		EXPECT_FALSE(CheckPeerCommand(*game, PeerCommand(CommandVerb::SetStat, id, IE_LORE, int32_t(thief->GetBase(IE_LORE)) + 5), &reason));
		Command fx = PeerCommand(CommandVerb::ApplyEffect, id, int32_t(EffectOp::Apply), 5, IE_PROFICIENCYLONGSWORD, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES);
		fx.text = CommandDetail::MakeEffectText("Proficiency", ResRef(), ResRef(), ResRef());
		EXPECT_FALSE(CheckPeerCommand(*game, fx, &reason)) << "stars the actor doesn't have";
		// lowering is still fine (the GUI resets stats)
		EXPECT_TRUE(CheckPeerCommand(*game, PeerCommand(CommandVerb::SetStat, id, IE_LORE, int32_t(thief->GetBase(IE_LORE))), &reason)) << reason;

		// choices it isn't entitled to
		const SessionLevelUp::Choices good = SpendAll(offer);
		SessionLevelUp::Choices bad = good;
		ASSERT_FALSE(bad.skills.empty());
		bad.skills[0].second += 1;
		EXPECT_FALSE(CheckPeerCommand(*game, LevelUpCommand(id, bad), &reason)) << "a point too many";
		bad = good;
		bad.skills.emplace_back("NOSUCH", 1);
		EXPECT_FALSE(CheckPeerCommand(*game, LevelUpCommand(id, bad), &reason)) << "no such skill";
		bad = good;
		if (!bad.skills.empty()) {
			bad.skills.back().second -= 1;
			EXPECT_FALSE(CheckPeerCommand(*game, LevelUpCommand(id, bad), &reason)) << "a point left";
		}
		bad = good;
		for (const auto& entry : offer.profMax) {
			if (entry.second < 5) {
				bad.profs.emplace_back(entry.first, 5);
				break;
			}
		}
		EXPECT_FALSE(CheckPeerCommand(*game, LevelUpCommand(id, bad), &reason)) << "a proficiency above its limit";
		Command other = LevelUpCommand(id, good);
		other.actors[0] = game->FindPC(1)->GetGlobalID();
		EXPECT_FALSE(CheckPeerCommand(*game, other, &reason)) << "another seat's character";
		EXPECT_FALSE(CheckPeerCommand(*game, PeerBatch({ PeerCommand(CommandVerb::SetStat, id, IE_LORE, 0), LevelUpCommand(id, good) }), &reason)) << "not opening its batch";
		Command hla = PeerCommand(CommandVerb::ApplyEffect, id, int32_t(EffectOp::Apply), 1, 0, FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES);
		hla.resref = ResRef("SPCL912");
		hla.text = CommandDetail::MakeEffectText("HLA", ResRef(), ResRef(), ResRef());
		EXPECT_FALSE(CheckPeerCommand(*game, PeerBatch({ LevelUpCommand(id, good), hla }), &reason)) << "no HLAs at these levels";
		ASSERT_TRUE(CheckPeerCommand(*game, PeerBatch({ LevelUpCommand(id, good) }), &reason)) << reason;

		// the server levels the thief up
		const ieDword hp = thief->GetBase(IE_MAXHITPOINTS);
		const ieDword lockpicking = thief->GetBase(IE_LOCKPICKING);
		ASSERT_EQ(Send(server, 1, { PeerBatch({ LevelUpCommand(id, good) }) }).accepted, 1u);
		server.SimTick();
		server.SimTick();
		EXPECT_FALSE(HasEvent(server, 1, Valhalla::EventType::CommandRejected));
		EXPECT_EQ(int(thief->GetBase(IE_LEVEL)), offer.levels[0]);
		EXPECT_GT(thief->GetBase(IE_MAXHITPOINTS), hp);
		EXPECT_EQ(thief->GetBase(IE_XP), 250000u);
		int spentOnLocks = 0;
		for (const auto& skill : good.skills) {
			if (skill.first == "OPEN_LOCKS") spentOnLocks = skill.second;
		}
		EXPECT_EQ(thief->GetBase(IE_LOCKPICKING), lockpicking + ieDword(spentOnLocks));
		// the next level takes its own level-up
		// the rest of the experience, one level per level-up, until none is due
		for (int next = int(thief->GetBase(IE_LEVEL)) + 1; SessionLevelUp::Offered(*thief, offer, &reason); ++next) {
			ASSERT_EQ(offer.levels[0], next);
			ASSERT_LE(next, 40);
			ASSERT_EQ(Send(server, 1, { PeerBatch({ LevelUpCommand(id, SpendAll(offer)) }) }).accepted, 1u);
			server.SimTick();
			server.SimTick();
			ASSERT_FALSE(HasEvent(server, 1, Valhalla::EventType::CommandRejected));
			ASSERT_EQ(int(thief->GetBase(IE_LEVEL)), next);
		}
		EXPECT_EQ(thief->GetBase(IE_LEVEL), 11u); // xplevel.2da: a thief has level 11 at 220 000 XP, 12 at 440 000
		EXPECT_FALSE(CheckPeerCommand(*game, LevelUpCommand(id, good), &reason));
		hashes[replica] = server.StateHash();
	}
	EXPECT_EQ(hashes[0], hashes[1]);
}

// --- Baldur's Gate (BG1) in the fork ---------------------------------------------------------------
// GEMRB_TEST_BG1: a BG:EE folder (GameType bgee: the game is BG1 itself), or an EET install (a BG2:EE
// folder with the EET mod: the campaign BG1 of its campaign.2da). Run on their own:
// --gtest_filter='Bg1RealData*' (fork/BG1-EET.md).

class Bg1RealDataTest : public SessionRealDataTest {
public:
	static bool& Eet()
	{
		static bool eet = false;
		return eet;
	}

	static void SetUpTestSuite()
	{
		const char* game = std::getenv("GEMRB_TEST_BG1");
		Eet() = game && *game && FileExists(PathJoin(path_t(game), "EET", "EET.tp2"));
		StartEngine(game, Eet() ? "bg2ee" : "bgee", "Bg1RealData");
	}

	void SetUp() override
	{
		if (!Engine()) {
			GTEST_SKIP() << "set GEMRB_TEST_BG1 to a BG:EE folder or an EET install and run these tests on their own "
					"(--gtest_filter='Bg1RealData*')";
		}
	}

	static Command NewBg1Game()
	{
		Command cmd(CommandVerb::NewGame);
		cmd.ints[0] = 2; // Baldur's Gate
		return cmd;
	}

	static ResRef Candlekeep()
	{
		return ResRef(Eet() ? "BG2600" : "AR2600"); // EET renames BG1's areas
	}

	/** A two-seat new game of the campaign (NewGame's number), started; the server's game. options: the host's 5e
	 * game options chosen in the lobby (NewGame's text, NAME=VALUE;...). */
	static Game* StartCampaign(Server& server, int number, Valhalla::SessionCampaign expected, const ResRef& row, const char* second = "FIGHTER",
				   const char* name = "Gorion's Ward", const char* options = "")
	{
		StartLobby(server, 2);
		Command cmd(CommandVerb::NewGame);
		cmd.ints[0] = number;
		cmd.text = options;
		EXPECT_EQ(Send(server, 0, { cmd }).accepted, 1u);
		server.SimTick();
		EXPECT_EQ(server.Phase(), SessionPhase::CharGen);
		EXPECT_EQ(server.Campaign(), expected);
		EXPECT_EQ(core->SelectedCampaign(), row);
		const SessionCharGen::Roll roll0 = RollFor(server, 0, "HUMAN", "MAGE");
		EXPECT_EQ(Send(server, 0, { Character(Describe("HUMAN", "MAGE", 0x22, roll0, false, name)) }).accepted, 1u);
		server.SimTick();
		const SessionCharGen::Roll roll1 = RollFor(server, 1, "DWARF", second);
		EXPECT_EQ(Send(server, 1, { Character(Describe("DWARF", second, 0x12, roll1, false, "Kagain's Cousin")) }).accepted, 1u);
		server.SimTick();
		EXPECT_EQ(Send(server, 0, { Command(CommandVerb::StartGame) }).accepted, 1u);
		server.SimTick();
		EXPECT_EQ(server.Phase(), SessionPhase::Playing);
		Game* game = server.GetGame();
		if (!game || !game->GetCurrentArea()) return nullptr;
		EXPECT_EQ(game->CurrentCampaign, row);
		EXPECT_EQ(server.SavesDone(), 1u);
		return game;
	}

	/** Ticks the game as its players would: the host closes each text screen (the chapter texts). */
	static void Run(Server& server, int ticks)
	{
		for (int i = 0; i < ticks; ++i) {
			const uint32_t screen = server.GetGame()->OpenTextScreen();
			if (screen) {
				Command close(CommandVerb::DismissTextScreen);
				close.ints[0] = int32_t(screen);
				EXPECT_EQ(Send(server, 0, { close }).accepted, 1u);
			}
			server.SimTick();
		}
	}
};

TEST_F(Bg1RealDataTest, ANewGameStartsInCandlekeep)
{
	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		StartLobby(server, 2);
		ASSERT_EQ(Send(server, 0, { NewBg1Game() }).accepted, 1u);
		server.SimTick();
		ASSERT_EQ(server.Phase(), SessionPhase::CharGen);
		EXPECT_EQ(server.Campaign(), Valhalla::SessionCampaign::BaldursGate);
		if (Eet()) {
			EXPECT_EQ(core->SelectedCampaign(), ResRef("BG1"));
		}

		const SessionCharGen::Roll roll0 = RollFor(server, 0, "HUMAN", "MAGE");
		ASSERT_EQ(Send(server, 0, { Character(Describe("HUMAN", "MAGE", 0x22, roll0, false, "Gorion's Ward")) }).accepted, 1u);
		server.SimTick();
		const SessionCharGen::Roll roll1 = RollFor(server, 1, "DWARF", "FIGHTER");
		ASSERT_EQ(Send(server, 1, { Character(Describe("DWARF", "FIGHTER", 0x12, roll1, false, "Kagain's Cousin")) }).accepted, 1u);
		server.SimTick();
		ASSERT_EQ(server.GetGame()->GetPartySize(false), 2);

		ASSERT_EQ(Send(server, 0, { Command(CommandVerb::StartGame) }).accepted, 1u);
		server.SimTick();
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		Game* game = server.GetGame();
		ASSERT_NE(game->GetCurrentArea(), nullptr);
		EXPECT_EQ(game->GetCurrentArea()->GetScriptRef(), Candlekeep());
		if (Eet()) {
			EXPECT_EQ(game->CurrentCampaign, ResRef("BG1"));
		}
		EXPECT_EQ(server.SavesDone(), 1u);
		// BG1 starts at level 1 with no experience (BG2's 89000 is SoA's)
		for (unsigned int slot : { 1u, 2u }) {
			const Actor* pc = game->FindPC(slot);
			ASSERT_NE(pc, nullptr);
			EXPECT_EQ(pc->GetBase(IE_XP), 0u);
			EXPECT_EQ(pc->GetBase(IE_LEVEL), 1u);
			EXPECT_EQ(pc->GetCurrentArea(), game->GetCurrentArea());
		}
		// the prologue's scripts run: a few game minutes in Candlekeep, the same every time
		for (int i = 0; i < 900; ++i) {
			server.SimTick();
		}
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		EXPECT_EQ(server.GetGame()->GetCurrentArea()->GetScriptRef(), Candlekeep());
		hashes[replica] = server.StateHash();
	}
	EXPECT_EQ(hashes[0], hashes[1]);
}

TEST_F(Bg1RealDataTest, SiegeOfDragonspearWhereTheGameHasIt)
{
	if (!Campaign::Has(ResRef("SOD"))) {
		// BG:EE without the DLC (or not merged): no such campaign
		Server server;
		StartLobby(server, 1);
		Command sod(CommandVerb::NewGame);
		sod.ints[0] = 3;
		ASSERT_EQ(Send(server, 0, { sod }).accepted, 1u);
		server.SimTick();
		EXPECT_EQ(server.Phase(), SessionPhase::Lobby);
		EXPECT_TRUE(HasEvent(server, 0, Valhalla::EventType::CommandRejected));
		return;
	}
	// BG:EE with Siege of Dragonspear merged (its campaign.2da has only SoD's row), or EET
	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		Game* game = StartCampaign(server, 3, Valhalla::SessionCampaign::SiegeOfDragonspear, ResRef("SOD"));
		ASSERT_NE(game, nullptr);
		EXPECT_EQ(game->GetCurrentArea()->GetScriptRef(), ResRef("BD0120"));
		EXPECT_EQ(game->FindPC(1)->GetBase(IE_XP), 64000u);
		Run(server, 300);
		hashes[replica] = server.StateHash();
	}
	EXPECT_EQ(hashes[0], hashes[1]);
}

TEST_F(Bg1RealDataTest, ThroneOfBhaalIsNotBaldursGate)
{
	Server server;
	StartLobby(server, 1);
	// BG:EE has no Throne of Bhaal; an EET install has, but not as the BG1 campaign
	Command tob(CommandVerb::NewGame);
	tob.ints[0] = 1;
	ASSERT_EQ(Send(server, 0, { tob }).accepted, 1u);
	server.SimTick();
	if (Eet()) {
		EXPECT_EQ(server.Campaign(), Valhalla::SessionCampaign::ThroneOfBhaal);
	} else {
		EXPECT_EQ(server.Phase(), SessionPhase::Lobby);
		EXPECT_TRUE(HasEvent(server, 0, Valhalla::EventType::CommandRejected));
	}
}

// --- The whole saga on EET (fork/BG1-EET.md) ---------------------------------------------------------
// GEMRB_TEST_EET: an EET install (BG2:EE with EET and EET_end on it). Run on their own:
// --gtest_filter='EetRealData*'. Baldur's Gate starts in Candlekeep at level 1, Siege of Dragonspear in
// Korlasz' tomb with its 64000 experience, and the campaign transitions (MoveToCampaign: BG1, which
// holds SoD, to SoA, then ToB) switch the tables, world script and world map as EET's scripts do;
// every run gives the same hashes.

class EetRealDataTest : public Bg1RealDataTest {
public:
	static void SetUpTestSuite()
	{
		const char* game = std::getenv("GEMRB_TEST_EET");
		if (!game || !*game || !FileExists(PathJoin(path_t(game), "EET", "EET.tp2"))) return;
		Eet() = true;
		StartEngine(game, "bg2ee", "EetRealData");
	}

	void SetUp() override
	{
		if (!Engine()) {
			GTEST_SKIP() << "set GEMRB_TEST_EET to an EET install and run these tests on their own "
					"(--gtest_filter='EetRealData*')";
		}
	}

	/** EET's campaign change as its scripts make it (K#TELBGT): the action, here run by the area. */
	static void MoveTo(Server& server, const char* campaign)
	{
		Map* area = server.GetGame()->GetCurrentArea();
		ASSERT_NE(area, nullptr);
		area->AddActionInFront(GenerateAction(fmt::format("MoveToCampaign(\"{}\")", campaign)));
		Run(server, 15);
	}
};

TEST_F(EetRealDataTest, BaldursGateStartsInCandlekeepAtLevelOne)
{
	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		Game* game = StartCampaign(server, 2, Valhalla::SessionCampaign::BaldursGate, ResRef("BG1"));
		ASSERT_NE(game, nullptr);
		EXPECT_EQ(game->GetCurrentArea()->GetScriptRef(), ResRef("BG2600"));
		EXPECT_EQ(core->GlobalScript, ResRef("BALDUR"));
		for (unsigned int slot : { 1u, 2u }) {
			const Actor* pc = game->FindPC(slot);
			ASSERT_NE(pc, nullptr);
			EXPECT_EQ(pc->GetBase(IE_XP), 0u);
			EXPECT_EQ(pc->GetBase(IE_LEVEL), 1u);
		}
		// the world map is EET's: BG1's areas are on it
		ASSERT_NE(core->GetWorldMap(), nullptr);
		EXPECT_NE(core->GetWorldMap()->GetArea(ResRef("BG2600")), nullptr);
		const ieDword before = game->GameTime;
		Run(server, 900);
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		EXPECT_EQ(server.GetGame()->GetCurrentArea()->GetScriptRef(), ResRef("BG2600"));
		EXPECT_GT(game->GameTime, before + 600); // the prologue's text screen closed, the game runs
		EXPECT_FALSE(game->IsPaused());
		hashes[replica] = server.StateHash();
	}
	EXPECT_EQ(hashes[0], hashes[1]);
}

TEST_F(EetRealDataTest, SiegeOfDragonspearStartsInKorlaszTomb)
{
	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		Game* game = StartCampaign(server, 3, Valhalla::SessionCampaign::SiegeOfDragonspear, ResRef("SOD"));
		ASSERT_NE(game, nullptr);
		EXPECT_EQ(game->GetCurrentArea()->GetScriptRef(), ResRef("BD0120"));
		EXPECT_EQ(core->GlobalScript, ResRef("BDBALDUR"));
		for (unsigned int slot : { 1u, 2u }) {
			const Actor* pc = game->FindPC(slot);
			ASSERT_NE(pc, nullptr);
			// SODSTRTA's START_XP; the levels come one at a time in the game (the LevelUp verb)
			EXPECT_EQ(pc->GetBase(IE_XP), 64000u);
		}
		const ieDword before = game->GameTime;
		Run(server, 900);
		EXPECT_GT(game->GameTime, before); // the opening runs (until its dialogue waits for the players)
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		hashes[replica] = server.StateHash();
	}
	EXPECT_EQ(hashes[0], hashes[1]);
}

TEST_F(EetRealDataTest, CampaignsFollowOneAnother)
{
	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		Game* game = StartCampaign(server, 2, Valhalla::SessionCampaign::BaldursGate, ResRef("BG1"));
		ASSERT_NE(game, nullptr);
		Run(server, 30);
		const uint64_t bg1 = server.StateHash();
		// EET's BG1 campaign holds Siege of Dragonspear too; its end (K#TELBGT) moves to Shadows of Amn
		MoveTo(server, "SoA");
		EXPECT_EQ(game->CurrentCampaign, ResRef("SOA"));
		EXPECT_EQ(core->SelectedCampaign(), ResRef("SOA"));
		EXPECT_EQ(core->GlobalScript, ResRef("BALDUR"));
		EXPECT_EQ(core->WorldMapName[0], ResRef("WORLDMAP"));
		// SoA's tables are the defaults again (BG1's BGSTARTA no more)
		AutoTable start = gamedata->LoadTable("startare");
		ASSERT_TRUE(start);
		EXPECT_EQ(start->QueryField("START_AREA", "VALUE"), "AR0602");
		EXPECT_NE(server.StateHash(), bg1); // the campaign is game state
		// SoA ends in Throne of Bhaal (EET's MoveToCampaign("ToB") for MoveToExpansion())
		MoveTo(server, "ToB");
		EXPECT_EQ(game->CurrentCampaign, ResRef("TOB"));
		EXPECT_EQ(core->GlobalScript, ResRef("BALDUR25"));
		EXPECT_GE(game->Expansion, 5u);
		Run(server, 60);
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		hashes[replica] = server.StateHash();
	}
	EXPECT_EQ(hashes[0], hashes[1]);
}
// --- The whole saga under the 5e mod (EET + bg5e) --------------------------------------------------------
// GEMRB_TEST_EET5E: an EET install with the bg5e mod's GemRB target installed, generated from EET's own files
// (gamedata/ml/reinstall-eet.sh). Run on their own: --gtest_filter='Eet5eRealData*'. A Baldur's Gate game starts in
// Candlekeep at level 1 with 5e hit points and saves; BG1's and SoD's creatures, items and spells carry the mod's
// numbers (monsters-5e.csv, the patches of generated/); the mod's global blocks run in every campaign's world
// script (BALDUR, BDBALDUR, BALDUR25) and the campaign transitions still work.

class Eet5eRealDataTest : public EetRealDataTest {
public:
	static void SetUpTestSuite()
	{
		const char* game = std::getenv("GEMRB_TEST_EET5E");
		if (!game || !*game || !FileExists(PathJoin(path_t(game), "EET", "EET.tp2")) ||
		    !FileExists(PathJoin(path_t(game), "override", "5erules.2da"))) {
			return;
		}
		Eet() = true;
		StartEngine(game, "bg2ee", "Eet5eRealData");
	}

	void SetUp() override
	{
		if (!Engine()) {
			GTEST_SKIP() << "set GEMRB_TEST_EET5E to an EET install with the bg5e mod (GemRB target) and run these tests "
					"on their own (--gtest_filter='Eet5eRealData*')";
		}
	}

	/** A creature file as the game loads it (override first): HP, engine AC, THAC0, saves death/wands/poly/breath/spell. */
	using Numbers = std::array<int, 8>;

	static Numbers Creature(const char* resref)
	{
		Numbers n {};
		Actor* actor = gamedata->GetCreature(ResRef(resref));
		EXPECT_NE(actor, nullptr) << resref;
		if (!actor) return n;
		n = { { int(actor->GetBase(IE_MAXHITPOINTS)), int(actor->GetBase(IE_ARMORCLASS)), int(actor->GetBase(IE_TOHIT)),
			int(actor->GetBase(IE_SAVEVSDEATH)), int(actor->GetBase(IE_SAVEVSWANDS)), int(actor->GetBase(IE_SAVEVSPOLY)),
			int(actor->GetBase(IE_SAVEVSBREATH)), int(actor->GetBase(IE_SAVEVSSPELL)) } };
		delete actor;
		return n;
	}

	/** The global script's short rest block ran (shortrest.baf, component 20). */
	static void ExpectModBlocksRan(Game* game)
	{
		EXPECT_EQ(game->GetGlobal("B5SRGIV", 0), 1u);
		const Actor* protagonist = game->FindPC(1);
		ASSERT_NE(protagonist, nullptr);
		EXPECT_TRUE(protagonist->spellbook.KnowSpell(ResRef("B5SREST")));
	}
};

TEST_F(Eet5eRealDataTest, BaldursGateStartsAtLevelOneUnderThe5eRules)
{
	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		Game* game = StartCampaign(server, 2, Valhalla::SessionCampaign::BaldursGate, ResRef("BG1"));
		ASSERT_NE(game, nullptr);
		EXPECT_EQ(game->GetCurrentArea()->GetScriptRef(), ResRef("BG2600"));
		EXPECT_EQ(core->GlobalScript, ResRef("BALDUR"));
		// component 5's switches
		const FifthEditionRules& rules = FifthEditionRules::Active();
		EXPECT_TRUE(rules.saves);
		EXPECT_EQ(rules.characterLevelCap, 20);
		// the human mage and the dwarf fighter: level 1, the 5e hit die's maximum plus the CON modifier
		const int dice[2] = { 6, 10 };
		for (unsigned int slot : { 1u, 2u }) {
			const Actor* pc = game->FindPC(slot);
			ASSERT_NE(pc, nullptr);
			EXPECT_EQ(pc->GetBase(IE_XP), 0u);
			EXPECT_EQ(pc->GetBase(IE_LEVEL), 1u);
			const int con = FifthEditionRules::AbilityModifier(int(pc->GetBase(IE_CON)));
			// the creature keeps the die (HPWIZ/HPWAR's 6d1, 10d1); the engine adds the CON bonus (HPCONBON: the modifier)
			EXPECT_EQ(int(pc->GetBase(IE_MAXHITPOINTS)), dice[slot - 1]) << "slot " << slot;
			EXPECT_EQ(int(pc->GetStat(IE_MAXHITPOINTS)), std::max(1, dice[slot - 1] + con)) << "slot " << slot;
			// 5e saves: the ability modifier, plus the proficiency bonus (+2) where the class has it (5eclass.2da)
			const int wisdom = FifthEditionRules::AbilityModifier(int(pc->GetStat(IE_WIS)));
			const int constitution = FifthEditionRules::AbilityModifier(int(pc->GetStat(IE_CON)));
			EXPECT_EQ(rules.SaveModifier(*pc, 0), wisdom + (slot == 1 ? 2 : 0)) << "slot " << slot << ": spell (WIS)";
			EXPECT_EQ(rules.SaveModifier(*pc, 2), constitution + (slot == 2 ? 2 : 0)) << "slot " << slot << ": death (CON)";
		}
		// THAC0 from the proficiency bonus (THAC0.2DA): 20 - 2 at level 1, whatever the class
		EXPECT_EQ(int(game->FindPC(1)->GetBase(IE_TOHIT)), 18);
		EXPECT_EQ(int(game->FindPC(2)->GetBase(IE_TOHIT)), 18);
		Run(server, 900);
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		EXPECT_EQ(server.GetGame()->GetCurrentArea()->GetScriptRef(), ResRef("BG2600"));
		ExpectModBlocksRan(game);
		hashes[replica] = server.StateHash();
	}
	EXPECT_EQ(hashes[0], hashes[1]);
}

// FREE_PREPARATION (rules-spec 6.3): a new wizard knows the spells it chose and a new cleric its whole class list
// (each once), and both start with a hotlist as long as their slots, so they cast at once
TEST_F(Eet5eRealDataTest, NewPreparedCastersStartWithAHotlist)
{
	Server server;
	Game* game = StartCampaign(server, 2, Valhalla::SessionCampaign::BaldursGate, ResRef("BG1"), "CLERIC");
	ASSERT_NE(game, nullptr);
	const auto check = [](Actor* pc, int type, const char* who) -> size_t {
		Spellbook& book = pc->spellbook;
		std::set<ResRef> known;
		EXPECT_TRUE(book.FreePrepared(type)) << who;
		const CRESpellMemorization* sm = book.GetSpellMemorization(type, 0);
		EXPECT_NE(sm, nullptr) << who;
		if (!sm) return known.size();
		for (const auto& ks : sm->knownSpells) {
			EXPECT_TRUE(known.insert(ks->SpellResRef).second) << who << " knows " << ks->SpellResRef.c_str() << " twice";
		}
		EXPECT_GT(book.SlotTotal(type, 0), 0) << who;
		EXPECT_EQ(int(sm->memorizedSpells.size()), book.SlotTotal(type, 0)) << who << ": a full hotlist";
		EXPECT_EQ(book.ReadyCharges(type, 0), book.SlotTotal(type, 0)) << who;
		for (const auto& ms : sm->memorizedSpells) {
			EXPECT_TRUE(known.count(ms->SpellResRef)) << who;
			EXPECT_FALSE(FifthEditionRules::Active().SpellRemoved(ms->SpellResRef)) << who;
		}
		return known.size();
	};
	Actor* mage = game->FindPC(1);
	Actor* cleric = game->FindPC(2);
	ASSERT_NE(mage, nullptr);
	ASSERT_NE(cleric, nullptr);
	// spl5ewiz.2da: six spells at level 1 (session chargen adds the specialist's bonus pick even for kit 0)
	EXPECT_GE(check(mage, IE_SPELL_TYPE_WIZARD, "the wizard"), 6u);
	const size_t listed = check(cleric, IE_SPELL_TYPE_PRIEST, "the cleric");
	size_t kept = 0;
	for (const ResRef& spell : SessionRules::PriestSpells(SessionRules::ClassFlag("MXSPLPRS"), long(cleric->GetStat(IE_ALIGNMENT)), 1)) {
		if (FifthEditionRules::Active().SpellRemoved(spell)) continue;
		EXPECT_TRUE(cleric->spellbook.KnowSpell(spell, IE_SPELL_TYPE_PRIEST, 0)) << spell.c_str();
		++kept;
	}
	EXPECT_GE(listed, kept);
	Run(server, 30);
	EXPECT_EQ(check(cleric, IE_SPELL_TYPE_PRIEST, "the cleric, played on"), listed);
}

TEST_F(Eet5eRealDataTest, BaldursGateAndSiegeOfDragonspearContentIs5e)
{
	// monsters (component 80; the numbers are monsters-5e.csv's): BG1's gnoll (CR 1/4) and Tazok (CR 11), SoD's
	// Korlasz (CR 6) and Caelar Argent (CR 13); HP, engine AC, THAC0, saves death/wands/poly/breath/spell. The files'
	// HP leave out the CON bonus the engine adds to a player class (rules-spec 3.4): Tazok's 206 are 134 + 18 × 4,
	// Korlasz's 46 are 22 + 8 × 3, Caelar's 182 are 137 + 15 × 3 (MonstersShowTheirConvertedHitPoints plays them)
	EXPECT_EQ(Creature("GNOLL"), (Numbers { { 15, 5, 16, 13, 15, 13, 15, 15 } }));
	EXPECT_EQ(Creature("TAZOK"), (Numbers { { 134, 5, 17, 6, 15, 5, 10, 15 } }));
	EXPECT_EQ(Creature("BDKORLAS"), (Numbers { { 22, 7, 14, 11, 8, 14, 11, 11 } }));
	EXPECT_EQ(Creature("BDCAELAR"), (Numbers { { 137, 4, 16, 6, 10, 5, 11, 13 } }));
	// a BG1 companion (component 30), not a monster: Khalid at level 1, d10 in the file (the engine adds CON 17's
	// +3: 13 in the game), THAC0 18, the flat saves
	const Numbers khalid = Creature("KHALID");
	EXPECT_EQ(khalid[0], 10);
	EXPECT_EQ(khalid[2], 18);
	EXPECT_EQ(khalid[7], 14);
	// items (component 40): SoD's two-handed sword deals a greatsword's 2d6, SoD's leather armour has no 2e
	// modifier against piercing
	const Item* sword = gamedata->GetItem(ResRef("BDSW2H02"), true);
	ASSERT_NE(sword, nullptr);
	const ITMExtHeader* melee = sword->GetWeaponHeader(false);
	ASSERT_NE(melee, nullptr);
	EXPECT_EQ(int(melee->DiceThrown), 2);
	EXPECT_EQ(int(melee->DiceSides), 6);
	gamedata->FreeItem(sword, ResRef("BDSW2H02"), false);
	// spells (component 100): Fireball, which BG1's and SoD's casters cast too, is 8d6 at every caster level,
	// a DEX (breath) save for half
	const Spell* fireball = gamedata->GetSpell(ResRef("SPWI304"), true);
	ASSERT_NE(fireball, nullptr);
	int damage = 0;
	for (const SPLExtHeader& header : fireball->ext_headers) {
		for (const Effect& fx : header.features) {
			if (fx.Opcode != 12) continue; // damage
			EXPECT_EQ(fx.DiceThrown, 8);
			EXPECT_EQ(fx.DiceSides, 6);
			EXPECT_EQ(fx.SavingThrowType & 0x1F, 2u);
			++damage;
		}
	}
	EXPECT_EQ(damage, int(fireball->ext_headers.size()));
	gamedata->FreeSpell(fireball, ResRef("SPWI304"), false);
	// the 5e levels and the removed protections (5espells.2da LEVEL, REMOVED): Hold Person is 2nd level, Spell Turning
	// and Breach are gone from the lists (BG1's and SoD's casters still cast them)
	const FifthEditionRules& rules = FifthEditionRules::Active();
	const Spell* hold = gamedata->GetSpell(ResRef("SPWI306"), true);
	ASSERT_NE(hold, nullptr);
	EXPECT_EQ(int(hold->SpellLevel), 2);
	gamedata->FreeSpell(hold, ResRef("SPWI306"), false);
	EXPECT_FALSE(rules.ListedAtNameLevel(ResRef("SPWI306")));
	EXPECT_TRUE(rules.SpellRemoved(ResRef("SPWI701")));
	EXPECT_TRUE(rules.SpellRemoved(ResRef("SPWI513")));
	EXPECT_FALSE(rules.SpellRemoved(ResRef("SPWI304")));
	// the tables keep EET's own rows (HPCLASS's FERALAN, which BG2:EE lacks) besides the mod's changes
	AutoTable hpclass = gamedata->LoadTable("hpclass");
	ASSERT_TRUE(hpclass);
	EXPECT_EQ(hpclass->QueryField("FERALAN", "TABLE"), "HPWAR");
	EXPECT_EQ(hpclass->QueryField("DWARVEN_DEFENDER", "TABLE"), "HPWAR");
}

// the 2014 wizard schools (component 90): their tables, the innate copies of the game's spells, the 32 stones
TEST_F(Eet5eRealDataTest, TheTwentyFourteenSchoolsInstallOnEet)
{
	AutoTable grants = gamedata->LoadTable("5egrant", true);
	ASSERT_TRUE(grants);
	// the BG2 specialists (Edwin; BG1's Xan) get their own school
	const std::pair<const char*, const char*> schools[] = { { "B5ASCON", "CONJURER" }, { "B5ASENC", "ENCHANTER" }, { "B5ASNEC", "NECROMANCER" }, { "B5ASTRN", "TRANSMUTER" } };
	for (const auto& school : schools) {
		bool granted = false;
		for (TableMgr::index_t row = 0; row < grants->GetRowCount(); ++row) {
			granted = granted || (grants->GetRowName(row) == school.first && grants->QueryField(row, grants->GetColumnIndex("KIT")) == school.second);
		}
		EXPECT_TRUE(granted) << school.second;
	}
	AutoTable picks = gamedata->LoadTable("5epicks", true);
	ASSERT_TRUE(picks);
	EXPECT_EQ(picks->QueryField("TSFORM", "NEEDS"), "B5ASTRN");
	EXPECT_EQ(picks->QueryField("TSBENE", "6"), "1");
	AutoTable stones = gamedata->LoadTable("5estone", true);
	ASSERT_TRUE(stones);
	EXPECT_EQ(stones->GetRowCount(), 32u);
	// Dimension Door, Polymorph Self, Raise Dead and Polymorph Other as the schools' innate abilities
	for (const char* copy : { "B5ACBTR", "B5ATSHP", "B5ATRLF", "B5ATMTR" }) {
		const Spell* spell = gamedata->GetSpell(ResRef(copy), true);
		ASSERT_NE(spell, nullptr) << copy;
		EXPECT_EQ(spell->SpellType, IE_SPL_INNATE) << copy;
		EXPECT_FALSE(spell->ext_headers.empty()) << copy;
		gamedata->FreeSpell(spell, ResRef(copy), false);
	}
	const Item* belt = gamedata->GetItem(ResRef("B5TSBLI"), true);
	ASSERT_NE(belt, nullptr);
	EXPECT_EQ(belt->ItemType, 3u);
	EXPECT_EQ(belt->equipping_features.size(), 1u);
	gamedata->FreeItem(belt, ResRef("B5TSBLI"), false);
}

TEST_F(Eet5eRealDataTest, SiegeOfDragonspearRunsTheModsBlocks)
{
	Server server;
	Game* game = StartCampaign(server, 3, Valhalla::SessionCampaign::SiegeOfDragonspear, ResRef("SOD"));
	ASSERT_NE(game, nullptr);
	EXPECT_EQ(game->GetCurrentArea()->GetScriptRef(), ResRef("BD0120"));
	EXPECT_EQ(core->GlobalScript, ResRef("BDBALDUR"));
	Run(server, 900);
	ASSERT_EQ(server.Phase(), SessionPhase::Playing);
	ExpectModBlocksRan(game);
}

TEST_F(Eet5eRealDataTest, CampaignsFollowOneAnotherUnderTheMod)
{
	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		Game* game = StartCampaign(server, 2, Valhalla::SessionCampaign::BaldursGate, ResRef("BG1"));
		ASSERT_NE(game, nullptr);
		Run(server, 30);
		MoveTo(server, "SoA");
		EXPECT_EQ(game->CurrentCampaign, ResRef("SOA"));
		EXPECT_EQ(core->GlobalScript, ResRef("BALDUR"));
		AutoTable start = gamedata->LoadTable("startare");
		ASSERT_TRUE(start);
		EXPECT_EQ(start->QueryField("START_AREA", "VALUE"), "AR0602");
		MoveTo(server, "ToB");
		EXPECT_EQ(game->CurrentCampaign, ResRef("TOB"));
		EXPECT_EQ(core->GlobalScript, ResRef("BALDUR25"));
		EXPECT_GE(game->Expansion, 5u);
		// ToB's world script has the mod's blocks too: the short rest block runs again once its flag is cleared
		game->locals[ieVariable("B5SRGIV")] = 0;
		Run(server, 60);
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		ExpectModBlocksRan(game);
		// the 5e rules stay on through the transitions
		EXPECT_TRUE(FifthEditionRules::Active().saves);
		hashes[replica] = server.StateHash();
	}
	EXPECT_EQ(hashes[0], hashes[1]);
}
// The Moonblade (component 110, docs/xan-moonblade.md) with the mod's own Xan of SoA and ToB (component 130): a created
// "Xander" begins BG1 holding the one blade; companion Xan (B5XSOA, a copy of BG1's XAN6 holding his own Moonblade)
// comes without one while a party Xan holds it; handed to someone who is not a Xan, the party keeps it (a new creation
// goes); handed to companion Xan, the bond moves to him, and when he leaves Xander takes it up; it stays through the
// move to SoA (Irenicus's dungeon takes the party's gear). His creature file is converted as companions are (its
// bond line is XanInShadowsOfAmn's). Two replicas end alike.
TEST_F(Eet5eRealDataTest, XanBeginsWithTheMoonblade)
{
	if (!gamedata->Exists("B5XSOA", IE_CRE_CLASS_ID, true)) {
		GTEST_SKIP() << "the mod's component 130 (Xan in SoA and ToB) is not installed";
	}
	// Xan's creature files: 5e companions (component 30): BG1's at level 2 and the SoA Xan (BG1's XAN6) at 6 (his XP
	// rises when he joins), THAC0 from the proficiency bonus, the flat saves; the files' HP are the d6's (the engine
	// takes CON 7's -2 a level off: 14 in play; CompanionsHaveTheir5eHitPoints plays them)
	const Numbers bg1 = Creature("XAN_");
	EXPECT_EQ(bg1[2], 18);
	EXPECT_EQ(bg1[7], 14);
	const Numbers soa = Creature("B5XSOA");
	EXPECT_EQ(soa[0], 26);
	EXPECT_EQ(soa[2], 17);
	EXPECT_EQ(soa[7], 14);

	const ResRef blade("SW1H13");
	auto genuine = [&blade](const Actor* actor) {
		int count = 0;
		for (int i = 0; actor && i < actor->inventory.GetSlotCount(); ++i) {
			const CREItem* item = actor->inventory.GetSlotItem(unsigned(i));
			if (item && item->ItemResRef == blade && Unique5e::IsGenuine(*item)) ++count;
		}
		return count;
	};
	auto copies = [](const Actor* actor, const ResRef& resref) { return actor ? actor->inventory.CountItems(resref, false) : 0; };

	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		Game* game = StartCampaign(server, 2, Valhalla::SessionCampaign::BaldursGate, ResRef("BG1"), "FIGHTER", "Xander");
		ASSERT_NE(game, nullptr);
		const auto* row = FifthEditionRules::Active().GetUnique(blade);
		ASSERT_NE(row, nullptr) << "5eunique.2da (component 110)";
		Run(server, 30);
		Actor* xander = game->FindPC(1);
		Actor* cousin = game->FindPC(2);
		ASSERT_NE(xander, nullptr);
		ASSERT_NE(cousin, nullptr);
		EXPECT_EQ(genuine(xander), 1) << "a created Xan begins holding it";
		EXPECT_EQ(copies(cousin, blade), 0);
		EXPECT_EQ(Unique5e::Generation(*game, *row), 1);
		// only its wielders may use it; its bonus is the wielder's (+1 at level 1: the item itself is +0 now)
		EXPECT_FALSE(Unique5e::WieldRefused(*xander, blade));
		EXPECT_TRUE(Unique5e::WieldRefused(*cousin, blade));
		EXPECT_EQ(row->TierAt(int(xander->GetXPLevel(true))), 1);
		// the rune of level 1
		EXPECT_TRUE(xander->spellbook.KnowSpell(ResRef("B5MBLITE"), IE_SPELL_TYPE_INNATE));

		// companion Xan comes with his own: it goes, a party Xan holds the one (his SoA scripts and dialogue left
		// out: he is only the blade's here)
		Map* map = game->GetCurrentArea();
		ASSERT_NE(map, nullptr);
		Actor* xan = gamedata->GetCreature(ResRef("B5XSOA"));
		ASSERT_NE(xan, nullptr);
		for (int i = 0; i < MAX_SCRIPTS; ++i) {
			xan->SetScript(ResRef(), i);
		}
		xan->SetDialog(ResRef());
		map->AddActor(xan, true);
		xan->SetPosition(xander->Pos + Point(30, 0), true);
		ASSERT_EQ(copies(xan, blade), 1);
		Run(server, 2);
		EXPECT_EQ(copies(xan, blade), 0) << "companion Xan joins without one";
		EXPECT_EQ(genuine(xander), 1);
		EXPECT_EQ(Unique5e::Generation(*game, *row), 1);

		// handed to someone who is not a Xan, the party still carries it (a Xan is in the party): a new copy on
		// companion Xan (a script, a cheat) goes
		auto hand = [&blade](Actor* from, Actor* to) {
			for (int i = 0; i < from->inventory.GetSlotCount(); ++i) {
				const CREItem* item = from->inventory.GetSlotItem(unsigned(i));
				if (!item || item->ItemResRef != blade) continue;
				CREItem* moved = from->inventory.RemoveItem(unsigned(i));
				return moved && to->inventory.AddSlotItem(moved, SLOT_ONLYINVENTORY) == ASI_SUCCESS;
			}
			return false;
		};
		ASSERT_TRUE(hand(xander, cousin));
		ASSERT_EQ(genuine(cousin), 1);
		auto* created = new CREItem();
		ASSERT_TRUE(CreateItemCore(created, blade, 0, 0, 0));
		ASSERT_EQ(xan->inventory.AddSlotItem(created, SLOT_ONLYINVENTORY), ASI_SUCCESS);
		Run(server, 2);
		EXPECT_EQ(genuine(cousin), 1) << "kept";
		EXPECT_EQ(copies(xan, blade), 0);
		EXPECT_EQ(Unique5e::Generation(*game, *row), 1);
		// companion Xan joins and is handed it (the bond moves to him); he leaves: Xander takes up the bond
		ASSERT_GE(game->JoinParty(xan, JP_JOIN), 0);
		ASSERT_TRUE(hand(cousin, xan));
		Run(server, 2);
		EXPECT_EQ(genuine(xan), 1);
		EXPECT_TRUE(xan->spellbook.KnowSpell(ResRef("B5MBLITE"), IE_SPELL_TYPE_INNATE)) << "a wielder in the party: the runes";
		ASSERT_GE(game->LeaveParty(xan), 0);
		Run(server, 2);
		EXPECT_EQ(genuine(xan), 0);
		EXPECT_EQ(genuine(xander), 1) << "another wielder in the party takes it up";
		EXPECT_EQ(Unique5e::Generation(*game, *row), 1);
		// he is removed from the game: nothing of the blade's goes with him
		map->RemoveActor(xan);
		const int npc = game->InStore(xan);
		if (npc >= 0) game->DelNPC(unsigned(npc), true);

		// to SoA: it stays with its holder (Irenicus's dungeon takes the party's gear)
		MoveTo(server, "SoA");
		EXPECT_EQ(game->CurrentCampaign, ResRef("SOA"));
		Run(server, 300);
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		EXPECT_EQ(genuine(game->FindPC(1)), 1) << "through the move to SoA";
		EXPECT_EQ(Unique5e::Generation(*game, *row), 1);
		hashes[replica] = server.StateHash();
	}
	EXPECT_EQ(hashes[0], hashes[1]);
}

// Xan in Siege of Dragonspear (the mod's component 120, its docs/xan-sod-script.md): his files and SoD's are whole (each
// state's text is there, every transition to another dialogue lands on a state it has; the interjections hang on
// Caelar's parley, Belhifet's welcome and Skie's death; the companions' banter files exist and open on Xan's); he waits
// in the Coast Way Crossing's Flaming Fist camp from the party's arrival (bd_plot 100); the meeting has him join; the
// camp talks start one at a time (the next waits for its clock); back from Avernus (bd_plot 586) he says goodbye and
// leaves. The Moonblade's bond: without a Xan in the party his own copy is the one blade, it joins and leaves with him;
// with a protagonist named Xander, Xander holds it all along and he joins and leaves without it.
TEST_F(Eet5eRealDataTest, XanInSiegeOfDragonspear)
{
	if (!gamedata->Exists("B5XSOD", IE_CRE_CLASS_ID, true)) {
		GTEST_SKIP() << "the mod's component 120 (Xan in SoD) is not installed (reinstall-eet.sh)";
	}
	auto load = [](const char* name) {
		PluginHolder<DialogMgr> dm = GetImporter<DialogMgr>(IE_DLG_CLASS_ID);
		DataStream* stream = gamedata->GetResourceStream(ResRef(name), IE_DLG_CLASS_ID);
		Holder<Dialog> dlg = stream && dm->Open(stream) ? dm->GetDialog() : nullptr;
		if (dlg) dlg->resRef = ResRef(name);
		return dlg;
	};
	// the files (checked once a game runs: some lines name <CHARNAME>, which needs the party)
	auto checkFiles = [&load]() {
		// his dialogue and the files it adds to: every state says something, every external transition lands
		for (const char* name : { "B5XSOD", "B5XSODP", "B5XSODJ", "B5XSODB", "BDCORWIB", "BDGLINTB", "BDVOGHIB", "BDMKHIIB", "BDBAELOB", "BDCAELAR", "BDBELHIF", "BDBENCE" }) {
			Holder<Dialog> dlg = load(name);
			ASSERT_TRUE(dlg) << name;
			for (const auto& state : dlg->initialStates) {
				EXPECT_FALSE(core->GetString(state->StrRef).empty()) << name;
				for (const auto& tr : state->transitions) {
					if (tr->Flags & IE_DLG_TR_FINAL) continue;
					const ResRef target = tr->Dialog.IsEmpty() ? dlg->resRef : tr->Dialog;
					Holder<Dialog> other = target == dlg->resRef ? dlg : load(target.c_str());
					ASSERT_TRUE(other) << name << " -> " << target.c_str();
					EXPECT_LT(tr->stateIndex, other->initialStates.size()) << name << " -> " << target.c_str();
				}
			}
		}
		// the interjections: Caelar's last words at the Coast Way (34), Belhifet's welcome (0 or 1), Bence at Skie (6)
		auto leadsToXan = [&load](const char* name, unsigned int state) {
			Holder<Dialog> dlg = load(name);
			if (!dlg || state >= dlg->initialStates.size()) return false;
			for (const auto& tr : dlg->initialStates[state]->transitions) {
				if (tr->Dialog == ResRef("B5XSODJ")) return true;
			}
			return false;
		};
		EXPECT_TRUE(leadsToXan("BDCAELAR", 34));
		EXPECT_TRUE(leadsToXan("BDBELHIF", 0));
		EXPECT_TRUE(leadsToXan("BDBELHIF", 1));
		EXPECT_TRUE(leadsToXan("BDBENCE", 6));
		// the banters: Xan's file opens one (Corwin), each companion's opens one
		for (const char* name : { "B5XSODB", "BDGLINTB", "BDVOGHIB", "BDMKHIIB", "BDBAELOB" }) {
			Holder<Dialog> dlg = load(name);
			ASSERT_TRUE(dlg);
			// the states with a trigger, in the order the engine tries them (DLGImporter leaves the rest of Order
			// at 0, and gives a state without a trigger the file's first trigger, so count distinct entries)
			const std::set<unsigned int> opens(dlg->Order.begin(), dlg->Order.end());
			EXPECT_EQ(opens.size(), 1u) << name;
		}
		// his rows: the join and post dialogues, the banter file, in SoD's own tables (EET's campaign.2da gives
		// the SOD campaign BDDIALOG and BDBANTER for pdialog and interdia)
		EXPECT_EQ(gamedata->TableAliases().at(ResRef("pdialog")), ResRef("BDDIALOG"));
		EXPECT_EQ(gamedata->TableAliases().at(ResRef("interdia")), ResRef("BDBANTER"));
		AutoTable pdialog = gamedata->LoadTable("pdialog", true);
		ASSERT_TRUE(pdialog);
		EXPECT_EQ(pdialog->QueryField("B5XANSOD", "POST_DIALOG_FILE"), "B5XSODP");
		EXPECT_EQ(pdialog->QueryField("B5XANSOD", "JOIN_DIALOG_FILE"), "B5XSODJ");
		AutoTable interdia = gamedata->LoadTable("interdia", true);
		ASSERT_TRUE(interdia);
		EXPECT_EQ(interdia->QueryField("B5XANSOD", "FILE"), "B5XSODB");
	};
	const ResRef blade("SW1H13");

	auto genuine = [&blade](const Actor* actor) {
		int count = 0;
		for (int i = 0; actor && i < actor->inventory.GetSlotCount(); ++i) {
			const CREItem* item = actor->inventory.GetSlotItem(unsigned(i));
			if (item && item->ItemResRef == blade && Unique5e::IsGenuine(*item)) ++count;
		}
		return count;
	};
	auto set = [](Game* game, const char* name, ieDword value) { game->locals[ieVariable(name)] = value; };
	// plays the dialogue open on the host's seat: each state's choice is the one whose text begins with the next
	// answer (a state without one presses its button); returns the states' texts once it closes
	auto converse = [](Server& server, const std::vector<std::string>& answers, unsigned int ticks = 900) {
		std::vector<std::string> said;
		size_t next = 0;
		bool open = core->GetGameControl() && core->GetGameControl()->InDialog();
		for (unsigned int tick = 0; tick < ticks; ++tick) {
			Run(server, 1);
			for (const Valhalla::EventData& event : SeatEvents(server, 0)) {
				if (event.type == Valhalla::EventType::DialogOpen) open = true;
				if (event.type != Valhalla::EventType::DialogState) continue;
				said.push_back(event.text);
				Command choose(CommandVerb::DialogChoose);
				choose.ints[1] = int32_t(event.serial);
				bool picked = false;
				for (const auto& choice : event.choices) {
					if (next < answers.size() && choice.second.rfind(answers[next], 0) == 0) {
						choose.ints[0] = choice.first;
						++next;
						picked = true;
						break;
					}
				}
				if (!picked && event.button) {
					choose.ints[0] = event.buttonChoice;
					choose.ints[2] = 1;
					picked = true;
				}
				if (!picked) {
					ADD_FAILURE() << "nothing to answer to: " << event.text;
					return said;
				}
				EXPECT_EQ(Send(server, 0, { choose }).accepted, 1u);
			}
			if (open && !core->GetGameControl()->InDialog()) {
				// another talk that never showed a line (SoD's own scripts start some as the plot moves on, for
				// companions elsewhere): wait for his
				if (said.empty()) {
					open = false;
					continue;
				}
				EXPECT_EQ(next, answers.size()) << "answers left";
				return said;
			}
		}
		ADD_FAILURE() << "the dialogue did not end";
		return said;
	};

	for (int scenario = 0; scenario < 2; ++scenario) {
		const bool xander = scenario == 1;
		SCOPED_TRACE(xander ? "with Xander" : "without a Xan");
		Server server;
		Game* game = StartCampaign(server, 3, Valhalla::SessionCampaign::SiegeOfDragonspear, ResRef("SOD"), "FIGHTER", xander ? "Xander" : "Gorion's Ward");
		ASSERT_NE(game, nullptr);
		// (past the first 1000 ticks: until then the engine counts a new creature as fresh out of character
		// generation and adds its Constitution bonus again, Actor::RefreshEffects)
		Run(server, 1000);
		Actor* protagonist = game->FindPC(1);
		ASSERT_NE(protagonist, nullptr);
		EXPECT_EQ(genuine(protagonist), xander ? 1 : 0);
		if (scenario == 0) checkFiles();
		ASSERT_NE(FifthEditionRules::Active().GetUnique(blade), nullptr) << "5eunique.2da (component 110)";

		// the party arrives at the Coast Way Crossing, as BDCUT10.BCS brings it (chapter 8, bd_plot 100)
		// (out of the opening's talk and cutscene, which stop area scripts: BDCUT10 ends its own the same way)
		if (core->GetGameControl()->InDialog()) core->GetGameControl()->dialoghandler->EndDialog(true);
		core->SetCutSceneMode(false);
		for (unsigned int slot = 1; slot <= 2; ++slot) game->FindPC(slot)->ClearActions();
		set(game, "bd_plot", 100);
		set(game, "chapter", 8);
		set(game, "bd_npc_camp_chapter", 2);
		for (unsigned int slot = 1; slot <= 2; ++slot) {
			MoveBetweenAreasCore(game->FindPC(slot), ResRef("BD1000"), Point(970 + int(slot) * 30, 3385), -1, true);
		}
		ASSERT_NE(game->GetMap(ResRef("BD1000"), true), nullptr);
		Run(server, 60);
		Map* area = game->GetCurrentArea();
		ASSERT_NE(area, nullptr);
		ASSERT_EQ(area->GetScriptRef(), ResRef("BD1000"));
		EXPECT_EQ(game->GetGlobal("B5XanSoDSpawn", 0), 1u);
		Actor* xan = area->GetActorByScriptName(ieVariable("B5XanSoD"));
		ASSERT_NE(xan, nullptr) << "he waits in the Flaming Fist's camp";
		EXPECT_LT(Distance(xan->Pos, Point(1000, 3350)), 60u);
		EXPECT_EQ(xan->GetDialog(), ResRef("B5XSOD"));
		EXPECT_EQ(genuine(xan), xander ? 0 : 1) << "his own copy: the one blade, unless a Xan in the party holds it";
		EXPECT_EQ(genuine(protagonist), xander ? 1 : 0);

		// the meeting: he joins
		ASSERT_EQ(Send(server, 0, { Command::Action(protagonist->GetGlobalID(), "NIDSpecial1()", CommandFlag::ClearModal | CommandFlag::DialogTarget, xan->GetGlobalID()) }).accepted, 1u);
		std::vector<std::string> said = converse(server, { "Xan? What are you doing", "Watch, and report", "Then march with us" });
		ASSERT_GE(said.size(), 4u);
		EXPECT_NE(said[0].find("I had hoped the crusade would be the only disaster"), std::string::npos) << said[0];
		EXPECT_EQ(said.back().rfind("I can see the end coming from anywhere", 0), 0u) << said.back();
		Run(server, 5);
		ASSERT_TRUE(xan->InParty) << "he joined";
		EXPECT_EQ(xan->GetDialog(), ResRef("B5XSODJ"));
		EXPECT_EQ(game->GetGlobal("B5XanSoDMet", 0), 1u);
		EXPECT_EQ(game->GetGlobal("B5XanSoDTalk", 0), 1u) << "the first camp talk's clock runs";
		EXPECT_EQ(genuine(xan), xander ? 0 : 1);
		EXPECT_EQ(genuine(protagonist), xander ? 1 : 0) << "the player's Xan keeps the bond";

		// a camp talk (its clock run out): he starts it; the next waits for its own clock
		set(game, "B5XanSoDTalk", 2);
		said = converse(server, { "Like they're waiting" });
		ASSERT_GE(said.size(), 3u);
		EXPECT_NE(said[0].find("Have you noticed the way the soldiers look at you"), std::string::npos) << said[0];
		EXPECT_EQ(game->GetGlobal("B5XanSoDTalk", 0), 3u);
		Run(server, 300);
		EXPECT_EQ(game->GetGlobal("B5XanSoDTalk", 0), 3u) << "not straight into the next one";
		// the Moonblade's talk: he carries it, or it is in Xander's pack (somewhere else for him)
		set(game, "B5XanSoDTalk", 4);
		said = converse(server, { "Your moonblade?" });
		ASSERT_GE(said.size(), 2u);
		EXPECT_EQ(said[1].rfind(xander ? "It is not with me." : "It hums before a battle.", 0), 0u) << said[1];
		EXPECT_EQ(game->GetGlobal("B5XanSoDTalk", 0), 5u);

		// back from Avernus (BD4300 sets bd_plot 586): he is recalled, and leaves
		set(game, "bd_plot", 586);
		said = converse(server, { "Go, then. Thank you, Xan.", "Then we may meet again." });
		ASSERT_GE(said.size(), 4u);
		EXPECT_NE(said[0].find("A Greycloak courier found me last night."), std::string::npos) << said[0];
		EXPECT_EQ(game->GetGlobal("B5XanSoDLeave", 0), 2u);
		Run(server, 5);
		EXPECT_FALSE(xan->InParty) << "he left";
		Run(server, 600);
		EXPECT_EQ(area->GetActorByScriptName(ieVariable("B5XanSoD")), nullptr) << "and is gone (EscapeArea)";
		EXPECT_EQ(genuine(protagonist), xander ? 1 : 0) << "it went with him, or stays with Xander";
		int inParty = 0;
		for (int slot = 0; slot < game->GetPartySize(false); ++slot) inParty += genuine(game->GetPC(slot, false));
		EXPECT_EQ(inParty, xander ? 1 : 0);
	}
}

// Xan in Shadows of Amn and Throne of Bhaal (the mod's component 130, its docs/xan-soa-tob-script.md; approved by the
// user 2026-12-20 and in every EET install): his files and the game's are whole (each state's text is
// there, every transition to another dialogue lands on a state it has; the interjections hang on Irenicus, Elhan,
// Saemon, Yoshimo, Bodhi, Gromnir and Balthazar); his rows are in SoA's tables (PDIALOG, INTERDIA) and ToB's (25DIALOG,
// 25BANTER); after the abduction on Waukeen's Promenade (AR0700's CutScene01 5) he waits by the Mithrest Inn, comes to
// talk, and joins; his experience comes up to the protagonist's level; the Moonblade's talk tells of the bond (the
// user's line, word for word). Without a Xan in the party his own copy is the one blade; with a protagonist named
// Xander, Xander keeps it and he comes without one.
TEST_F(Eet5eRealDataTest, XanInShadowsOfAmn)
{
	if (!gamedata->Exists("B5XSOA", IE_CRE_CLASS_ID, true)) {
		GTEST_SKIP() << "the mod's component 130 (Xan in SoA and ToB) is not installed";
	}
	auto load = [](const char* name) {
		PluginHolder<DialogMgr> dm = GetImporter<DialogMgr>(IE_DLG_CLASS_ID);
		DataStream* stream = gamedata->GetResourceStream(ResRef(name), IE_DLG_CLASS_ID);
		Holder<Dialog> dlg = stream && dm->Open(stream) ? dm->GetDialog() : nullptr;
		if (dlg) dlg->resRef = ResRef(name);
		return dlg;
	};
	auto checkFiles = [&load]() {
		for (const char* name : { "B5XSOA", "B5XSOAP", "B5XSOAJ", "B5XSOAB", "B5XS25A", "B5XS25P", "B5XS25B", "PPIRENI1", "C6ELHAN2", "PPSAEM", "YOSHIMOX", "BODHI", "GROMNIR", "BALTH", "BJAHEIR", "BMINSC", "BEDWIN", "BSAREV25", "BIMOEN25" }) {
			Holder<Dialog> dlg = load(name);
			ASSERT_TRUE(dlg) << name;
			for (const auto& state : dlg->initialStates) {
				// (the game's own files have a few silent states: YOSHIMOX's and BODHI's)
				if (std::string(name).rfind("B5X", 0) == 0) {
					EXPECT_FALSE(core->GetString(state->StrRef).empty()) << name;
				}
				for (const auto& tr : state->transitions) {
					if (tr->Flags & IE_DLG_TR_FINAL) continue;
					const ResRef target = tr->Dialog.IsEmpty() ? dlg->resRef : tr->Dialog;
					Holder<Dialog> other = target == dlg->resRef ? dlg : load(target.c_str());
					ASSERT_TRUE(other) << name << " -> " << target.c_str();
					EXPECT_LT(tr->stateIndex, other->initialStates.size()) << name << " -> " << target.c_str();
				}
			}
		}
		// the interjections: some state of each game dialogue leads to his join file
		for (const char* name : { "PPIRENI1", "C6ELHAN2", "PPSAEM", "YOSHIMOX", "BODHI", "GROMNIR", "BALTH" }) {
			Holder<Dialog> dlg = load(name);
			ASSERT_TRUE(dlg) << name;
			int toXan = 0;
			for (const auto& state : dlg->initialStates) {
				for (const auto& tr : state->transitions) {
					if (tr->Dialog == ResRef("B5XSOAJ")) ++toXan;
				}
			}
			EXPECT_GE(toXan, 1) << name;
		}
		// the bond line, word for word, once
		Holder<Dialog> join = load("B5XSOAJ");
		ASSERT_TRUE(join);
		int bond = 0;
		for (const auto& state : join->initialStates) {
			const std::string text = MBStringFromString(core->GetString(state->StrRef));
			if (text == "And another thing I should tell you. A moonblade does not merely choose its wielder; it binds itself to them. Lose it, leave it in a dragon's hoard, let a thief carry it into the Abyss itself, and sooner or later it returns to the hand it chose. Distance means nothing to it. Neither, I suspect, does time.") ++bond;
		}
		EXPECT_EQ(bond, 1);
		// his rows, in SoA's tables (EET's campaign.2da: PDIALOG and INTERDIA, the defaults) and in ToB's
		EXPECT_EQ(gamedata->TableAliases().count(ResRef("pdialog")), 0u);
		AutoTable pdialog = gamedata->LoadTable("pdialog", true);
		ASSERT_TRUE(pdialog);
		EXPECT_EQ(pdialog->QueryField("B5XANSOD", "POST_DIALOG_FILE"), "B5XSOAP");
		EXPECT_EQ(pdialog->QueryField("B5XANSOD", "JOIN_DIALOG_FILE"), "B5XSOAJ");
		AutoTable interdia = gamedata->LoadTable("interdia", true);
		ASSERT_TRUE(interdia);
		EXPECT_EQ(interdia->QueryField("B5XANSOD", "FILE"), "B5XSOAB");
		AutoTable tobDialog = gamedata->LoadTable("25dialog", true);
		ASSERT_TRUE(tobDialog);
		EXPECT_EQ(tobDialog->QueryField("B5XANSOD", "POST_DIALOG_FILE"), "B5XS25P");
		EXPECT_EQ(tobDialog->QueryField("B5XANSOD", "JOIN_DIALOG_FILE"), "B5XSOAJ");
		AutoTable tobBanter = gamedata->LoadTable("25banter", true);
		ASSERT_TRUE(tobBanter);
		EXPECT_EQ(tobBanter->QueryField("B5XANSOD", "FILE"), "B5XS25B");
	};
	const ResRef blade("SW1H13");
	auto genuine = [&blade](const Actor* actor) {
		int count = 0;
		for (int i = 0; actor && i < actor->inventory.GetSlotCount(); ++i) {
			const CREItem* item = actor->inventory.GetSlotItem(unsigned(i));
			if (item && item->ItemResRef == blade && Unique5e::IsGenuine(*item)) ++count;
		}
		return count;
	};
	auto set = [](Game* game, const char* name, ieDword value) { game->locals[ieVariable(name)] = value; };
	// plays the dialogue that opens on the host's seat (as XanInSiegeOfDragonspear's)
	auto converse = [](Server& server, const std::vector<std::string>& answers, unsigned int ticks = 900) {
		std::vector<std::string> said;
		size_t next = 0;
		bool open = core->GetGameControl() && core->GetGameControl()->InDialog();
		for (unsigned int tick = 0; tick < ticks; ++tick) {
			Run(server, 1);
			for (const Valhalla::EventData& event : SeatEvents(server, 0)) {
				if (event.type == Valhalla::EventType::DialogOpen) open = true;
				if (event.type != Valhalla::EventType::DialogState) continue;
				said.push_back(event.text);
				Command choose(CommandVerb::DialogChoose);
				choose.ints[1] = int32_t(event.serial);
				bool picked = false;
				for (const auto& choice : event.choices) {
					if (next < answers.size() && choice.second.rfind(answers[next], 0) == 0) {
						choose.ints[0] = choice.first;
						++next;
						picked = true;
						break;
					}
				}
				if (!picked && event.button) {
					choose.ints[0] = event.buttonChoice;
					choose.ints[2] = 1;
					picked = true;
				}
				if (!picked) {
					ADD_FAILURE() << "nothing to answer to: " << event.text;
					return said;
				}
				EXPECT_EQ(Send(server, 0, { choose }).accepted, 1u);
			}
			if (open && !core->GetGameControl()->InDialog()) {
				if (said.empty()) {
					open = false;
					continue;
				}
				EXPECT_EQ(next, answers.size()) << "answers left";
				return said;
			}
		}
		ADD_FAILURE() << "the dialogue did not end";
		return said;
	};

	for (int scenario = 0; scenario < 2; ++scenario) {
		const bool xander = scenario == 1;
		SCOPED_TRACE(xander ? "with Xander" : "without a Xan");
		Server server;
		Game* game = StartCampaign(server, 2, Valhalla::SessionCampaign::BaldursGate, ResRef("BG1"), "FIGHTER", xander ? "Xander" : "Gorion's Ward");
		ASSERT_NE(game, nullptr);
		Run(server, 1000);
		MoveTo(server, "SoA");
		ASSERT_EQ(game->CurrentCampaign, ResRef("SOA"));
		if (scenario == 0) checkFiles();
		Actor* protagonist = game->FindPC(1);
		ASSERT_NE(protagonist, nullptr);
		EXPECT_EQ(genuine(protagonist), xander ? 1 : 0);
		ASSERT_NE(FifthEditionRules::Active().GetUnique(blade), nullptr) << "5eunique.2da (component 110)";

		// out of Irenicus's dungeon: the party on the Promenade after the abduction (CUT01G sets CutScene01 5),
		// with the experience of a level 9 protagonist (the 5e table)
		if (core->GetGameControl()->InDialog()) core->GetGameControl()->dialoghandler->EndDialog(true);
		core->SetCutSceneMode(false);
		for (unsigned int slot = 1; slot <= 2; ++slot) game->FindPC(slot)->ClearActions();
		protagonist->SetBase(IE_XP, 200000);
		set(game, "Chapter", 13);
		for (unsigned int slot = 1; slot <= 2; ++slot) {
			MoveBetweenAreasCore(game->FindPC(slot), ResRef("AR0700"), Point(3020 + int(slot) * 30, 800), -1, true);
		}
		Map* area = game->GetMap(ResRef("AR0700"), true);
		ASSERT_NE(area, nullptr);
		area->locals[ieVariable("CutScene01")] = 5;
		// (he waits to walk up until the checks are done: B5XanSoAMet 0 lets him)
		set(game, "B5XanSoAMet", 1);
		Run(server, 30);
		ASSERT_EQ(game->GetCurrentArea(), area);
		EXPECT_EQ(game->GetGlobal("B5XanSoASpawn", 0), 1u);
		Actor* xan = area->GetActorByScriptName(ieVariable("B5XanSoD"));
		ASSERT_NE(xan, nullptr) << "he waits by the Mithrest Inn";
		EXPECT_EQ(xan->GetDialog(), ResRef("B5XSOA"));
		EXPECT_EQ(genuine(xan), xander ? 0 : 1) << "his own copy: the one blade, unless a Xan in the party holds it";
		EXPECT_EQ(genuine(protagonist), xander ? 1 : 0);
		const ieDword xp = xan->GetBase(IE_XP);

		// (the Promenade's own townsfolk talk first, as the game has them after the abduction: closed here)
		for (int talk = 0; talk < 10 && core->GetGameControl()->InDialog(); ++talk) {
			core->GetGameControl()->dialoghandler->EndDialog(true);
			Run(server, 30);
		}
		ASSERT_FALSE(core->GetGameControl()->InDialog());
		// he comes to talk (a stranger's greeting: no SoD in this game), and joins
		set(game, "B5XanSoAMet", 0);
		std::vector<std::string> said = converse(server, { "I remember you, Xan.", "That was Imoen.", "Gladly. Welcome, Xan." });
		ASSERT_GE(said.size(), 5u);
		EXPECT_NE(said[0].find("The hero of Baldur's Gate, walking out of a hole in the ground"), std::string::npos) << said[0];
		EXPECT_EQ(said.back().rfind("Then let us go and be doomed together.", 0), 0u) << said.back();
		Run(server, 30);
		ASSERT_TRUE(xan->InParty) << "he joined";
		EXPECT_EQ(xan->GetDialog(), ResRef("B5XSOAJ"));
		EXPECT_EQ(game->GetGlobal("B5XanSoAMet", 0), 1u);
		EXPECT_EQ(game->GetGlobal("B5XanSoATalk", 0), 1u) << "the first talk's clock runs";
		EXPECT_EQ(game->GetGlobal("B5XanSoAJoinXP", 0), 1u);
		EXPECT_GE(xan->GetBase(IE_XP), std::max<ieDword>(xp, 175000u)) << "the protagonist's level (9: 175000 in the 5e table)";
		EXPECT_EQ(genuine(xan), xander ? 0 : 1);
		EXPECT_EQ(genuine(protagonist), xander ? 1 : 0) << "the player's Xan keeps the bond";

		// the Moonblade's talk: he carries it, or it is Xander's; the bond
		set(game, "B5XanSoATalk", 4);
		said = converse(server, { "Go on, Xan.", "So it can't be stolen." });
		ASSERT_GE(said.size(), 4u);
		if (xander) {
			EXPECT_TRUE(said[1].rfind("It chose you.", 0) == 0 || said[1].rfind("It is not with me just now", 0) == 0) << said[1];
		} else {
			EXPECT_EQ(said[1].rfind("It has been quiet since the Sword Coast.", 0), 0u) << said[1];
		}
		EXPECT_EQ(said[2].rfind("And another thing I should tell you. A moonblade does not merely choose its wielder", 0), 0u) << said[2];
		EXPECT_EQ(game->GetGlobal("B5XanSoATalk", 0), 5u);
		Run(server, 300);
		EXPECT_EQ(game->GetGlobal("B5XanSoATalk", 0), 5u) << "the next waits for its clock";
		int inParty = 0;
		for (int slot = 0; slot < game->GetPartySize(false); ++slot) inParty += genuine(game->GetPC(slot, false));
		EXPECT_EQ(inParty, 1) << "one blade in the party";
	}
}

// The turn-based mode (core/TurnBased5e.h, rules-spec 7a.6) in a real fight: the host chooses it in the lobby (a
// whole-run setting: switching it during the game is refused, from the host too),
// a gibberling comes, the fight goes in turns, each seat plays its own character's turns (attacks and ends them with
// EndTurn5e; the other seat's End Turn is refused), saving in the fight is refused as BG does with enemies near while
// the fight's state goes through the sidecar and back, two clients show the same turns as the server, and the fight
// ends in real time again. Two replicas end alike.
TEST_F(Eet5eRealDataTest, TurnBasedFightWithTwoSeats)
{
	uint64_t hashes[2] = {};
	for (int replica = 0; replica < 2; ++replica) {
		Server server;
		Game* game = StartCampaign(server, 2, Valhalla::SessionCampaign::BaldursGate, ResRef("BG1"), "FIGHTER", "Gorion's Ward", "TURN_BASED=1");
		ASSERT_NE(game, nullptr);
		ASSERT_TRUE(game->options5e.turnBased) << "chosen in the lobby";
		Run(server, 900);
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		// a whole-run setting: nobody switches it during the game, not even the host
		Command option(CommandVerb::SwitchTurnBased5e);
		option.ints[0] = 0;
		EXPECT_EQ(Send(server, 1, { option }).rejected, 1u) << "not a player seat's";
		EXPECT_EQ(Send(server, 0, { option }).rejected, 1u) << "nor the host's";
		Run(server, 1);
		ASSERT_TRUE(game->options5e.turnBased);
		EXPECT_FALSE(game->turnBased5e.active) << "nothing hostile in sight in Candlekeep's yard";

		// each seat commands its own character
		const Actor* first = game->FindPC(1);
		const Actor* second = game->FindPC(2);
		ASSERT_TRUE(first && second);
		EXPECT_EQ(game->SeatOf(first), 0);
		EXPECT_EQ(game->SeatOf(second), 1);
		// two gibberlings; the level 1 party gets the hit points to see the fight through (the same on every replica)
		for (unsigned int slot : { 1u, 2u }) {
			Actor* pc = game->FindPC(slot);
			pc->SetBase(IE_MAXHITPOINTS, 120);
			pc->SetBase(IE_HITPOINTS, 120);
		}
		Map* area = game->GetCurrentArea();
		for (const Point& offset : { Point(90, 30), Point(130, -20) }) {
			const Point at = first->Pos + offset;
			area->AddActionInFront(GenerateAction(fmt::format("CreateCreature(\"GIBBER\",[{}.{}],0)", at.x, at.y)));
		}

		// two clients watch through the link (fork/CLIENT.md): both must show the same fight as the server
		LinkServer host(server);
		std::vector<std::unique_ptr<LinkClient>> links;
		ClientWorld worlds[2];
		for (uint8_t seat = 0; seat < 2; ++seat) {
			auto pair = LoopbackTransport::CreatePair();
			host.AddClient(std::move(pair.first));
			links.emplace_back(new LinkClient(std::move(pair.second), seat));
		}
		host.Poll();
		for (uint8_t seat = 0; seat < 2; ++seat) {
			links[seat]->Poll(worlds[seat], 0);
			ASSERT_TRUE(links[seat]->Welcomed());
		}
		int clientsAgreed = 0; // ticks on which both clients showed the server's current turn
		const auto tickAndWatch = [&](int at) {
			server.SimTick();
			host.Publish();
			host.Poll();
			for (uint8_t seat = 0; seat < 2; ++seat) {
				links[seat]->Poll(worlds[seat], uint64_t(at) * 66);
				ASSERT_TRUE(links[seat]->Open()) << links[seat]->Error();
				worlds[seat].TakeEvents();
			}
			const Valhalla::DetailBlob* shown[2] = { worlds[0].Detail(0), worlds[1].Detail(0) };
			if (!shown[0] || !shown[1]) return;
			EXPECT_EQ(shown[0]->bytes, shown[1]->bytes) << "both clients show the same game";
			Valhalla::GameDetail detail;
			ASSERT_TRUE(Valhalla::DecodeGameDetail(shown[0]->bytes, detail));
			const TurnBasedState5e& tb = server.GetGame()->turnBased5e;
			if (detail.turnBased.active && tb.active && detail.turnBased.turnSerial == tb.turnSerial && detail.turnBased.order.size() == tb.order.size() &&
			    detail.turnBased.order[detail.turnBased.current].id == tb.Current()) {
				++clientsAgreed;
			}
		};

		std::set<ieDword> turns[2]; // the turns each seat played
		std::set<ieDword> creatureTurns;
		uint32_t ordered = 0; // the turn whose attack was ordered
		uint32_t maxRound = 0;
		bool refusedOther = false;
		bool saved = false;
		bool loaded = false;
		int tick = 0;
		for (; tick < 12000; ++tick) {
			game = server.GetGame();
			ASSERT_NE(game, nullptr);
			game = server.GetGame();
			const TurnBasedState5e& tb = game->turnBased5e;
			if (tb.active) maxRound = std::max(maxRound, tb.round);
			if (!tb.active && maxRound > 0 && loaded) break;
			// in a party member's turn: BG lets nobody save with enemies near (the session refuses it, the fight goes
			// on); the fight's own state goes through the sidecar and back unchanged with these real creatures
			if (!saved && refusedOther && TurnBased5e::Governs(*game) && (tb.flags & TurnBasedState5e::PlayerTurn)) {
				saved = true;
				Command save(CommandVerb::SaveGame);
				save.text = "turnbased";
				const size_t saves = server.SavesDone();
				ASSERT_EQ(Send(server, 0, { save }).accepted, 1u);
				const TurnBasedState5e before = tb;
				tickAndWatch(tick);
				EXPECT_EQ(server.SavesDone(), saves) << "no saving with enemies near";
				EXPECT_EQ(game->turnBased5e.turnSerial, before.turnSerial);
				EXPECT_TRUE(game->turnBased5e.active);

				const uint64_t hash = server.StateHash();
				const TurnBasedState5e atSave = game->turnBased5e;
				const path_t folder = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-eet5e-turnbased-{}", getpid()));
				DelTree(folder, false);
				ASSERT_TRUE(MakeDirectories(folder));
				ASSERT_TRUE(SimulationSave::Write(folder, *game));
				game->turnBased5e = TurnBasedState5e();
				SimulationSave::ApplyRulesState(folder, *game);
				SimulationSave::Commit(*game);
				EXPECT_EQ(game->turnBased5e, atSave) << "the order and the current turn come back";
				EXPECT_EQ(server.StateHash(), hash);
				loaded = game->turnBased5e == atSave;
				DelTree(folder, false);
				RemoveDirectory(folder);
				continue;
			}
			const Actor* actor = game->GetActorByGlobalID(tb.Current());
			if (TurnBased5e::Governs(*game) && actor && (tb.flags & TurnBasedState5e::PlayerTurn)) {
				const uint8_t seat = game->SeatOf(actor);
				ASSERT_LE(seat, 1);
				turns[seat].insert(tb.turnSerial);
				Command end(CommandVerb::EndTurn5e);
				end.actors.push_back(actor->GetGlobalID());
				end.ints[0] = int32_t(tb.turnSerial);
				if (!refusedOther) {
					// the other seat may not end this turn
					const auto result = Send(server, uint8_t(1 - seat), { end });
					tickAndWatch(tick);
					refusedOther = result.rejected == 1 || game->turnBased5e.turnSerial == uint32_t(end.ints[0]);
					EXPECT_EQ(game->turnBased5e.turnSerial, uint32_t(end.ints[0])) << "another seat's End Turn changes nothing";
					continue;
				}
				if (ordered != tb.turnSerial) {
					ordered = tb.turnSerial;
					// attack the nearest hostile (the action bar's attack: NIDSpecial3 with the target)
					const Actor* foe = nullptr;
					for (const Actor* other : actor->GetCurrentArea()->GetAllActors()) {
						if (other->GetStat(IE_EA) <= EA_EVILCUTOFF || (other->GetStat(IE_STATE_ID) & STATE_DEAD)) continue;
						if (!foe || SquaredDistance(other->Pos, actor->Pos) < SquaredDistance(foe->Pos, actor->Pos)) foe = other;
					}
					if (foe) {
						EXPECT_EQ(Send(server, seat, { Command::Action(actor->GetGlobalID(), "NIDSpecial3()", 0, foe->GetGlobalID()) }).accepted, 1u);
					}
				} else if ((tb.flags & (TurnBasedState5e::ActionUsed | TurnBasedState5e::MoveSpent)) && actor->attackcount == 0 && tb.turnTicks > 20) {
					EXPECT_EQ(Send(server, seat, { end }).accepted, 1u);
				} else if (tb.turnTicks > 400) {
					// out of reach this turn: the walk took it
					EXPECT_EQ(Send(server, seat, { end }).accepted, 1u);
				}
			} else if (TurnBased5e::Governs(*game) && actor) {
				creatureTurns.insert(tb.turnSerial);
			}
			tickAndWatch(tick);
			const uint32_t screen = server.GetGame()->OpenTextScreen();
			if (screen) {
				Command close(CommandVerb::DismissTextScreen);
				close.ints[0] = int32_t(screen);
				Send(server, 0, { close });
			}
		}
		game = server.GetGame();
		EXPECT_LT(tick, 12000) << "the fight ends";
		EXPECT_FALSE(game->turnBased5e.active) << "real time again";
		EXPECT_GE(maxRound, 2u);
		EXPECT_TRUE(refusedOther);
		EXPECT_FALSE(turns[0].empty()) << "the host played its character's turns";
		EXPECT_FALSE(turns[1].empty()) << "seat 1 played its character's turns";
		EXPECT_FALSE(creatureTurns.empty()) << "the gibberling had turns";
		EXPECT_TRUE(loaded);
		EXPECT_GT(clientsAgreed, 50) << "the clients followed the turns";
		tickAndWatch(tick + 1);
		Valhalla::GameDetail last;
		ASSERT_NE(worlds[0].Detail(0), nullptr);
		ASSERT_TRUE(Valhalla::DecodeGameDetail(worlds[0].Detail(0)->bytes, last));
		EXPECT_FALSE(last.turnBased.active) << "the clients see the fight end";
		bool gibberlingDead = true;
		for (const Actor* actor : game->GetCurrentArea()->GetAllActors()) {
			if (actor->GetStat(IE_EA) > EA_EVILCUTOFF && actor->ValidTarget(GA_NO_DEAD | GA_NO_UNSCHEDULED) && game->GetCurrentArea()->IsVisible(actor->Pos)) {
				gibberlingDead = false;
				ADD_FAILURE() << "still fighting: " << actor->GetScriptName().c_str() << " at " << actor->Pos.x << "," << actor->Pos.y;
			}
		}
		EXPECT_TRUE(gibberlingDead) << "no hostile left in sight";
		ASSERT_EQ(server.Phase(), SessionPhase::Playing);
		hashes[replica] = server.StateHash();
	}
	EXPECT_EQ(hashes[0], hashes[1]);
}

// Hit points (the mod's rules-spec 3.4, fork/5e/README.md "Hit points"): a creature file's maximum leaves out the CON
// bonus, which the engine adds for each level (5erules.2da CON_BONUS_LEVEL 20; a 5e multiclass's every class level).
// Every companion's join file on EET (BG1, SoD with the mod's Xan, SoA, ToB, the mod's SoA and ToB Xan, and the copies that join
// under other names: SoD's prologue BG1 companions, Hexxat as Clara, the tutorial's party), as the game shows it:
// in the area and in the party, at once, in the game's first 1000 ticks (where the engine once gave the bonus a
// second time: BG1's Xan, CON 7, died of it), after 1000 ticks, after a save and load in the first 1000 ticks and
// after one later; full health throughout; a CON change moves the maximum and current HP by the modifier's change
// per level (5e's retroactive rule), an item's CON too, and back.
// Their class levels (rules-spec 7.4, 2026-12-19): the fork's own rules for their XP, where class levels add up to a
// character level (an engine multiclass levels together at 75% of that level's XP; a dual-class splits it in its file's
// proportion of old to new class, 2026-12-20); no level-up due and one at the next level's XP; proficiency, THAC0 and
// spell slots of those levels. Wilson the bear is a companion (2026-12-20). A dual-class in the party has both classes
// active (no AD&D lockout under DUALCLASS_5E), each at its own level.
namespace {
	struct CompanionHp {
		const char* resref;
		int maxHp; // 5e: the class's hit dice, CON at every level (the companion's own levels, as the mod gives them)
		int items = 0; // of them from the items it wears
		std::array<int, 3> levels {}; // the level fields (IE_LEVEL, IE_LEVEL2, IE_LEVEL3; 0 for none)
		const char* slots = ""; // SpellSlotsText
	};

	// the companions' levels before 2026-12-19 split a multiclass's XP evenly ("was"), and HP followed ("before")
	// clang-format off
	const std::vector<CompanionHp> EetCompanionHitPoints {
		// BG1
		{ "AJANTI", 22, 0, { 2, 0, 0 }, "P2" }, // Paladin 2, XP 2263, CON 16
		{ "ALORA", 21, 0, { 3, 0, 0 }, "" }, // Thief 3, XP 5012, CON 12
		{ "BRANWE", 17, 0, { 2, 0, 0 }, "P3" }, // Cleric 2, XP 1545, CON 15
		{ "CORAN", 30, 0, { 2, 2, 0 }, "" }, // F/T 2/2, XP 8126, CON 12, was 3/3 (before: 43)
		{ "DYNAHE", 9, 0, { 1, 0, 0 }, "W2" }, // Mage 1, XP 452, CON 16
		{ "EDWIN", 9, 0, { 1, 0, 0 }, "W2" }, // Mage 1, XP 342, CON 16
		{ "ELDOTH", 17, 0, { 2, 0, 0 }, "W3" }, // Bard 2, XP 2526, CON 15
		{ "FALDOR", 18, 0, { 3, 0, 0 }, "P42" }, // Druid 3, XP 4097, CON 11
		{ "GARRIC", 7, 0, { 1, 0, 0 }, "W2" }, // Bard 1, XP 76, CON 9
		{ "IMOEN", 11, 0, { 1, 0, 0 }, "" }, // Thief 1, XP 9, CON 16
		{ "JAHEIR", 21, 0, { 1, 1, 0 }, "P2" }, // F/D 1/1, XP 3572, CON 17, was 2/2 (before: 38)
		{ "KAGAIN", 15, 0, { 1, 0, 0 }, "" }, // Fighter 1, XP 115, CON 20
		{ "KHALID", 13, 0, { 1, 0, 0 }, "" }, // Fighter 1, XP 42, CON 17
		{ "KIVAN", 20, 0, { 2, 0, 0 }, "P2" }, // Ranger 2, XP 2262, CON 14
		{ "MINSC", 12, 0, { 1, 0, 0 }, "P2" }, // Ranger 1, XP 258, CON 15
		{ "MONTAR", 19, 0, { 1, 1, 0 }, "" }, // F/T 1/1, XP 49, CON 15
		{ "QUAYLE", 30, 0, { 3, 3, 0 }, "P42 W42" }, // C/M 3/3, XP 55178, CON 11, was 5/5 (before: 48)
		{ "SAFANA", 8, 0, { 1, 0, 0 }, "" }, // Thief 1, XP 1281, CON 10
		{ "SHARTE", 14, 0, { 2, 0, 0 }, "" }, // Fighter 2, XP 2150, CON 9
		{ "SKIE", 24, 0, { 3, 0, 0 }, "" }, // Thief 3, XP 5098, CON 15
		{ "TIAX", 19, 0, { 1, 1, 0 }, "P2" }, // C/T 1/1, XP 3091, CON 16, was 2/2 (before: 35)
		{ "VICONI", 11, 0, { 2, 0, 0 }, "P3" }, // Cleric 2, XP 1603, CON 8
		{ "XAN_", 6, 0, { 2, 0, 0 }, "W3" }, // Mage 2, XP 2561, CON 7
		{ "XZAR_", 6, 0, { 1, 0, 0 }, "W2" }, // Mage 1, XP 58, CON 10
		{ "YESLIC", 38, 0, { 2, 2, 0 }, "P3" }, // F/C 2/2, XP 7232, CON 17
		{ "BAELOTH", 44, 0, { 6, 0, 0 }, "W433" }, // Sorcerer 6, XP 40000, CON 16
		{ "DORN", 12, 0, { 1, 0, 0 }, "P2" }, // Paladin 1, XP 656, CON 14
		{ "NEERA", 8, 0, { 1, 0, 0 }, "W2" }, // Mage 1, XP 36, CON 14
		{ "RASAAD", 10, 0, { 1, 0, 0 }, "" }, // Monk 1, XP 51, CON 14
		// SoD
		{ "BDCORAN", 43, 0, { 3, 3, 0 }, "" }, // F/T 3/3, XP 64000, CON 12 (a monster before)
		{ "BDGARRIC", 23, 0, { 5, 0, 0 }, "W432" }, // Bard 5, XP 21121, CON 9 (a monster before)
		{ "BDSKIE", 52, 0, { 7, 0, 0 }, "" }, // Thief 7, XP 64000, CON 15 (a monster before)
		{ "BDTIAX", 51, 0, { 3, 3, 0 }, "P42" }, // C/T 3/3, XP 64000, CON 16 (a monster before)
		{ "CORWIN7", 60, 0, { 7, 0, 0 }, "P43" }, // Ranger 7, XP 64000, CON 14
		{ "GLINT7", 51, 0, { 3, 3, 0 }, "P42" }, // C/T 3/3, XP 64000, CON 16, was 5/5 (before: 83)
		{ "BDMKHI7", 62, 10, { 7, 0, 0 }, "P4331" }, // Shaman 7, XP 64000, CON 15
		{ "VOGHIL7", 59, 0, { 7, 0, 0 }, "W4331" }, // Bard 7, XP 64000, CON 16
		{ "EDWIN7_", 51, 0, { 7, 0, 0 }, "W4331" }, // Mage 7, XP 64000, CON 16
		{ "JAHEIR7_", 55, 0, { 3, 3, 0 }, "P42" }, // F/D 3/3, XP 64000, CON 17, was 5/5 (before: 89)
		{ "KHALID7", 67, 0, { 7, 0, 0 }, "" }, // Fighter 7, XP 64000, CON 17
		{ "MINSC7_", 67, 0, { 7, 0, 0 }, "P43" }, // Ranger 7, XP 64000, CON 16
		{ "VICONI6_", 23, 0, { 5, 0, 0 }, "P432" }, // Cleric 5, XP 27628, CON 8
		{ "SAFANA7", 38, 0, { 7, 0, 0 }, "" }, // Thief 7, XP 64000, CON 10
		{ "BAELOT7", 51, 0, { 7, 0, 0 }, "W4331" }, // Sorcerer 7, XP 64000, CON 16
		{ "DORN7", 60, 0, { 7, 0, 0 }, "P43" }, // Paladin 7, XP 64000, CON 14
		{ "NEERA7", 44, 0, { 7, 0, 0 }, "W4331" }, // Mage 7, XP 64000, CON 14
		{ "RASAAD7", 52, 0, { 7, 0, 0 }, "" }, // Monk 7, XP 64000, CON 14
		{ "BDIMOEN", 55, 0, { 4, 3, 0 }, "W43" }, // M/T dual 4/3, XP 95000, CON 16, was 1/6 (2026-12-19), 7/7 (before: 108)
		// SoA
		{ "AERIE", 45, 0, { 6, 6, 0 }, "P433 W433" }, // C/M 6/6, XP 800000, CON 9, was 10/10 (before: 73)
		{ "ANOMEN7", 79, 0, { 3, 6, 0 }, "P433" }, // F/C dual 3/6, XP 225000, CON 16, was 7/2 (2026-12-19), 7/9 (before: 139)
		{ "CERND10", 51, 0, { 8, 0, 0 }, "P4332" }, // Druid 8, XP 161000, CON 13
		{ "EDWIN7", 58, 0, { 8, 0, 0 }, "W4332" }, // Mage 8, XP 161000, CON 16
		{ "HAER10", 35, 0, { 8, 0, 0 }, "W4332" }, // Bard 8, XP 161000, CON 9
		{ "IMOEN10", 55, 0, { 4, 3, 0 }, "W43" }, // M/T dual 4/3, XP 95000, CON 16, was 1/6 (2026-12-19), 7/7 (before: 108)
		{ "IMOEN6", 62, 0, { 5, 3, 0 }, "W432" }, // M/T dual 5/3, XP 161000, CON 16, was 2/6 (2026-12-19), 8/6 (before: 107)
		{ "IMOENDRM", 67, 0, { 8, 0, 0 }, "" }, // Thief 8, XP 161000, CON 16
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
		{ "B5XSOA", 14, 0, { 6, 0, 0 }, "W433" }, // Mage 6, XP 41549, CON 7: the mod's SoA Xan (component 130), BG1's XAN6
		{ "TTIMOEN", 55, 0, { 4, 3, 0 }, "W43" }, // M/T dual 4/3, XP 90000, CON 16, was 1/6 (2026-12-19; a monster before)
		{ "TTJAHIER", 55, 0, { 3, 3, 0 }, "P42" }, // F/D 3/3, XP 61000, CON 17 (a monster before)
		{ "TTMINSC", 52, 0, { 6, 0, 0 }, "P42" }, // Ranger 6, XP 36293, CON 15 (a monster before)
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

	// the levels, proficiency, THAC0 and spell slots of a companion's file as the game loads it
	void ExpectCompanionLevels(Actor& actor, const CompanionHp& entry)
	{
		const std::array<int, 3> levels { int(actor.GetBase(IE_LEVEL)), int(actor.GetBase(IE_LEVEL2)), int(actor.GetBase(IE_LEVEL3)) };
		const int classes = entry.levels[2] > 0 ? 3 : (entry.levels[1] > 0 ? 2 : 1);
		for (int i = 0; i < classes; ++i) {
			EXPECT_EQ(levels[size_t(i)], entry.levels[size_t(i)]) << entry.resref << ": level field " << i + 1;
		}
		const int characterLevel = std::min(20, entry.levels[0] + entry.levels[1] + entry.levels[2]);
		const FifthEditionRules& rules = FifthEditionRules::Active();
		EXPECT_EQ(rules.ProficiencyLevel(actor), characterLevel) << entry.resref;
		EXPECT_EQ(actor.ToHit.GetBase(), 20 - FifthEditionRules::ProficiencyBonus(characterLevel)) << entry.resref << ": THAC0";
		EXPECT_EQ(SpellSlotsText(actor), entry.slots) << entry.resref;
		EXPECT_EQ(LevelsSettledProblem(actor), "") << entry.resref;
	}
}

TEST_F(Eet5eRealDataTest, CompanionsHaveTheir5eHitPoints)
{
	Server server;
	Game* game = StartCampaign(server, 2, Valhalla::SessionCampaign::BaldursGate, ResRef("BG1"));
	ASSERT_NE(game, nullptr);
	ASSERT_LT(game->RealTime, 100u);
	struct Placed {
		const CompanionHp* entry;
		Point pos;
		int party = -1; // its party slot, when it joined
	};
	std::vector<Placed> placed;
	Map* area = game->GetCurrentArea();
	const Point origin = game->FindPC(1)->Pos;
	for (const CompanionHp& entry : EetCompanionHitPoints) {
		if (!gamedata->Exists(ResRef(entry.resref), IE_CRE_CLASS_ID, true)) {
			// the mod's Xan is in every EET install (its components 120 and 130)
			ADD_FAILURE() << entry.resref << " is not in the game";
			continue;
		}
		Actor* actor = gamedata->GetCreature(ResRef(entry.resref));
		ASSERT_NE(actor, nullptr) << entry.resref;
		EXPECT_EQ(Expected5eMaxHp(*actor), entry.maxHp - entry.items) << entry.resref << ": the table and the reckoning agree";
		ExpectCompanionLevels(*actor, entry);
		// inert: no scripts, no dialogue, out of the way on a grid
		for (int i = 0; i < MAX_SCRIPTS; ++i) {
			actor->SetScript(ResRef(), i);
		}
		actor->SetDialog(ResRef());
		const size_t i = placed.size();
		area->AddActor(actor, true);
		actor->SetPosition(origin + Point(int(i % 10) * 48 - 240, int(i / 10) * 40 + 80), true);
		placed.push_back({ &entry, actor->Pos });
	}
	// four of them join: BG1's Xan and the mod's SoA Xan (CON 7), SoD's Jaheira (a multiclass) and Imoen (a dual-class)
	for (Placed& p : placed) {
		const std::string name = p.entry->resref;
		if (name != "XAN_" && name != "B5XSOA" && name != "JAHEIR7_" && name != "BDIMOEN") continue;
		Actor* actor = nullptr;
		for (Actor* other : area->GetAllActors()) {
			if (other->Pos == p.pos && !other->InParty) actor = other;
		}
		ASSERT_NE(actor, nullptr) << name;
		ASSERT_GE(game->JoinParty(actor, JP_JOIN), 0) << name;
		p.party = game->InParty(actor);
	}
	ASSERT_EQ(game->GetPartySize(false), 6);

	// each one as the game shows it: its maximum (the Modified stat) and full health
	auto find = [](Game* g, const Placed& p) -> Actor* {
		if (p.party >= 0) return g->GetPC(size_t(p.party), false);
		for (Actor* actor : g->GetCurrentArea()->GetAllActors()) {
			if (actor->Pos == p.pos && !actor->InParty) return actor;
		}
		return nullptr;
	};
	auto check = [&](Game* g, const char* when) {
		for (const Placed& p : placed) {
			const Actor* actor = find(g, p);
			ASSERT_NE(actor, nullptr) << p.entry->resref << " " << when;
			EXPECT_FALSE(actor->GetBase(IE_STATE_ID) & STATE_DEAD) << p.entry->resref << " " << when;
			EXPECT_EQ(int(actor->GetStat(IE_MAXHITPOINTS)), p.entry->maxHp) << p.entry->resref << " " << when << " (file " << actor->GetBase(IE_MAXHITPOINTS)
											<< ", CON " << actor->GetStat(IE_CON) << ", features " << Features5e::ExtraHitPoints(*actor) << ")";
			// full health (an item's maximum HP heal nobody: M'Khiin comes without her shield's 10, as in the game itself)
			EXPECT_EQ(int(actor->GetBase(IE_HITPOINTS)), p.entry->maxHp - p.entry->items) << p.entry->resref << " " << when << ": full health";
		}
	};
	// saves on the host's seat and loads the save for everyone
	auto saveAndLoad = [&](const char* name) -> Game* {
		Command save(CommandVerb::SaveGame);
		save.text = name;
		EXPECT_EQ(Send(server, 0, { save }).accepted, 1u);
		std::string folder;
		for (int i = 0; i < 30 && folder.empty(); ++i) {
			Run(server, 1);
			for (const Valhalla::EventData& event : SeatEvents(server, 0)) {
				if (event.type == Valhalla::EventType::SaveReady && event.kind == uint8_t(Valhalla::SaveAction::Saved)) folder = event.text;
			}
		}
		EXPECT_FALSE(folder.empty()) << name;
		if (folder.empty()) return nullptr;
		Command load(CommandVerb::LoadGame);
		load.text = folder;
		const size_t loads = server.LoadsDone();
		EXPECT_EQ(Send(server, 0, { load }).accepted, 1u);
		server.SimTick();
		EXPECT_EQ(server.LoadsDone(), loads + 1);
		Run(server, 3);
		return server.GetGame();
	};

	Run(server, 3);
	check(game, "at once");
	ASSERT_LT(game->RealTime, 1000u);
	game = saveAndLoad("hp-early");
	ASSERT_NE(game, nullptr);
	ASSERT_LT(game->RealTime, 1000u) << "a load in the game's first 1000 ticks";
	check(game, "after a save and load in the first 1000 ticks");
	Run(server, int(1100 - game->RealTime));
	ASSERT_GE(game->RealTime, 1000u);
	check(game, "after 1000 ticks");
	// SoD's Imoen, a dual-class (thief 3, then mage 4): both classes at their own levels and active (5e, no lockout);
	// her next level-up is the mage's 5th, at X(3 + 5)
	for (const Placed& p : placed) {
		if (std::string(p.entry->resref) != "BDIMOEN") continue;
		const Actor* imoen = find(game, p);
		ASSERT_NE(imoen, nullptr);
		EXPECT_TRUE(imoen->IsDualClassed());
		EXPECT_FALSE(imoen->IsDualInactive());
		EXPECT_EQ(imoen->GetMageLevel(), 4u);
		EXPECT_EQ(imoen->GetThiefLevel(), 3u);
	}

	// a CON change: BG1's Xan (level 2) from 7 (-2) to 12 (+1): +3 per level, maximum and current HP alike (5e's
	// retroactive rule); an item's CON (opcode 10, +6 to 18: +4) adds 3 more per level, and goes again
	Actor* xan = nullptr;
	for (const Placed& p : placed) {
		if (std::string(p.entry->resref) == "XAN_") xan = find(game, p);
	}
	ASSERT_NE(xan, nullptr);
	ASSERT_EQ(xan->GetBase(IE_LEVEL), 2u);
	const int before = int(xan->GetStat(IE_MAXHITPOINTS));
	xan->SetBase(IE_CON, 12);
	Run(server, 2);
	EXPECT_EQ(int(xan->GetStat(IE_MAXHITPOINTS)), before + 6);
	EXPECT_EQ(int(xan->GetBase(IE_HITPOINTS)), before + 6);
	EXPECT_EQ(int(xan->GetStat(IE_MAXHITPOINTS)), Expected5eMaxHp(*xan));
	static EffectRef conRef = { "ConstitutionModifier", -1 };
	std::unique_ptr<Effect> item = EffectQueue::CreateEffect(conRef, 6, 0, FX_DURATION_INSTANT_WHILE_EQUIPPED); // +6, cumulative
	ASSERT_NE(item, nullptr);
	core->ApplyEffect(std::move(item), xan, xan);
	Run(server, 2);
	EXPECT_EQ(xan->GetStat(IE_CON), 18u);
	EXPECT_EQ(int(xan->GetStat(IE_MAXHITPOINTS)), before + 12);
	EXPECT_EQ(int(xan->GetBase(IE_HITPOINTS)), before + 12);
	xan->fxqueue.RemoveAllEffects(conRef);
	Run(server, 2);
	EXPECT_EQ(int(xan->GetStat(IE_MAXHITPOINTS)), before + 6);
	EXPECT_EQ(int(xan->GetBase(IE_HITPOINTS)), before + 6);
	xan->SetBase(IE_CON, 7);
	Run(server, 2);
	EXPECT_EQ(int(xan->GetStat(IE_MAXHITPOINTS)), before);
	EXPECT_EQ(int(xan->GetBase(IE_HITPOINTS)), before);

	game = saveAndLoad("hp-late");
	ASSERT_NE(game, nullptr);
	check(game, "after a save and load");
	Run(server, 30);
	check(game, "played on");
}

// Player characters (rules-spec 3.2-3.4): level 1 at the hit die's maximum, every later level its average (LEVELUP_HP
// off), the CON modifier at every level, for d6, d8, d10 and d12 (the barbarian) with a low and a high CON; at levels
// 1, 5 and 20; full health after each level; a save and load (the creature file) keeps them
TEST_F(Eet5eRealDataTest, PlayerCharactersHitPointsByLevel)
{
	Server server;
	Game* game = StartCampaign(server, 2, Valhalla::SessionCampaign::BaldursGate, ResRef("BG1"));
	ASSERT_NE(game, nullptr);
	Run(server, 3);
	// the new characters themselves (chargen): the die's maximum and their CON, at full health
	for (unsigned int slot : { 1u, 2u }) {
		const Actor* pc = game->FindPC(slot);
		ASSERT_NE(pc, nullptr);
		const int sides = slot == 1 ? 6 : 10;
		EXPECT_EQ(int(pc->GetStat(IE_MAXHITPOINTS)), Expected5eMaxHp(sides, 1, int(pc->GetStat(IE_CON)))) << "slot " << slot;
		EXPECT_EQ(pc->GetBase(IE_HITPOINTS), pc->GetStat(IE_MAXHITPOINTS)) << "slot " << slot;
	}
	Actor* pc = game->FindPC(2);
	AutoTable kitlist = gamedata->LoadTable("kitlist", true);
	ASSERT_TRUE(kitlist);
	ieDword barbarian = 0;
	for (TableMgr::index_t row = 0; row < kitlist->GetRowCount(); ++row) {
		if (kitlist->QueryField(row, kitlist->GetColumnIndex("ROWNAME")) == "BARBARIAN") {
			barbarian = ieDword(strtoul(kitlist->QueryField(row, kitlist->GetColumnIndex("KITIDS")).c_str(), nullptr, 0));
		}
	}
	ASSERT_NE(barbarian, 0u);
	struct Die {
		const char* name;
		ieDword cls;
		ieDword kit;
		int sides;
	};
	const Die dice[] = { { "mage", 1, 0x4000, 6 }, { "thief", 4, 0x4000, 8 }, { "fighter", 2, 0x4000, 10 }, { "barbarian", 2, barbarian, 12 } };
	auto writer = GetImporter<ActorMgr>(IE_CRE_CLASS_ID);
	ASSERT_NE(writer, nullptr);
	const path_t dir = PathJoin(path_t(testing::TempDir()), fmt::format("gemrb-eet5e-hp-{}", getpid()));
	ASSERT_TRUE(MakeDirectories(dir));
	for (const Die& die : dice) {
		for (int con : { 7, 18 }) {
			const std::string what = fmt::format("{} with CON {}", die.name, con);
			// a new level 1 character of the class (as chargen makes it: the die's maximum, without CON)
			pc->classLevels5e = ClassLevels5e();
			pc->SetBase(IE_MC_FLAGS, pc->GetBase(IE_MC_FLAGS) & ~MC_WAS_ANY);
			pc->SetBase(IE_CLASS, die.cls);
			pc->SetBase(IE_KIT, die.kit);
			pc->SetBase(IE_LEVEL, 1);
			pc->SetBase(IE_LEVEL2, 0);
			pc->SetBase(IE_LEVEL3, 0);
			pc->SetBase(IE_STR, 16);
			pc->SetBase(IE_DEX, 16);
			pc->SetBase(IE_INT, 16);
			pc->SetBase(IE_CON, ieDword(con));
			pc->SetBase(IE_XP, 0);
			pc->SetBase(IE_MAXHITPOINTS, ieDword(die.sides));
			Run(server, 2);
			// healed (the engine moved the current HP by the change of the CON bonus this remake made)
			pc->SetBase(IE_HITPOINTS, pc->GetStat(IE_MAXHITPOINTS));
			Run(server, 1);
			EXPECT_EQ(int(pc->GetStat(IE_MAXHITPOINTS)), Expected5eMaxHp(die.sides, 1, con)) << what << ", level 1";
			EXPECT_EQ(pc->GetBase(IE_HITPOINTS), pc->GetStat(IE_MAXHITPOINTS)) << what << ", level 1";
			pc->SetBase(IE_XP, 10000000);
			for (int level = 2; level <= 20; ++level) {
				ASSERT_EQ(pc->TakeClassLevel5e(die.cls), FifthEditionRules::ClassLevelUp::Ok) << what << ", level " << level;
				// two ticks, as between two level-ups in play (on the tick right after one, the engine's current HP
				// stat still lags the CON bonus that tick's refresh added, and a level-up then would lose it)
				Run(server, 2);
				if (level != 5 && level != 20) continue;
				EXPECT_EQ(int(pc->GetStat(IE_MAXHITPOINTS)), Expected5eMaxHp(die.sides, level, con)) << what << ", level " << level;
				EXPECT_EQ(pc->GetBase(IE_HITPOINTS), pc->GetStat(IE_MAXHITPOINTS)) << what << ", level " << level;
			}
			// the creature file (a saved game's) and back: the same HP
			const path_t file = PathJoin(dir, "B5HPPC.chr");
			{
				FileStream out;
				ASSERT_TRUE(out.Create(dir, "B5HPPC", IE_CHR_CLASS_ID));
				ASSERT_GT(writer->GetStoredFileSize(pc), 0);
				ASSERT_GE(writer->PutActor(&out, pc, true), 0);
			}
			auto reader = GetImporter<ActorMgr>(IE_CRE_CLASS_ID, FileStream::OpenFile(file));
			ASSERT_NE(reader, nullptr);
			Actor* loaded = reader->GetActor(0);
			ASSERT_NE(loaded, nullptr);
			loaded->classLevels5e = pc->classLevels5e; // the simulation sidecar's part of a save
			EXPECT_EQ(loaded->GetBase(IE_MAXHITPOINTS), pc->GetBase(IE_MAXHITPOINTS)) << what;
			EXPECT_EQ(loaded->GetBase(IE_HITPOINTS), pc->GetBase(IE_HITPOINTS)) << what << ": the CON bonus taken off and put back";
			delete loaded;
			std::remove(file.c_str());
		}
	}
	RemoveDirectory(dir);
}

// Player characters' class levels (rules-spec 7.4), as the companions' (CompanionsHaveTheir5eHitPoints): the new
// characters of character creation, and a player character made a single class, an engine multiclass, a dual-class
// and a triple class with the XP of their levels: no level-up due at it, one at the next level's XP (a multiclass's
// every class one up at 75% of that character level's XP; a dual-class's new class at X(old + new)); the caps
// (10/10, 7/7/7, character level 20) end the level-ups.
TEST_F(Eet5eRealDataTest, PlayerCharactersLevelByThe5eRules)
{
	Server server;
	Game* game = StartCampaign(server, 2, Valhalla::SessionCampaign::BaldursGate, ResRef("BG1"));
	ASSERT_NE(game, nullptr);
	Run(server, 3);
	const FifthEditionRules& rules = FifthEditionRules::Active();
	ASSERT_TRUE(rules.multiclassTogether);
	ASSERT_TRUE(rules.dualClass5e);
	ASSERT_TRUE(rules.perClassLevels);
	const std::vector<int> table = FifthEditionRules::LoadXPTable("FIGHTER");
	ASSERT_GE(table.size(), 20u);
	for (unsigned int slot : { 1u, 2u }) {
		Actor* pc = game->FindPC(slot);
		ASSERT_NE(pc, nullptr);
		EXPECT_EQ(LevelsSettledProblem(*pc), "") << "new character " << slot;
	}
	// CLASS.IDS
	constexpr ieDword fighter = 2;
	constexpr ieDword fighterMage = 7;
	constexpr ieDword fighterMageThief = 10;
	Actor* pc = game->FindPC(2);
	auto make = [&](ieDword cls, ieDword wasFlag, std::array<int, 3> levels, int xp) {
		pc->classLevels5e = ClassLevels5e();
		pc->SetBase(IE_MC_FLAGS, (pc->GetBase(IE_MC_FLAGS) & ~MC_WAS_ANY) | wasFlag);
		pc->SetBase(IE_CLASS, cls);
		pc->SetBase(IE_KIT, 0x4000);
		pc->SetBase(IE_LEVEL, ieDword(levels[0]));
		pc->SetBase(IE_LEVEL2, ieDword(levels[1]));
		pc->SetBase(IE_LEVEL3, ieDword(levels[2]));
		pc->SetBase(IE_STR, 16);
		pc->SetBase(IE_DEX, 16);
		pc->SetBase(IE_INT, 16);
		pc->SetBase(IE_XP, ieDword(xp));
		Run(server, 1);
	};
	SessionLevelUp::Offer offer;
	std::string why;

	// a fighter 5 with the XP of level 5 (per-class levels)
	make(fighter, 0, { 5, 0, 0 }, table[4]);
	EXPECT_EQ(LevelsSettledProblem(*pc), "") << "fighter 5";

	// a fighter/mage with a new BG2 character's 89,000 XP: 4/4 (75% of X(8) = 82,500; 5/5 needs 206,250)
	EXPECT_EQ(rules.MulticlassLevelForXP(table, 2, 89000), 4);
	EXPECT_EQ(rules.MulticlassXP(table, 2, 4), 82500);
	make(fighterMage, 0, { 3, 3, 0 }, 89000);
	ASSERT_TRUE(SessionLevelUp::Offered(*pc, offer, &why)) << why;
	EXPECT_EQ(offer.levels[0], 4);
	EXPECT_EQ(offer.levels[1], 4);
	EXPECT_EQ(rules.CharacterLevel(*pc), 6);
	make(fighterMage, 0, { 4, 4, 0 }, 89000);
	EXPECT_EQ(LevelsSettledProblem(*pc), "") << "fighter/mage 4/4";
	EXPECT_EQ(rules.ProficiencyLevel(*pc), 8);
	// at 10/10 (character level 20) no more, whatever the XP
	make(fighterMage, 0, { 10, 10, 0 }, 8000000);
	EXPECT_FALSE(SessionLevelUp::Offered(*pc, offer, &why));
	EXPECT_EQ(rules.ProficiencyLevel(*pc), 20);

	// a fighter/mage/thief ends at 7/7/7 (75% of X(21) = 5,250,000)
	EXPECT_EQ(rules.MulticlassXP(table, 3, 7), 5250000);
	make(fighterMageThief, 0, { 6, 6, 6 }, 5250000);
	ASSERT_TRUE(SessionLevelUp::Offered(*pc, offer, &why)) << why;
	EXPECT_EQ(offer.levels[2], 7);
	make(fighterMageThief, 0, { 7, 7, 7 }, 8000000);
	EXPECT_FALSE(SessionLevelUp::Offered(*pc, offer, &why));

	// a fighter 7 dual-classed to mage, with the XP of character level 9: mage 2; mage 3 at X(10)
	make(fighterMage, MC_WAS_FIGHTER, { 7, 2, 0 }, table[8]);
	EXPECT_TRUE(pc->IsDualClassed());
	EXPECT_EQ(LevelsSettledProblem(*pc), "") << "fighter 7 / mage 2";
	pc->SetBase(IE_XP, ieDword(table[9]));
	ASSERT_TRUE(SessionLevelUp::Offered(*pc, offer, &why)) << why;
	EXPECT_EQ(offer.levels[0], 3) << "the new class first";
	EXPECT_EQ(rules.CharacterLevel(*pc), 9);
}

// Monsters (the mod's component 80, rules-spec 8.6 and 3.4): the game shows each converted creature's HP, the
// monsters-5e.csv's new_hp, also for one with a player class, whose file leaves out the engine's CON bonus (before
// 2026-12-19 it came on top: Melissan had 240 HP more). Every 40th such creature of the report and the named ones.
TEST_F(Eet5eRealDataTest, MonstersShowTheirConvertedHitPoints)
{
	const char* install = std::getenv("GEMRB_TEST_EET5E");
	ASSERT_TRUE(install);
	FileStream* csv = FileStream::OpenFile(PathJoin(path_t(install), "bg5e", "generated", "monsters-5e.csv"));
	ASSERT_NE(csv, nullptr) << "the install's bg5e/generated/monsters-5e.csv";
	std::string text(csv->Size(), '\0');
	csv->Read(&text[0], text.size());
	delete csv;
	// resref -> new_hp, of the converted rows (the fields: a quoted one may hold commas)
	auto fields = [](const std::string& line) {
		std::vector<std::string> out(1);
		bool quoted = false;
		for (char c : line) {
			if (c == '"') {
				quoted = !quoted;
			} else if (c == ',' && !quoted) {
				out.emplace_back();
			} else {
				out.back() += c;
			}
		}
		return out;
	};
	// a game first: some creatures' names are a token (<CHARNAME>) that needs the party
	Server server;
	Game* game = StartCampaign(server, 2, Valhalla::SessionCampaign::BaldursGate, ResRef("BG1"));
	ASSERT_NE(game, nullptr);
	std::vector<std::pair<std::string, int>> sample;
	std::set<std::string> named { "gnoll", "tazok", "bdkorlas", "bdcaelar" };
	size_t playerClass = 0;
	size_t start = text.find('\n') + 1;
	while (start < text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string::npos) end = text.size();
		const std::vector<std::string> f = fields(text.substr(start, end - start));
		start = end + 1;
		if (f.size() < 12 || f[2] != "converted") continue;
		const ResRef resref(f[0]);
		if (named.count(f[0])) {
			sample.emplace_back(f[0], std::stoi(f[11]));
			continue;
		}
		if (!gamedata->Exists(resref, IE_CRE_CLASS_ID, true)) continue;
		Actor* probe = gamedata->GetCreature(resref);
		if (!probe) continue;
		const ieDword cls = probe->GetBase(IE_CLASS);
		const bool bonus = cls >= 1 && cls <= 21 && FifthEditionRules::AbilityModifier(int(probe->GetBase(IE_CON))) != 0;
		const bool atOne = probe->GetBase(IE_MAXHITPOINTS) <= 1 || (probe->GetBase(IE_STATE_ID) & STATE_DEAD); // and corpses
		delete probe;
		if (!bonus || atOne) continue;
		if (playerClass++ % 40 == 0) sample.emplace_back(f[0], std::stoi(f[11]));
	}
	ASSERT_GE(sample.size(), 30u);

	Map* area = game->GetCurrentArea();
	const Point origin = game->FindPC(1)->Pos;
	static EffectRef maxHpRef = { "MaximumHPModifier", -1 };
	static EffectRef conRef = { "ConstitutionModifier", -1 };
	std::vector<std::pair<Actor*, int>> placed;
	for (const auto& entry : sample) {
		Actor* actor = gamedata->GetCreature(ResRef(entry.first));
		ASSERT_NE(actor, nullptr) << entry.first;
		for (int i = 0; i < MAX_SCRIPTS; ++i) {
			actor->SetScript(ResRef(), i);
		}
		actor->SetDialog(ResRef());
		actor->SetBase(IE_EA, EA_NEUTRAL);
		const size_t i = placed.size();
		area->AddActor(actor, true);
		actor->SetPosition(origin + Point(int(i % 10) * 48 - 240, int(i / 10) * 40 + 80), true);
		placed.emplace_back(actor, entry.second);
	}
	Run(server, 3);
	// their current HP: the file's and the CON bonus (the maximum's, gear that adds to it heals nobody)
	for (const auto& entry : placed) {
		EXPECT_EQ(int(entry.first->GetBase(IE_HITPOINTS)), entry.second) << entry.first->GetScriptName().c_str() << ": full health";
	}
	// their maximum, without what their gear adds to their HP and CON (Phaere's +15 HP: the gear's, not the conversion's)
	for (const auto& entry : placed) {
		entry.first->fxqueue.RemoveAllEffects(maxHpRef);
		entry.first->fxqueue.RemoveAllEffects(conRef);
	}
	Run(server, 3);
	for (const auto& entry : placed) {
		const Actor* actor = entry.first;
		EXPECT_EQ(int(actor->GetStat(IE_MAXHITPOINTS)), entry.second) << actor->GetScriptName().c_str() << " (class " << actor->GetBase(IE_CLASS) << ", CON " << actor->GetBase(IE_CON) << "/" << actor->GetStat(IE_CON)
									      << ", file " << actor->GetBase(IE_MAXHITPOINTS) << ", features " << Features5e::ExtraHitPoints(*actor) << ")";
	}
}
}
