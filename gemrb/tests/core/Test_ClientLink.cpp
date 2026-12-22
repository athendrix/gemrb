// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The native client link (fork/CLIENT.md §3, §6): a client world fed over the link holds the
// server's view of its seat tick for tick, commands sent over the link change the game exactly
// as the same commands submitted directly, a client that misses a view recovers from a key
// view, and malformed messages from either side are refused without harm.

#include "LiveGameFixture.h"
#include "ValhallaSeats.h"

#include "../../client/ClientLink.h"
#include "../../client/ClientProtocol.h"
#include "../../client/ClientWorld.h"
#include "../../core/ActorMgr.h"
#include "../../core/Command.h"
#include "../../core/Determinism.h"
#include "../../core/DialogHandler.h"
#include "../../core/GUI/GameControl.h"
#include "../../core/Game.h"
#include "../../core/Interface.h"
#include "../../core/Inventory.h"
#include "../../core/Map.h"
#include "../../core/PluginMgr.h"
#include "../../core/Scriptable/Actor.h"
#include "../../core/Scriptable/Container.h"
#include "../../core/Store.h"
#include "../../core/StoreMgr.h"
#include "../../core/Streams/MemoryStream.h"
#include "../../core/TileMap.h"
#include "../../sim/GoldenScenarios.h"
#include "../../sim/ValhallaServer.h"

#include <cstdlib>
#include <cstring>
#include <functional>
#include <gtest/gtest.h>
#include <map>
#include <random>
#include <vector>

namespace GemRB {

using Valhalla::Server;
using Valhalla::ServerConfig;

class ClientLinkTest : public LiveGameTest {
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
	static ServerConfig Config()
	{
		ServerConfig config;
		config.seats = 2;
		config.hostTicksPerSimTick = 1;
		config.autoUnpause = false; // the players unpause (the demo pauses itself)
		return config;
	}

	static void Start(Server& server)
	{
		std::string error;
		ASSERT_TRUE(server.Start(Config(), &error)) << error;
		HandOutParty(server);
		GoldenScenarios::CombatSetup(server.GetGame());
	}

	static ieDword PC(const Server& server, size_t slot)
	{
		const Actor* pc = server.GetGame()->GetPC(slot, false);
		return pc ? pc->GetGlobalID() : 0;
	}

	static ieDword Rabbit(const Server& server)
	{
		for (const Actor* actor : server.GetGame()->GetCurrentArea()->GetAllActors()) {
			if (!actor->InParty) return actor->GetGlobalID();
		}
		return 0;
	}

	/** The combat scenario plus a pause and an unpause: each seat's command list for a tick. */
	static std::vector<Command> Script(unsigned int tick, uint8_t seat, ieDword pc0, ieDword pc1, ieDword rabbit)
	{
		const auto pause = [](bool on) {
			Command cmd(CommandVerb::Pause);
			cmd.ints[0] = on;
			cmd.ints[1] = PF_QUIET;
			return cmd;
		};
		if (seat == 0 && tick == 1) return { pause(false) };
		if (seat == 0 && tick == 2) return { Command::Action(pc0, "NIDSpecial3()", 0, rabbit) };
		if (seat == 1 && tick == 3) return { Command::Action(pc1, "MoveToPoint([700.800])") };
		if (seat == 1 && tick == 40) return { Command::Action(pc1, "NIDSpecial3()", 0, rabbit) };
		if (seat == 0 && tick == 70) return { pause(true) };
		if (seat == 1 && tick == 75) return { pause(false) };
		return {};
	}

	static constexpr unsigned int Ticks = 120;

	/**
	 * Seat 0 plays through the link while seat 1 watches: plan(tick, world) gives seat 0's
	 * commands for a tick from what its client world shows, check(tick, server, world, watcher)
	 * runs after every tick and returns true when done, setup(tick, server) changes the
	 * server before a tick as a script would. Then the same command lists straight to a
	 * second server must give the same state hashes tick for tick.
	 */
	static void PlayThroughTheLink(const std::function<void(unsigned int, Server&)>& setup,
				       const std::function<std::vector<Command>(unsigned int, const ClientWorld&)>& plan,
				       const std::function<bool(unsigned int, const Server&, const ClientWorld&, const ClientWorld&)>& check, unsigned int maxTicks)
	{
		std::map<unsigned int, std::vector<uint8_t>> sent;
		std::vector<uint64_t> hashes;
		{
			Server server;
			Start(server);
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
			bool done = false;
			for (unsigned int tick = 1; tick <= maxTicks && !done; ++tick) {
				std::vector<Command> cmds = plan(tick, worlds[0]);
				if (tick == 2) { // after the demo's chapter text screen, which pauses the first tick
					Command unpause(CommandVerb::Pause);
					unpause.ints[1] = PF_QUIET;
					cmds.insert(cmds.begin(), unpause);
				}
				if (!cmds.empty()) {
					sent[tick] = SerializeCommands(cmds);
					ASSERT_TRUE(links[0]->SendCommands(sent[tick]));
				}
				host.Poll();
				setup(tick, server);
				server.HostTick();
				host.Publish();
				for (uint8_t seat = 0; seat < 2; ++seat) {
					links[seat]->Poll(worlds[seat], tick * 66);
					ASSERT_TRUE(links[seat]->Open()) << links[seat]->Error();
					worlds[seat].TakeEvents();
				}
				hashes.push_back(server.StateHash());
				done = check(tick, server, worlds[0], worlds[1]);
				if (::testing::Test::HasFatalFailure()) return;
			}
			ASSERT_TRUE(done) << "the plan did not finish in " << maxTicks << " ticks";
		}
		Server direct;
		Start(direct);
		for (unsigned int tick = 1; tick <= hashes.size(); ++tick) {
			auto it = sent.find(tick);
			if (it != sent.end()) direct.Submit(0, it->second.data(), it->second.size());
			setup(tick, direct);
			direct.HostTick();
			ASSERT_EQ(direct.StateHash(), hashes[tick - 1]) << "tick " << tick;
		}
	}

	/** The scenario with every command list submitted straight to the server: the hashes. */
	static std::vector<uint64_t> Direct()
	{
		Server server;
		Start(server);
		const ieDword pc0 = PC(server, 0), pc1 = PC(server, 1), rabbit = Rabbit(server);
		std::vector<uint64_t> hashes;
		for (unsigned int tick = 1; tick <= Ticks; ++tick) {
			for (uint8_t seat = 0; seat < 2; ++seat) {
				const std::vector<Command> cmds = Script(tick, seat, pc0, pc1, rabbit);
				if (cmds.empty()) continue;
				const std::vector<uint8_t> bytes = SerializeCommands(cmds);
				server.Submit(seat, bytes.data(), bytes.size());
			}
			server.HostTick();
			hashes.push_back(server.StateHash());
		}
		return hashes;
	}
};

TEST_F(ClientLinkTest, ClientWorldsMirrorTheServerAndCommandsMatchTheDirectFeed)
{
	const std::vector<uint64_t> direct = Direct();

	Server server;
	Start(server);
	const ieDword pc0 = PC(server, 0), pc1 = PC(server, 1), rabbit = Rabbit(server);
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
		ASSERT_TRUE(links[seat]->Welcomed()) << links[seat]->Error();
		EXPECT_EQ(links[seat]->Welcome().seat, seat);
		EXPECT_EQ(links[seat]->Welcome().viewVersion, Valhalla::ViewVersion2);
		// the key view of the started game
		EXPECT_EQ(worlds[seat].LatestBytes(), server.View(seat));
	}

	uint64_t eventsSeen = 0;
	for (unsigned int tick = 1; tick <= Ticks; ++tick) {
		for (uint8_t seat = 0; seat < 2; ++seat) {
			const std::vector<Command> cmds = Script(tick, seat, pc0, pc1, rabbit);
			if (!cmds.empty()) {
				ASSERT_TRUE(links[seat]->SendCommands(SerializeCommands(cmds)));
			}
		}
		host.Poll();
		server.HostTick();
		host.Publish();
		for (uint8_t seat = 0; seat < 2; ++seat) {
			links[seat]->Poll(worlds[seat], tick * 66);
			ASSERT_TRUE(links[seat]->Open()) << links[seat]->Error();
			ASSERT_EQ(worlds[seat].LatestBytes(), server.View(seat)) << "tick " << tick << " seat " << int(seat);
			eventsSeen += worlds[seat].TakeEvents().size();
		}
		host.Poll(); // the acknowledgements
		EXPECT_TRUE(host.AllAcknowledged());
		ASSERT_EQ(server.StateHash(), direct[tick - 1]) << "tick " << tick;
	}
	EXPECT_GT(eventsSeen, 0u);
	// deltas carried nearly every view: key views are the welcome's and the first tick's (the
	// welcome view is of tick 0, and acknowledging 0 asks for a key view)
	EXPECT_EQ(host.KeyViews(), 4u);
	EXPECT_LT(host.ViewBytes() * 4, host.RawViewBytes());
	// party members' details arrived complete and decode
	for (uint8_t seat = 0; seat < 2; ++seat) {
		for (ieDword id : { pc0, pc1 }) {
			const Valhalla::DetailBlob* blob = worlds[seat].Detail(id);
			ASSERT_NE(blob, nullptr);
			Valhalla::ActorDetail detail;
			EXPECT_TRUE(Valhalla::DecodeActorDetail(blob->bytes, detail));
			EXPECT_FALSE(detail.chr.empty());
		}
		EXPECT_NE(worlds[seat].Detail(0), nullptr);
	}
}

// the dialogue (fork/CLIENT.md §8): the client sees what the server's dialogue shows, options
// already evaluated (the conditions are simulation state), and its choices, made from what it
// sees, give the same game as the same commands fed directly
TEST_F(ClientLinkTest, DialogueReachesTheClientAndItsChoicesMatchTheDirectFeed)
{
	const auto riddlerOf = [](const Server& server) -> ieDword {
		const Actor* riddler = server.GetGame()->GetCurrentArea()->GetActor(ieVariable("riddler"), 0);
		return riddler ? riddler->GetGlobalID() : 0;
	};
	const auto prepare = [](Server& server) {
		// riddler.d state 0 offers #13 and #14 only once the blockade was seen, #11 and #12 only before
		server.GetGame()->locals[ieVariable("SeenBlockade")] = 1;
	};

	Server server;
	Start(server);
	prepare(server);
	const ieDword pc0 = PC(server, 0);
	const ieDword riddler = riddlerOf(server);
	ASSERT_NE(riddler, 0u);
	LinkServer host(server);
	auto pair = LoopbackTransport::CreatePair();
	host.AddClient(std::move(pair.first));
	LinkClient link(std::move(pair.second), 0);
	ClientWorld world;
	host.Poll();
	link.Poll(world, 0);
	ASSERT_TRUE(link.Welcomed());

	// the answers by strref, the buttons when a state has none of them: "Who are you, really?",
	// "My what?" (Riddles = 1), "Very well.", "Time." (right: continue), "Very well, on to the
	// second one.", "Net." (wrong: end)
	const std::vector<uint32_t> plan = { 13, 25, 28, 39, 29, 42 };
	std::map<unsigned int, std::vector<uint8_t>> sent; // tick → list
	std::vector<uint64_t> hashes;
	std::vector<uint32_t> statesSeen;
	std::vector<uint8_t> buttonsUsed;
	size_t next = 0;
	uint32_t answered = 0;
	bool closed = false;
	bool sawOpen = false;
	constexpr unsigned int DialogueTicks = 300;
	for (unsigned int tick = 1; tick <= DialogueTicks; ++tick) {
		std::vector<Command> cmds;
		if (tick == 2) {
			// (the demo's chapter text screen pauses the first tick)
			Command unpause(CommandVerb::Pause);
			unpause.ints[1] = PF_QUIET;
			cmds.push_back(unpause);
		}
		if (tick == 3) cmds.push_back(Command::Action(pc0, "NIDSpecial1()", CommandFlag::ClearModal | CommandFlag::DialogTarget, riddler));
		const ClientWorld::Dialogue& shown = world.CurrentDialogue();
		if (shown.open) sawOpen = true;
		if (shown.shown && shown.serial != answered) {
			answered = shown.serial;
			statesSeen.push_back(shown.strref);
			Command choose(CommandVerb::DialogChoose);
			choose.ints[1] = int32_t(shown.serial);
			bool picked = false;
			for (size_t i = 0; i < shown.choiceRefs.size() && next < plan.size(); ++i) {
				if (shown.choiceRefs[i] != plan[next]) continue;
				choose.ints[0] = shown.choices[i].first;
				++next;
				picked = true;
				break;
			}
			if (!picked && shown.button) {
				choose.ints[0] = shown.buttonChoice;
				choose.ints[2] = 1;
				buttonsUsed.push_back(shown.button);
				picked = true;
			}
			ASSERT_TRUE(picked) << "nothing to answer in state " << shown.strref;
			cmds.push_back(choose);
		}
		if (!cmds.empty()) {
			sent[tick] = SerializeCommands(cmds);
			ASSERT_TRUE(link.SendCommands(sent[tick]));
		}
		host.Poll();
		server.HostTick();
		host.Publish();
		link.Poll(world, tick * 66);
		ASSERT_TRUE(link.Open()) << link.Error();
		world.TakeEvents();
		hashes.push_back(server.StateHash());

		// the client's dialogue is the server's
		const GameControl* gc = core->GetGameControl();
		ASSERT_EQ(world.CurrentDialogue().open, gc->InDialog()) << "tick " << tick;
		ASSERT_EQ(bool(world.Latest().flags & uint8_t(Valhalla::ViewFlag::Dialogue)), gc->InDialog()) << "tick " << tick;
		if (world.CurrentDialogue().shown) {
			ASSERT_EQ(world.CurrentDialogue().serial, gc->dialoghandler->GetChoiceSerial()) << "tick " << tick;
			ASSERT_EQ(world.CurrentDialogue().choices.size(), world.CurrentDialogue().choiceRefs.size());
		}
		if (sawOpen && !world.CurrentDialogue().open) {
			closed = true;
			break;
		}
	}
	ASSERT_TRUE(closed) << "the dialogue did not finish; states seen " << statesSeen.size();
	EXPECT_EQ(next, plan.size());
	// the states: greeting, 4, 5, the first riddle, "correct" (continue), 5, the second riddle, "incorrect" (end)
	EXPECT_EQ(statesSeen, (std::vector<uint32_t> { 9, 24, 27, 35, 69, 27, 41, 68 }));
	EXPECT_EQ(buttonsUsed, (std::vector<uint8_t> { 1, 2 }));
	EXPECT_EQ(server.GetGame()->GetGlobal(ieVariable("Riddles"), 0), 2u);

	// the same lists straight to a server give the same game, tick for tick
	Server direct;
	Start(direct);
	prepare(direct);
	for (unsigned int tick = 1; tick <= hashes.size(); ++tick) {
		auto it = sent.find(tick);
		if (it != sent.end()) direct.Submit(0, it->second.data(), it->second.size());
		direct.HostTick();
		ASSERT_EQ(direct.StateHash(), hashes[tick - 1]) << "tick " << tick;
	}
}

// containers (fork/CLIENT.md §5, kind 3): the contents reach the seat whose party member opened
// the container, and only that seat; taking an item and closing the window are commands
TEST_F(ClientLinkTest, ContainerContentsReachTheOpenerAndTakingMatchesTheDirectFeed)
{
	ieDword boxID = 0;
	ieDword pc0 = 0;
	bool took = false;
	bool left = false;
	size_t opened = 0;
	const auto shown = [](const ClientWorld& world, Valhalla::ContainerDetail& detail) {
		const Valhalla::DetailBlob* blob = world.Detail(Valhalla::ContainerSubject(0));
		return blob && blob->kind == uint8_t(Valhalla::DetailKind::Container) && Valhalla::DecodeContainerDetail(blob->bytes, detail);
	};
	PlayThroughTheLink(
		[&](unsigned int tick, Server& server) {
			if (tick != 1) return;
			// the demo's area has one container (Container001, one item)
			const Map* area = server.GetGame()->GetCurrentArea();
			ASSERT_GE(area->GetTileMap()->GetContainerCount(), 1u);
			boxID = area->GetTileMap()->GetContainer(size_t(0))->GetGlobalID();
			pc0 = PC(server, 0);
		},
		[&](unsigned int tick, const ClientWorld& world) -> std::vector<Command> {
			if (tick == 2) {
				// what GameControl::HandleContainer() sends for a click on it
				return { Command::Action(pc0, "UseContainer()", CommandFlag::ClickTrigger | CommandFlag::OpenContainer, boxID) };
			}
			Valhalla::ContainerDetail detail;
			if (!shown(world, detail) || detail.container != boxID) return {};
			if (!took && detail.items.size() == 1) {
				took = true;
				// what Container.TakeItemContainer() sends (GemRB.ChangeContainerItem)
				Command take(CommandVerb::ContainerItem);
				take.actors.push_back(pc0);
				take.target = boxID;
				take.ints = { 0, 1, 0, 0 };
				return { take };
			}
			if (took && !left && detail.items.empty()) {
				left = true;
				return { Command(CommandVerb::LeaveContainer) };
			}
			return {};
		},
		[&](unsigned int, const Server& server, const ClientWorld& world, const ClientWorld& watcher) {
			// the other seat never sees it
			EXPECT_EQ(watcher.Detail(Valhalla::ContainerSubject(0)), nullptr);
			EXPECT_EQ(watcher.Detail(Valhalla::ContainerSubject(1)), nullptr);
			Valhalla::ContainerDetail detail;
			if (!shown(world, detail)) return false;
			if (detail.container) {
				// what the client holds is the server's container, item for item
				const Container* box = server.GetGame()->GetCurrentArea()->GetContainerByGlobalID(detail.container);
				EXPECT_NE(box, nullptr);
				if (!box) return true;
				EXPECT_EQ(detail.opener, pc0);
				EXPECT_EQ(int(detail.items.size()), box->inventory.GetSlotCount());
				for (size_t i = 0; i < detail.items.size() && int(i) < box->inventory.GetSlotCount(); ++i) {
					const CREItem* item = box->inventory.GetSlotItem(ieDword(i));
					EXPECT_EQ(ResRef(detail.items[i].resref), item->ItemResRef);
					EXPECT_EQ(detail.items[i].usages[0], item->Usages[0]);
					EXPECT_EQ(detail.items[i].flags, item->Flags);
				}
				opened = std::max(opened, size_t(1));
				return false;
			}
			return left; // closed after the window was left
		},
		400);
	EXPECT_TRUE(took);
	EXPECT_TRUE(left);
	EXPECT_EQ(opened, 1u);
}

// stores (kind 4): the STO as the server holds it, with availability, to the trading seat;
// changes to the stock come back as new details, leaving the store window is a command
TEST_F(ClientLinkTest, StoreStockReachesTheTraderAndTradingMatchesTheDirectFeed)
{
	// a small store in the cache (where saved stores live), as a STO file; written again for
	// each server (leaving the store saves it there)
	const auto writeStore = []() {
		Store store;
		memset(store.unknown, 0, sizeof(store.unknown));
		memset(store.unknown2, 0, sizeof(store.unknown2));
		memset(store.unknown3, 0, sizeof(store.unknown3));
		store.version = STOVersion::V1_0;
		store.Type = StoreType::Store;
		store.Flags = StoreActionFlags::Buy | StoreActionFlags::Sell;
		store.SellMarkup = 150;
		store.BuyMarkup = 50;
		store.RoomPrices.fill(0);
		// (the fist has no identified name: the STO importer drops it, and both sides agree)
		for (const char* name : { "ruby", "fist" }) {
			auto* item = new STOItem();
			memset(item->unknown2, 0, sizeof(item->unknown2));
			item->ItemResRef = ResRef(name);
			item->Usages = { 1, 0, 0 };
			item->AmountInStock = 3;
			store.items.push_back(item);
		}
		auto sm = MakePluginHolder<StoreMgr>(IE_STO_CLASS_ID);
		ASSERT_TRUE(sm);
		std::unique_ptr<DataStream> out { core->GetCache().Create("clitest.sto") };
		ASSERT_TRUE(out);
		ASSERT_TRUE(sm->PutStore(out.get(), &store));
	};

	bool picked = false;
	bool left = false;
	bool selectedSeen = false;
	uint32_t versions = 0;
	const auto shown = [](const ClientWorld& world, Valhalla::StoreDetail& detail) {
		const Valhalla::DetailBlob* blob = world.Detail(Valhalla::StoreSubject(0));
		return blob && blob->kind == uint8_t(Valhalla::DetailKind::Store) && Valhalla::DecodeStoreDetail(blob->bytes, detail);
	};
	PlayThroughTheLink(
		[&](unsigned int tick, Server&) {
			if (tick == 1) writeStore();
			// what a merchant's StartStore() does
			if (tick == 3) {
				ASSERT_NE(core->SetCurrentStore(ResRef("clitest"), 0), nullptr);
			}
		},
		[&](unsigned int, const ClientWorld& world) -> std::vector<Command> {
			Valhalla::StoreDetail detail;
			if (!shown(world, detail) || detail.name != "clitest") return {};
			if (!picked) {
				picked = true;
				// what GUISTORE's item selection sends (GemRB.SetPurchasedAmount)
				Command select(CommandVerb::StoreItem);
				select.resref = "clitest";
				select.ints = { 0, 2, 0, 1 }; // two rubies
				return { select };
			}
			if (!left && world.Detail(Valhalla::StoreSubject(0))->version >= 2) {
				left = true;
				return { Command(CommandVerb::LeaveStore) };
			}
			return {};
		},
		[&](unsigned int, const Server&, const ClientWorld& world, const ClientWorld& watcher) {
			EXPECT_EQ(watcher.Detail(Valhalla::StoreSubject(0)), nullptr);
			EXPECT_EQ(watcher.Detail(Valhalla::StoreSubject(1)), nullptr);
			Valhalla::StoreDetail detail;
			if (!shown(world, detail)) return false;
			const Store* current = core->GetCurrentStore();
			if (!detail.name.empty()) {
				// the client's copy imports to the server's store
				EXPECT_NE(current, nullptr);
				if (!current) return true;
				EXPECT_EQ(detail.name, current->Name.c_str());
				EXPECT_EQ(detail.available, std::vector<bool>(current->items.size(), true));
				auto sm = MakePluginHolder<StoreMgr>(IE_STO_CLASS_ID);
				void* buffer = malloc(detail.sto.size());
				memcpy(buffer, detail.sto.data(), detail.sto.size());
				EXPECT_TRUE(sm->Open(new MemoryStream("detail", buffer, strpos_t(detail.sto.size()))));
				std::unique_ptr<Store> copy(sm->GetStore(new Store()));
				EXPECT_NE(copy, nullptr);
				if (!copy) return true;
				EXPECT_EQ(copy->items.size(), current->items.size());
				for (size_t i = 0; i < copy->items.size() && i < current->items.size(); ++i) {
					EXPECT_EQ(copy->items[i]->ItemResRef, current->items[i]->ItemResRef);
					EXPECT_EQ(copy->items[i]->AmountInStock, current->items[i]->AmountInStock);
					// the selection travels beside the STO (an import forgets it)
					EXPECT_EQ(copy->items[i]->Flags & ~IE_INV_ITEM_SELECTED, current->items[i]->Flags & ~IE_INV_ITEM_SELECTED);
					EXPECT_EQ(detail.selected[i], bool(current->items[i]->Flags & IE_INV_ITEM_SELECTED));
					EXPECT_EQ(detail.purchased[i], current->items[i]->PurchasedAmount);
				}
				if (!detail.purchased.empty() && detail.purchased[0] == 2 && detail.selected[0]) selectedSeen = true;
				EXPECT_EQ(copy->SellMarkup, current->SellMarkup);
				versions = std::max(versions, world.Detail(Valhalla::StoreSubject(0))->version);
				return false;
			}
			return left && current == nullptr;
		},
		200);
	EXPECT_TRUE(picked);
	EXPECT_TRUE(left);
	EXPECT_GE(versions, 2u); // the selection changed the stock's flags
	EXPECT_TRUE(selectedSeen);
}

// A player's tap to walk on a fresh start, and nothing else (fork/CLIENT.md §8a): the demo's
// first script pauses the game for its chapter text screen, which a headless server cannot
// show, so the server must tell the client, whose player closes it (what the GUI's
// TextScreen.py sends when it closes: GemRB.GamePause(0, 3)). Then the walk of the seat's own
// party member moves it in the client world, where the server has it, within a few ticks.
TEST_F(ClientLinkTest, AWalkFromAClientSeatMovesThePartyMemberTheClientSees)
{
	Server server;
	Start(server);
	const ieDword pc0 = PC(server, 0); // seat 0's: party slots go to the seats round-robin
	LinkServer host(server);
	auto pair = LoopbackTransport::CreatePair();
	host.AddClient(std::move(pair.first));
	LinkClient link(std::move(pair.second), 0);
	ClientWorld world;
	host.Poll();
	link.Poll(world, 0);
	ASSERT_TRUE(link.Welcomed());

	constexpr unsigned int WalkAt = 4;
	constexpr unsigned int MaxTicks = 45;
	uint32_t textScreensClosed = 0;
	int fromX = 0;
	int fromY = 0;
	unsigned int movedAt = 0;
	for (unsigned int tick = 1; tick <= MaxTicks && !movedAt; ++tick) {
		std::vector<Command> cmds;
		if (world.LatestTextScreen().count != textScreensClosed) {
			// the player closes the text screen the client showed
			textScreensClosed = world.LatestTextScreen().count;
			Command unpause(CommandVerb::Pause);
			unpause.ints[0] = 0;
			unpause.ints[1] = PF_QUIET | PF_FORCED;
			cmds.push_back(unpause);
		}
		const Valhalla::ViewActor* record = world.Actor(pc0);
		ASSERT_NE(record, nullptr);
		if (tick == WalkAt) {
			// what GameControl::CommandSelectedMovement() sends for a tap 120 pixels to the left
			fromX = record->x;
			fromY = record->y;
			Command walk = Command::Action(pc0, fmt::format("MoveToPoint([{}.{}])", fromX - 120, fromY), CommandFlag::SetDestination | CommandFlag::StopFirst);
			walk.point = Point(fromX - 120, fromY);
			cmds.push_back(walk);
		}
		if (!cmds.empty()) {
			ASSERT_TRUE(link.SendCommands(SerializeCommands(cmds)));
		}
		host.Poll();
		server.HostTick();
		host.Publish();
		link.Poll(world, tick * 66);
		ASSERT_TRUE(link.Open()) << link.Error();
		ASSERT_EQ(world.LatestBytes(), server.View(0)) << "tick " << tick;

		// the client world has the walker where the server has it, every tick
		record = world.Actor(pc0);
		const Actor* actor = server.GetGame()->GetActorByGlobalID(pc0);
		ASSERT_TRUE(record && actor);
		EXPECT_EQ(record->x, actor->Pos.x) << "tick " << tick;
		EXPECT_EQ(record->y, actor->Pos.y) << "tick " << tick;
		if (tick >= WalkAt && (record->x != fromX || record->y != fromY)) movedAt = tick;
	}
	EXPECT_EQ(textScreensClosed, 1u) << "the demo's chapter screen";
	ASSERT_NE(movedAt, 0u) << "the walker stayed at " << fromX << "," << fromY << " for " << MaxTicks - WalkAt << " ticks; the server's game is "
			       << (server.GetGame()->IsPaused() ? "paused" : "running");
	// the walk applies at the next tick and the first step is that tick's
	EXPECT_LE(movedAt, WalkAt + 2);
}

// players join and leave mid-session (fork/CLIENT.md §10a): the host owns the party until it
// hands a member to a seat, a client that joins late gets a key view and the party's details,
// and one that goes away gives its members back; all of it matches the direct feed
TEST_F(ClientLinkTest, PlayersJoinAndLeaveAndTheHostAssignsThePartyMatchingTheDirectFeed)
{
	constexpr unsigned int JoinAt = 5, AssignAt = 6, WalkAt = 8, LeaveAt = 12, Ticks = 16;
	const auto assign = [](ieDword actor, uint8_t seat) {
		Command cmd(CommandVerb::AssignSeat);
		cmd.actors.push_back(actor);
		cmd.ints[0] = seat;
		return cmd;
	};
	const auto plan = [&](unsigned int tick, uint8_t seat, ieDword pc1) -> std::vector<Command> {
		if (seat == 0 && tick == 2) {
			Command unpause(CommandVerb::Pause);
			unpause.ints[1] = PF_QUIET | PF_FORCED;
			return { unpause };
		}
		if (seat == 0 && tick == AssignAt) return { assign(pc1, 1) };
		if (seat == 1 && tick == WalkAt) return { Command::Action(pc1, "MoveToPoint([700.800])") };
		return {};
	};

	std::vector<uint64_t> hashes;
	{
		Server server;
		std::string error;
		ASSERT_TRUE(server.Start(Config(), &error)) << error;
		GoldenScenarios::CombatSetup(server.GetGame());
		server.SetSeatActive(1, false); // nobody in seat 1 yet
		const ieDword pc0 = PC(server, 0), pc1 = PC(server, 1);
		LinkServer host(server);
		std::unique_ptr<LinkClient> links[2];
		LoopbackTransport* seat1End = nullptr;
		ClientWorld worlds[2];
		const auto connect = [&](uint8_t seat) {
			auto pair = LoopbackTransport::CreatePair();
			host.AddClient(std::move(pair.first));
			if (seat == 1) seat1End = pair.second.get();
			links[seat].reset(new LinkClient(std::move(pair.second), seat));
		};
		connect(0);
		host.Poll();
		links[0]->Poll(worlds[0], 0);
		ASSERT_TRUE(links[0]->Welcomed());
		EXPECT_EQ(server.ActiveSeats(), 0x1);

		for (unsigned int tick = 1; tick <= Ticks; ++tick) {
			if (tick == JoinAt) connect(1);
			if (tick == LeaveAt) seat1End->Close();
			for (uint8_t seat = 0; seat < 2; ++seat) {
				const std::vector<Command> cmds = plan(tick, seat, pc1);
				if (!cmds.empty() && links[seat]) {
					ASSERT_TRUE(links[seat]->SendCommands(SerializeCommands(cmds)));
				}
			}
			host.Poll();
			if (tick == JoinAt) {
				// the late client is welcomed with a key view of the game as it is now, and the
				// details of the whole party, which went out long before it joined
				links[1]->Poll(worlds[1], tick * 66);
				ASSERT_TRUE(links[1]->Welcomed()) << links[1]->Error();
				EXPECT_EQ(worlds[1].LatestBytes(), server.View(1));
				for (ieDword id : { pc0, pc1 }) {
					EXPECT_NE(worlds[1].Detail(id), nullptr) << id;
				}
				EXPECT_EQ(server.ActiveSeats(), 0x3);
			}
			server.HostTick();
			host.Publish();
			for (uint8_t seat = 0; seat < 2; ++seat) {
				if (!links[seat] || (seat == 1 && tick >= LeaveAt)) continue;
				links[seat]->Poll(worlds[seat], tick * 66);
				ASSERT_TRUE(links[seat]->Open()) << links[seat]->Error();
				ASSERT_EQ(worlds[seat].LatestBytes(), server.View(seat)) << "tick " << tick << " seat " << int(seat);
				for (const auto& event : worlds[seat].TakeEvents()) {
					EXPECT_NE(event.type, Valhalla::EventType::CommandRejected) << "tick " << tick << ": " << event.text;
				}
			}
			const Game* game = server.GetGame();
			if (tick == AssignAt) {
				EXPECT_EQ(game->SeatOf(pc1), 1);
				EXPECT_EQ(worlds[1].Latest().party[1].owner, 1);
				EXPECT_EQ(worlds[0].Latest().party[1].owner, 1);
			}
			if (tick == WalkAt) {
				ASSERT_FALSE(server.LastApplied().empty());
				EXPECT_EQ(server.LastApplied().back().seat, 1);
			}
			if (tick == LeaveAt) {
				// the server noticed the closed link: the seat left and its member is the host's
				EXPECT_EQ(game->SeatOf(pc1), uint8_t(Game::HostSeat));
				EXPECT_EQ(worlds[0].Latest().activeSeats, 0x1);
				EXPECT_EQ(worlds[0].Latest().party[1].owner, uint8_t(Game::HostSeat));
			}
			hashes.push_back(server.StateHash());
		}
	}

	// the same commands and the same joins and leaves, straight to a second server
	Server direct;
	std::string error;
	ASSERT_TRUE(direct.Start(Config(), &error)) << error;
	GoldenScenarios::CombatSetup(direct.GetGame());
	direct.SetSeatActive(1, false);
	const ieDword pc1 = PC(direct, 1);
	for (unsigned int tick = 1; tick <= Ticks; ++tick) {
		if (tick == JoinAt) direct.SetSeatActive(1, true);
		if (tick == LeaveAt) direct.SetSeatActive(1, false);
		for (uint8_t seat = 0; seat < 2; ++seat) {
			const std::vector<Command> cmds = plan(tick, seat, pc1);
			if (cmds.empty()) continue;
			const std::vector<uint8_t> bytes = SerializeCommands(cmds);
			direct.Submit(seat, bytes.data(), bytes.size());
		}
		direct.HostTick();
		ASSERT_EQ(direct.StateHash(), hashes[tick - 1]) << "tick " << tick;
	}
}

TEST_F(ClientLinkTest, AClientThatMissesViewsRecoversFromAKeyView)
{
	Server server;
	Start(server);
	LinkServer host(server);
	auto pair = LoopbackTransport::CreatePair();
	host.AddClient(std::move(pair.first));
	LoopbackTransport* clientEnd = pair.second.get();
	LinkClient link(std::move(pair.second), 0);
	ClientWorld world;
	host.Poll();
	link.Poll(world, 0);
	ASSERT_TRUE(link.Welcomed());

	for (unsigned int tick = 1; tick <= 30; ++tick) {
		host.Poll();
		server.HostTick();
		host.Publish();
		if (tick >= 10 && tick < 14) {
			// lose what the server sent this tick (a view based on one the client holds)
			std::vector<uint8_t> lost;
			while (clientEnd->Receive(lost)) {}
			continue;
		}
		link.Poll(world, tick * 66);
		ASSERT_TRUE(link.Open()) << link.Error();
		EXPECT_EQ(world.LatestBytes(), server.View(0)) << "tick " << tick;
	}
	// deltas are made against the acknowledged view, so losing views needs no key view here
	EXPECT_EQ(link.ViewsMissed(), 0u);
}

// a replicated session repaired after a desync (Valhalla SPEC §20.6a): the joiner's server becomes the
// host's, which believes the client has what the host's would have sent it. The refresh rounds put
// the client right; a client that never drifted has nothing to show again
TEST_F(ClientLinkTest, ARefreshRoundRepairsWhatADriftedServerSent)
{
	Server server;
	std::string error;
	ASSERT_TRUE(server.Start(Config(), &error)) << error;
	const ieDword pc0 = server.GetGame()->GetPC(0, false)->GetGlobalID();
	ClientWorld steady;
	ClientWorld drifted;
	const auto feed = [&server](ClientWorld& world) {
		for (const Valhalla::OutEvent& event : server.Events()) {
			if (event.seat > 0) continue; // seat 0's client
			EXPECT_TRUE(world.ApplyEvent(event.bytes.data(), event.bytes.size()));
		}
	};
	for (unsigned int tick = 0; tick < 2 * Valhalla::DetailRefreshTicks - 1; ++tick) {
		server.HostTick();
		feed(steady);
		feed(drifted);
	}
	ASSERT_NE(steady.Detail(pc0), nullptr);
	ASSERT_NE(steady.Detail(0), nullptr);

	// what the drifted server sent before the repair: another sheet, and a dialogue
	const Valhalla::DetailBlob right = *steady.Detail(pc0);
	std::vector<uint8_t> sheet = right.bytes;
	sheet[sheet.size() / 2] ^= 0x55;
	const auto put = [](std::vector<uint8_t>& out, uint64_t value, int bytes) {
		for (int i = 0; i < bytes; ++i) {
			out.push_back(uint8_t(value >> (8 * i)));
		}
	};
	const size_t chunks = (sheet.size() + Valhalla::DetailChunkPayload - 1) / Valhalla::DetailChunkPayload;
	for (size_t c = 0; c < chunks; ++c) {
		std::vector<uint8_t> event { uint8_t(Valhalla::EventType::Detail), Valhalla::EventVersion };
		put(event, 1, 4);
		put(event, pc0, 4);
		put(event, right.version + 1, 4);
		put(event, c, 2);
		put(event, chunks, 2);
		put(event, sheet.size(), 4);
		event.push_back(right.kind);
		const size_t from = c * Valhalla::DetailChunkPayload;
		event.insert(event.end(), sheet.begin() + std::ptrdiff_t(from), sheet.begin() + std::ptrdiff_t(std::min(sheet.size(), from + Valhalla::DetailChunkPayload)));
		ASSERT_TRUE(drifted.ApplyEvent(event.data(), event.size()));
	}
	std::vector<uint8_t> open { uint8_t(Valhalla::EventType::DialogOpen), Valhalla::EventVersion };
	put(open, 1, 4);
	put(open, pc0, 4);
	put(open, pc0, 4);
	put(open, 0, 1);
	ASSERT_TRUE(drifted.ApplyEvent(open.data(), open.size()));
	ASSERT_EQ(drifted.Detail(pc0)->bytes, sheet);
	ASSERT_TRUE(drifted.CurrentDialogue().open);

	steady.TakeEvents();
	steady.TakeChangedDetails();
	drifted.TakeChangedDetails();
	const size_t sent = server.DetailsSent();
	for (unsigned int tick = 0; tick < 20; ++tick) {
		server.HostTick();
		feed(steady);
		feed(drifted);
	}
	EXPECT_EQ(server.DetailsSent(), sent); // nothing changed: only the refresh went out
	EXPECT_EQ(drifted.Detail(pc0)->bytes, right.bytes);
	EXPECT_EQ(drifted.Detail(pc0)->kind, right.kind);
	EXPECT_EQ(drifted.Detail(pc0)->version, right.version);
	EXPECT_EQ(drifted.TakeChangedDetails(), std::vector<uint32_t> { pc0 });
	EXPECT_FALSE(drifted.CurrentDialogue().open);
	EXPECT_TRUE(steady.TakeChangedDetails().empty());
	for (const Valhalla::EventData& event : steady.TakeEvents()) {
		EXPECT_NE(event.type, Valhalla::EventType::DialogClose);
	}
}

TEST_F(ClientLinkTest, MalformedMessagesEndTheConnection)
{
	Server server;
	Start(server);
	LinkServer host(server);

	// a client that sends garbage is dropped with a Bye, and the server goes on
	auto pair = LoopbackTransport::CreatePair();
	host.AddClient(std::move(pair.first));
	pair.second->Send({ 'K', 1, 2, 3 });
	host.Poll();
	std::vector<uint8_t> bytes;
	ClientNet::Message message;
	bool sawBye = false;
	while (pair.second->Receive(bytes)) {
		if (ClientNet::Decode(bytes, message) && message.type == ClientNet::MessageType::Bye) sawBye = true;
	}
	EXPECT_TRUE(sawBye);
	server.HostTick();
	host.Publish();

	// a client asking for a seat that does not exist is refused
	auto pair2 = LoopbackTransport::CreatePair();
	host.AddClient(std::move(pair2.first));
	LinkClient link(std::move(pair2.second), 7);
	ClientWorld world;
	host.Poll();
	link.Poll(world, 0);
	EXPECT_FALSE(link.Welcomed());

	// a server that sends garbage: the client fails without applying anything
	auto pair3 = LoopbackTransport::CreatePair();
	LinkClient victim(std::move(pair3.second), 0);
	pair3.first->Send({ 'V', 0xFF, 0xFF });
	ClientWorld untouched;
	victim.Poll(untouched, 0);
	EXPECT_FALSE(victim.Open());
	EXPECT_FALSE(untouched.HasView());
}

TEST_F(ClientLinkTest, FuzzedMessagesDecodeSafely)
{
	// real messages of every kind, then mutated and truncated copies of them
	Server server;
	Start(server);
	server.HostTick();
	std::vector<std::vector<uint8_t>> seeds;
	seeds.push_back(ClientNet::Encode(ClientNet::Hello(1)));
	seeds.push_back(ClientNet::Encode(ClientNet::Welcome(1, 2, 2, 4, 42)));
	seeds.push_back(ClientNet::Encode(ClientNet::View(5, 0, server.View(0))));
	std::vector<uint8_t> delta;
	Valhalla::EncodeViewDelta(server.View(1).data(), server.View(1).size(), server.View(0).data(), server.View(0).size(), delta);
	seeds.push_back(ClientNet::Encode(ClientNet::View(5, 4, delta)));
	std::vector<std::vector<uint8_t>> events;
	for (const Valhalla::OutEvent& event : server.Events()) {
		events.push_back(event.bytes);
	}
	seeds.push_back(ClientNet::Encode(ClientNet::Events(events)));
	seeds.push_back(ClientNet::Encode(ClientNet::Commands(SerializeCommands({ Command::Action(PC(server, 0), "MoveToPoint([1.1])") }))));
	seeds.push_back(ClientNet::Encode(ClientNet::Ack(9)));
	seeds.push_back(ClientNet::Encode(ClientNet::Bye("bye")));

	for (const std::vector<uint8_t>& seed : seeds) {
		ClientNet::Message message;
		ASSERT_TRUE(ClientNet::Decode(seed, message));
		EXPECT_EQ(ClientNet::Encode(message), seed);
	}

	std::mt19937 rng(1234);
	for (int round = 0; round < 20000; ++round) {
		std::vector<uint8_t> bytes = seeds[rng() % seeds.size()];
		switch (rng() % 3) {
			case 0:
				if (!bytes.empty()) bytes.resize(rng() % bytes.size());
				break;
			case 1:
				for (int i = 0; i < 4 && !bytes.empty(); ++i) {
					bytes[rng() % bytes.size()] ^= uint8_t(1u << (rng() % 8));
				}
				break;
			default:
				bytes.push_back(uint8_t(rng()));
				break;
		}
		ClientNet::Message message;
		if (ClientNet::Decode(bytes, message)) {
			// whatever decodes encodes back to the same bytes (no slack in the format)
			EXPECT_EQ(ClientNet::Encode(message), bytes);
		}
		// and a client world never takes a broken view or event
		ClientWorld world;
		world.ApplyView(bytes, 0);
		world.ApplyEvent(bytes.data(), bytes.size());
	}
}

TEST_F(ClientLinkTest, FuzzedPartySheetsImportSafely)
{
	// the client imports a party member's CHR from the detail channel (ClientPresenter): the
	// importer must survive whatever bytes a server sends
	Server server;
	Start(server);
	server.HostTick();
	Valhalla::DetailAssembler assembler;
	std::vector<uint8_t> chr;
	for (const Valhalla::OutEvent& event : server.Events()) {
		Valhalla::EventData decoded;
		if (!Valhalla::DecodeEvent(event.bytes.data(), event.bytes.size(), decoded)) continue;
		Valhalla::DetailBlob blob;
		if (decoded.type != Valhalla::EventType::Detail || !assembler.Add(decoded, blob)) continue;
		Valhalla::ActorDetail detail;
		if (blob.kind == uint8_t(Valhalla::DetailKind::PartyMember) && Valhalla::DecodeActorDetail(blob.bytes, detail)) {
			chr = detail.chr;
			break;
		}
	}
	ASSERT_FALSE(chr.empty());

	const auto import = [](const std::vector<uint8_t>& bytes) {
		auto am = GetImporter<ActorMgr>(IE_CRE_CLASS_ID);
		if (!am || bytes.empty()) return;
		void* buffer = malloc(bytes.size());
		memcpy(buffer, bytes.data(), bytes.size());
		if (!am->Open(new MemoryStream("fuzz", buffer, strpos_t(bytes.size())))) return;
		delete am->GetActor(1);
	};
	import(chr);

	std::mt19937 rng(77);
	for (int round = 0; round < 3000; ++round) {
		std::vector<uint8_t> bytes = chr;
		switch (rng() % 3) {
			case 0:
				bytes.resize(rng() % bytes.size());
				break;
			case 1:
				// counts and offsets live in the headers: hit them more often
				for (int i = 0; i < 6; ++i) {
					const size_t at = rng() % 2 ? rng() % std::min<size_t>(bytes.size(), 0x300) : rng() % bytes.size();
					bytes[at] = uint8_t(rng());
				}
				break;
			default:
				for (int i = 0; i < 64; ++i) {
					bytes[rng() % bytes.size()] ^= uint8_t(1u << (rng() % 8));
				}
				break;
		}
		import(bytes);
	}
}
// the dialogue state event, container and store details and the store's STO are untrusted
// network data too: whatever bytes arrive, the decoders and the importer stay in bounds
TEST_F(ClientLinkTest, FuzzedDialoguesContainersAndStoresDecodeSafely)
{
	Server server;
	Start(server);
	server.GetGame()->locals[ieVariable("SeenBlockade")] = 1;
	const ieDword pc0 = PC(server, 0);
	const Actor* riddler = server.GetGame()->GetCurrentArea()->GetActor(ieVariable("riddler"), 0);
	ASSERT_NE(riddler, nullptr);
	const ieDword boxID = server.GetGame()->GetCurrentArea()->GetTileMap()->GetContainer(size_t(0))->GetGlobalID();
	{
		// the store test's STO, a smaller one
		Store store;
		memset(store.unknown, 0, sizeof(store.unknown));
		memset(store.unknown2, 0, sizeof(store.unknown2));
		memset(store.unknown3, 0, sizeof(store.unknown3));
		store.version = STOVersion::V1_0;
		store.Type = StoreType::Store;
		store.RoomPrices.fill(0);
		auto* item = new STOItem();
		memset(item->unknown2, 0, sizeof(item->unknown2));
		item->ItemResRef = ResRef("ruby");
		item->AmountInStock = 2;
		store.items.push_back(item);
		auto sm = MakePluginHolder<StoreMgr>(IE_STO_CLASS_ID);
		ASSERT_TRUE(sm);
		std::unique_ptr<DataStream> out { core->GetCache().Create("clifuzz.sto") };
		ASSERT_TRUE(out);
		ASSERT_TRUE(sm->PutStore(out.get(), &store));
	}

	std::vector<uint8_t> dialogueState, containerEvent, storeEvent;
	Valhalla::DetailAssembler assembler;
	bool talked = false;
	for (unsigned int tick = 1; tick <= 400 && dialogueState.empty(); ++tick) {
		std::vector<Command> cmds;
		if (tick == 2) {
			Command unpause(CommandVerb::Pause);
			unpause.ints[1] = PF_QUIET;
			cmds.push_back(unpause);
			cmds.push_back(Command::Action(pc0, "UseContainer()", CommandFlag::ClickTrigger | CommandFlag::OpenContainer, boxID));
		}
		if (!containerEvent.empty() && !talked) {
			// the container's detail is in: on to the riddler
			talked = true;
			cmds.push_back(Command(CommandVerb::LeaveContainer));
			cmds.push_back(Command::Action(pc0, "NIDSpecial1()", CommandFlag::ClearModal | CommandFlag::DialogTarget, riddler->GetGlobalID()));
		}
		if (!cmds.empty()) {
			const std::vector<uint8_t> bytes = SerializeCommands(cmds);
			server.Submit(0, bytes.data(), bytes.size());
		}
		if (tick == 5) {
			ASSERT_NE(core->SetCurrentStore(ResRef("clifuzz"), 0), nullptr);
		}
		server.HostTick();
		for (const Valhalla::OutEvent& event : server.Events()) {
			Valhalla::EventData decoded;
			if (!Valhalla::DecodeEvent(event.bytes.data(), event.bytes.size(), decoded)) continue;
			if (decoded.type == Valhalla::EventType::DialogState && !decoded.choiceRefs.empty() && dialogueState.empty()) {
				dialogueState = event.bytes;
			}
			Valhalla::DetailBlob blob;
			if (decoded.type != Valhalla::EventType::Detail || !assembler.Add(decoded, blob)) continue;
			// single-chunk ones are the easiest to mutate whole
			if (blob.kind == uint8_t(Valhalla::DetailKind::Container) && blob.bytes.size() > 30 && containerEvent.empty()) containerEvent = event.bytes;
			if (blob.kind == uint8_t(Valhalla::DetailKind::Store) && blob.bytes.size() > 20 && storeEvent.empty() && decoded.payload.size() == blob.bytes.size()) {
				storeEvent = event.bytes;
			}
		}
	}
	if (core->GetCurrentStore()) core->CloseCurrentStore();
	ASSERT_FALSE(dialogueState.empty());
	ASSERT_FALSE(containerEvent.empty());
	ASSERT_FALSE(storeEvent.empty());

	const auto importStore = [](const Valhalla::StoreDetail& detail) {
		auto sm = MakePluginHolder<StoreMgr>(IE_STO_CLASS_ID);
		if (!sm || detail.sto.empty()) return;
		void* buffer = malloc(detail.sto.size());
		memcpy(buffer, detail.sto.data(), detail.sto.size());
		if (!sm->Open(new MemoryStream("fuzz", buffer, strpos_t(detail.sto.size())))) return;
		std::unique_ptr<Store> copy(sm->GetStore(new Store()));
	};
	std::mt19937 rng(0xD1A1);
	for (int round = 0; round < 9000; ++round) {
		const int which = round % 3;
		std::vector<uint8_t> bytes = which == 0 ? dialogueState : (which == 1 ? containerEvent : storeEvent);
		switch ((round / 3) % 4) {
			case 0:
				for (int flips = 1 + int(rng() % 4); flips > 0; --flips) {
					bytes[rng() % bytes.size()] ^= uint8_t(1u << (rng() % 8));
				}
				break;
			case 1:
				bytes.resize(rng() % bytes.size());
				break;
			case 2:
				for (int i = 0; i < 4; ++i) {
					bytes[rng() % bytes.size()] = 0xFF;
				}
				break;
			default:
				bytes.resize(rng() % 1024);
				for (uint8_t& b : bytes) {
					b = uint8_t(rng());
				}
				if (!bytes.empty()) bytes[0] = which == 0 ? uint8_t(Valhalla::EventType::DialogState) : uint8_t(Valhalla::EventType::Detail);
				break;
		}
		Valhalla::EventData decoded;
		if (!Valhalla::DecodeEvent(bytes.data(), bytes.size(), decoded)) continue;
		if (decoded.type == Valhalla::EventType::DialogState) {
			EXPECT_EQ(decoded.choices.size(), decoded.choiceRefs.size());
			EXPECT_LE(decoded.button, 2);
			continue;
		}
		if (decoded.type != Valhalla::EventType::Detail) continue;
		Valhalla::DetailAssembler fresh;
		Valhalla::DetailBlob blob;
		if (!fresh.Add(decoded, blob)) continue;
		Valhalla::ContainerDetail box;
		if (Valhalla::DecodeContainerDetail(blob.bytes, box)) {
			EXPECT_LE(box.items.size() * Valhalla::ContainerItemSize, blob.bytes.size());
		}
		Valhalla::StoreDetail store;
		if (Valhalla::DecodeStoreDetail(blob.bytes, store)) {
			EXPECT_LE(store.sto.size(), blob.bytes.size());
			importStore(store);
		}
	}
	// and the STO itself, mutated inside a well-formed detail
	Valhalla::EventData original;
	ASSERT_TRUE(Valhalla::DecodeEvent(storeEvent.data(), storeEvent.size(), original));
	Valhalla::DetailBlob blob;
	ASSERT_TRUE(Valhalla::DetailAssembler().Add(original, blob));
	Valhalla::StoreDetail detail;
	ASSERT_TRUE(Valhalla::DecodeStoreDetail(blob.bytes, detail));
	const std::vector<uint8_t> sto = detail.sto;
	for (int round = 0; round < 3000; ++round) {
		detail.sto = sto;
		if (rng() % 3 == 0) {
			detail.sto.resize(rng() % sto.size());
		} else {
			for (int i = 0; i < 6; ++i) {
				detail.sto[rng() % detail.sto.size()] = uint8_t(rng());
			}
		}
		importStore(detail);
	}
}
}
