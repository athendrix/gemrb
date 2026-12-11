// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Player commands (fork/ARCHITECTURE.md, stage S3): serialisation, queue order, and that the
// GUI changes the game only through commands applied at their tick.

#include "../../core/Command.h"

#include <gtest/gtest.h>

namespace GemRB {

static Command FullCommand()
{
	Command cmd = Command::Action(7, "MoveToPoint([1200.950])", CommandFlag::Append | CommandFlag::Point, 42);
	cmd.tick = 123456;
	cmd.seat = 3;
	cmd.sequence = 999;
	cmd.actors.push_back(0xFFFFFFFFu);
	cmd.point = Point(-5, 70000);
	cmd.ints = { -1, 0, INT32_MAX, INT32_MIN };
	cmd.resref = ResRef("SPWI112");
	return cmd;
}

TEST(Command, RoundTrips)
{
	std::vector<Command> cmds;
	cmds.push_back(FullCommand());
	cmds.emplace_back(CommandVerb::Pause); // everything optional left out
	Command dialog(CommandVerb::DialogChoose);
	dialog.ints[0] = -1;
	dialog.tick = 1;
	cmds.push_back(dialog);

	for (const Command& cmd : cmds) {
		std::vector<uint8_t> bytes;
		SerializeCommand(cmd, bytes);
		size_t offset = 0;
		Command back;
		ASSERT_TRUE(DeserializeCommand(bytes, offset, back)) << cmd.dump();
		EXPECT_EQ(offset, bytes.size());
		EXPECT_EQ(back, cmd) << back.dump() << " vs " << cmd.dump();
	}

	std::vector<Command> back;
	ASSERT_TRUE(DeserializeCommands(SerializeCommands(cmds), back));
	EXPECT_EQ(back, cmds);

	// compact: an empty command is the verb, seat, tick, sequence and mask
	std::vector<uint8_t> small;
	SerializeCommand(Command(CommandVerb::Pause), small);
	EXPECT_EQ(small.size(), 5u);
}

TEST(Command, RejectsMalformedInput)
{
	std::vector<uint8_t> bytes;
	SerializeCommand(FullCommand(), bytes);
	// every truncation fails and leaves the offset alone
	for (size_t length = 0; length < bytes.size(); ++length) {
		std::vector<uint8_t> cut(bytes.begin(), bytes.begin() + length);
		size_t offset = 0;
		Command cmd;
		EXPECT_FALSE(DeserializeCommand(cut, offset, cmd)) << length;
		EXPECT_EQ(offset, 0u);
	}

	auto rejects = [](std::vector<uint8_t> in) {
		size_t offset = 0;
		Command cmd;
		return !DeserializeCommand(in, offset, cmd);
	};
	EXPECT_TRUE(rejects({ 0, 0, 0, 0, 0 })); // verb None
	EXPECT_TRUE(rejects({ uint8_t(CommandVerb::Count), 0, 0, 0, 0 })); // unknown verb
	EXPECT_TRUE(rejects({ 1, 0, 0, 0, 0x80, 0x08 })); // unknown field in the mask
	EXPECT_TRUE(rejects({ 1, 0, 0, 0, 1, 0 })); // no actors in an actor list
	EXPECT_TRUE(rejects({ 1, 0, 0, 0, 1, 0x81, 0x04 })); // 513 actors
	EXPECT_TRUE(rejects({ 1, 0, 0, 0, 4, 0xFF, 0xFF, 0x03 })); // a text longer than the input
	EXPECT_TRUE(rejects({ 1, 0, 0x80, 0x80, 0x80, 0x80, 0x10, 0, 0 })); // tick beyond 32 bits
	EXPECT_TRUE(rejects({ 1, 0, 0, 0, 0x10, 0x80, 0x80, 0x80, 0x80, 0x10 })); // int beyond 32 bits

	std::vector<uint8_t> list = SerializeCommands({ FullCommand() });
	std::vector<Command> cmds;
	list.push_back(0); // trailing garbage
	EXPECT_FALSE(DeserializeCommands(list, cmds));
	EXPECT_FALSE(DeserializeCommands({ 0xFF, 0xFF, 0xFF, 0xFF, 0x0F }, cmds)); // absurd count
	EXPECT_TRUE(cmds.empty());
}

TEST(CommandQueue, OrdersByTickSeatAndSequence)
{
	CommandQueue queue;
	queue.inputDelay = 2;
	const Command& first = queue.Submit(Command(CommandVerb::Pause), 10);
	EXPECT_EQ(first.tick, 12u);
	EXPECT_EQ(first.seat, 0);
	EXPECT_EQ(first.sequence, 0u);
	EXPECT_EQ(queue.Submit(Command(CommandVerb::Pause), 10).sequence, 1u);

	auto stamped = [](uint32_t tick, uint8_t seat, uint32_t sequence) {
		Command cmd(CommandVerb::Stop);
		cmd.tick = tick;
		cmd.seat = seat;
		cmd.sequence = sequence;
		return cmd;
	};
	queue.Insert(stamped(12, 1, 0)); // a peer's, same tick: after seat 0
	queue.Insert(stamped(11, 5, 7)); // an earlier tick first, whatever the seat
	queue.Insert(stamped(12, 0, 5));
	queue.Insert(stamped(12, 0, 2));

	std::vector<std::tuple<uint32_t, uint8_t, uint32_t>> order;
	for (const Command& cmd : queue.PendingCommands()) {
		order.emplace_back(cmd.tick, cmd.seat, cmd.sequence);
	}
	using T = std::tuple<uint32_t, uint8_t, uint32_t>;
	EXPECT_EQ(order, (std::vector<T> { T(11, 5, 7), T(12, 0, 0), T(12, 0, 1), T(12, 0, 2), T(12, 0, 5), T(12, 1, 0) }));
	// the local sequence continues after what was inserted for the seat
	EXPECT_EQ(queue.Submit(Command(CommandVerb::Pause), 10).sequence, 6u);
}

}

// FIXME: remove once fixed, this is excluding non-linux build bots (as the other live tests)
#if defined(USE_OPENGL_BACKEND) || (!defined(__APPLE__) && !defined(WIN32))

	#include "DeterminismHarness.h"

	#include "../../core/CommandVerbs.h"
	#include "../../core/Determinism.h"
	#include "../../core/GUI/GameControl.h"
	#include "../../core/GameScript/GSUtils.h"
	#include "../../core/Spellbook.h"
	#include "../../includes/ie_stats.h"

namespace GemRB {

class CommandTest : public LiveGameTest {
public:
	static void SetUpTestSuite()
	{
		LiveGameTest::SetUpTestSuite();
		core->SetDeterministicMode(true, Determinism::DefaultSeed);
	}

	static void TearDownTestSuite()
	{
		SimulationWriteGuard::Arm(false);
		core->SetDeterministicMode(false, Determinism::DefaultSeed);
		LiveGameTest::TearDownTestSuite();
	}

	void TearDown() override
	{
		SimulationWriteGuard::Arm(false);
		SimulationWriteGuard::ResetViolations();
	}

	static Actor* FirstNonParty(const Game* game)
	{
		for (Actor* actor : game->GetCurrentArea()->GetAllActors()) {
			if (!actor->InParty) return actor;
		}
		return nullptr;
	}

	/**
	 * The player clicks between ticks, through the GameControl paths: moves (one with a
	 * formation of both), an attack, a stop, pausing and unpausing.
	 */
	static DeterminismHarness::Scenario ClickScenario()
	{
		DeterminismHarness::Scenario scenario;
		scenario.ticks = 120;
		scenario.checkpointEvery = 1;
		scenario.verifyBetweenTicks = true;
		scenario.setup = [](Game*) {
			SimulationWriteGuard::ResetViolations();
			SimulationWriteGuard::Arm(true);
		};
		scenario.input = [](Game* game, unsigned int tick) {
			GameControl* gc = core->GetGameControl();
			Actor* pc0 = game->GetPC(0, false);
			Actor* pc1 = game->GetPC(1, false);
			switch (tick) {
				case 3:
					gc->CreateMovement(pc0, Point(1200, 950), false);
					break;
				case 10:
					gc->CreateMovement(pc1, Point(700, 800), false);
					gc->CreateMovement(pc1, Point(760, 860), true); // a waypoint
					break;
				case 30:
					if (Actor* victim = FirstNonParty(game)) {
						gc->TryToAttack(pc0, victim);
					}
					break;
				case 50:
					core->TogglePause();
					break;
				case 60:
					core->TogglePause();
					break;
				case 70:
					{
						Command stop(CommandVerb::Stop);
						stop.actors.push_back(pc0->GetGlobalID());
						game->SubmitCommand(std::move(stop));
						break;
					}
				case 80:
					gc->CreateMovement(pc0, Point(900, 760), false);
					break;
				default:
					break;
			}
		};
		return scenario;
	}
};

// a click changes nothing until the tick it is stamped with, then it is in effect
TEST_F(CommandTest, ClicksApplyAtTheirTick)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	GameControl* gc = core->GetGameControl();
	ASSERT_NE(gc, nullptr);
	Actor* pc = game->GetPC(0, false);
	DeterminismHarness::Tick(game);

	SimulationWriteGuard::ResetViolations();
	SimulationWriteGuard::Arm(true);
	const uint64_t before = ComputeStateHash(*game);
	const Point goal(1200, 950);
	gc->CreateMovement(pc, goal, false);
	ASSERT_EQ(game->GetCommandQueue().Pending(), 1u);
	const Command& cmd = game->GetCommandQueue().PendingCommands().front();
	EXPECT_EQ(cmd.verb, CommandVerb::Action);
	EXPECT_EQ(cmd.tick, game->RealTime);
	EXPECT_EQ(cmd.actors, std::vector<ieDword> { pc->GetGlobalID() });
	EXPECT_EQ(cmd.text, "MoveToPoint([1200.950])");

	// any number of frames: still nothing
	for (int frame = 0; frame < 5; ++frame) {
		DeterminismHarness::PresentFrame(game);
	}
	EXPECT_EQ(ComputeStateHash(*game), before);
	EXPECT_NE(pc->Destination, goal);

	DeterminismHarness::Tick(game);
	EXPECT_EQ(game->GetCommandQueue().Pending(), 0u);
	EXPECT_EQ(pc->Destination, goal);
	EXPECT_NE(ComputeStateHash(*game), before);
	EXPECT_EQ(SimulationWriteGuard::Violations(), 0u);

	// with an input delay (netplay), it waits that many more ticks
	game->GetCommandQueue().inputDelay = 3;
	core->TogglePause();
	EXPECT_FALSE(game->IsPaused());
	EXPECT_TRUE(core->IsPauseRequested());
	for (int i = 0; i < 3; ++i) {
		game->SimulationTick();
		EXPECT_FALSE(game->IsPaused()) << i;
	}
	game->SimulationTick();
	EXPECT_TRUE(game->IsPaused());
	game->GetCommandQueue().inputDelay = 0;
	EXPECT_EQ(SimulationWriteGuard::Violations(), 0u);
}

// the guard sees a write made outside a tick
TEST_F(CommandTest, WriteGuardCatchesDirectWrites)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	Actor* pc = game->GetPC(0, false);
	SimulationWriteGuard::ResetViolations();
	SimulationWriteGuard::Arm(true);
	pc->AddAction(GenerateAction("NoAction()"));
	EXPECT_EQ(SimulationWriteGuard::Violations(), 1u);
	{
		SimulationWriteGuard::Scope window;
		pc->ClearActions();
	}
	EXPECT_EQ(SimulationWriteGuard::Violations(), 1u);
}

// GUI input between ticks only queues commands: the state never changes between two ticks, no
// write happens outside one, and the outcome is the same however many frames are drawn
TEST_F(CommandTest, ClicksTakeEffectAtTheirTickAtAnyFrameRate)
{
	auto scenario = ClickScenario();
	const auto headless = DeterminismHarness::Run(scenario);
	ASSERT_FALSE(headless.empty());
	EXPECT_EQ(SimulationWriteGuard::Violations(), 0u);
	EXPECT_NE(headless.front().hash, headless.back().hash);

	for (unsigned int frames : { 1u, 4u }) {
		scenario.framesPerTick = frames;
		const auto drawn = DeterminismHarness::Run(scenario);
		EXPECT_TRUE(DeterminismHarness::SameRuns(headless, drawn)) << frames << " frames per tick";
		EXPECT_EQ(SimulationWriteGuard::Violations(), 0u);
	}
}

// record → replay: the commands applied in a run, sent through their binary form and applied
// to a fresh load, give the same hash at every tick boundary
TEST_F(CommandTest, RecordedCommandsReplay)
{
	auto scenario = ClickScenario();
	std::vector<Command> recorded;
	scenario.record = &recorded;
	scenario.framesPerTick = 1;
	const auto original = DeterminismHarness::Run(scenario);
	ASSERT_FALSE(original.empty());
	// 7 clicks (a formation move is one command per actor) and the stop; the harness' unpause
	// commands come on top
	size_t players = 0;
	for (const Command& cmd : recorded) {
		if (cmd.seat != 255) ++players;
	}
	EXPECT_EQ(players, 8u);

	std::vector<Command> wire;
	ASSERT_TRUE(DeserializeCommands(SerializeCommands(recorded), wire));
	ASSERT_EQ(wire, recorded);

	DeterminismHarness::Scenario replay;
	replay.ticks = scenario.ticks;
	replay.checkpointEvery = 1;
	replay.verifyBetweenTicks = true;
	replay.replay = wire;
	const auto replayed = DeterminismHarness::Run(replay);
	EXPECT_TRUE(DeterminismHarness::SameRuns(original, replayed));

	// not vacuous: without the commands the run differs
	replay.replay.clear();
	const auto idle = DeterminismHarness::Run(replay);
	EXPECT_NE(original.back().hash, idle.back().hash);
}

// --- S3 completion: inventory, spellbook, rest, store-free verbs, peers ----------------------

namespace {
	// the GUI slot (GemRB numbering) of the first backpack slot holding resref, -1 if none
	int GUISlotOf(const Actor* actor, const ResRef& resref)
	{
		for (size_t i = 0; i <= core->GetInventorySize(); ++i) {
			const CREItem* item = actor->inventory.GetSlotItem(core->QuerySlot(unsigned(i)));
			if (item && item->ItemResRef == resref && (core->QuerySlotType(core->QuerySlot(unsigned(i))) & SLOT_INVENTORY)) {
				return int(i);
			}
		}
		return -1;
	}

	int CountItems(const Actor* actor, const ResRef& resref)
	{
		int count = 0;
		for (int i = 0; i < actor->inventory.GetSlotCount(); ++i) {
			const CREItem* item = actor->inventory.GetSlotItem(unsigned(i));
			if (item && item->ItemResRef == resref) ++count;
		}
		return count;
	}

	Command PCCommand(CommandVerb verb, const Actor* actor, int32_t i0 = 0, int32_t i1 = 0, int32_t i2 = 0, int32_t i3 = 0)
	{
		Command cmd(verb);
		cmd.actors.push_back(actor->GetGlobalID());
		cmd.ints = { i0, i1, i2, i3 };
		return cmd;
	}

	const ResRef Ruby("ruby");
	const ResRef Detect("detect");
}

class CommandVerbsTest : public CommandTest {
public:
	/**
	 * The GUI-synchronous verbs, run as the GUI runs them (Game::RunCommand) between ticks:
	 * an item passed from one party member to the other, dropped on the ground and taken back
	 * from the pile, a spell learnt, memorised, unmemorised and forgotten, a level-up style
	 * batch of stat changes, gold, a variable, a map note, then a rest.
	 */
	static DeterminismHarness::Scenario VerbScenario(bool networked)
	{
		DeterminismHarness::Scenario scenario;
		scenario.ticks = 40;
		scenario.checkpointEvery = 1;
		scenario.setup = [networked](Game* game) {
			// the demo has no items in the party's packs: give the first protagonist a ruby
			Actor* pc0 = game->GetPC(0, false);
			auto* item = new CREItem();
			ASSERT_TRUE(CreateItemCore(item, Ruby, 1, 0, 0));
			ASSERT_EQ(pc0->inventory.AddSlotItem(item, SLOT_ONLYINVENTORY), ASI_SUCCESS);
			// close enough to hand items over (MAX_DRAGGING_DISTANCE)
			game->GetPC(1, false)->SetPosition(pc0->Pos + Point(40, 0), true);
			game->GetCommandQueue().networked = networked;
			SimulationWriteGuard::ResetViolations();
			SimulationWriteGuard::Arm(true);
		};
		scenario.input = [](Game* game, unsigned int tick) {
			Actor* pc0 = game->GetPC(0, false);
			Actor* pc1 = game->GetPC(1, false);
			switch (tick) {
				case 2:
					game->RunCommand(PCCommand(CommandVerb::PickUpItem, pc0, GUISlotOf(pc0, Ruby)));
					break;
				case 3:
					{
						Command drop = PCCommand(CommandVerb::DropItem, pc1, -3);
						drop.target = pc0->GetGlobalID();
						game->RunCommand(std::move(drop));
						break;
					}
				case 5:
					game->RunCommand(PCCommand(CommandVerb::PickUpItem, pc1, GUISlotOf(pc1, Ruby)));
					game->RunCommand(PCCommand(CommandVerb::DropItem, pc1, -2)); // the ground
					break;
				case 7:
					game->RunCommand(PCCommand(CommandVerb::ContainerItem, pc1, 0, 1)); // take it back
					break;
				case 9:
					{
						Command learn = PCCommand(CommandVerb::LearnSpell, pc0, 0, -1, -1);
						learn.resref = Detect;
						game->RunCommand(std::move(learn));
						break;
					}
				case 10:
					{
						// the first known spell of any book
						const Spellbook& book = pc0->spellbook;
						for (int type = 0; type < book.GetTypes(); ++type) {
							for (unsigned int level = 0; level < book.GetSpellLevelCount(type); ++level) {
								if (book.GetKnownSpellsCount(type, level)) {
									game->RunCommand(PCCommand(CommandVerb::MemorizeSpell, pc0, type, int(level), 0, 1));
									game->RunCommand(PCCommand(CommandVerb::MemorizeSpell, pc0, type, int(level), 0, 0));
									return;
								}
							}
						}
						break;
					}
				case 12:
					{
						const Spellbook& book = pc0->spellbook;
						for (int type = 0; type < book.GetTypes(); ++type) {
							for (unsigned int level = 0; level < book.GetSpellLevelCount(type); ++level) {
								if (book.GetMemorizedSpellsCount(type, level, false)) {
									game->RunCommand(PCCommand(CommandVerb::UnmemorizeSpell, pc0, type, int(level), 0));
									return;
								}
							}
						}
						break;
					}
				case 14:
					{
						Command forget = PCCommand(CommandVerb::RemoveSpell, pc0);
						forget.resref = Detect;
						game->RunCommand(std::move(forget));
						break;
					}
				case 16:
					{
						// a level-up: the stat changes as one composite command
						std::vector<Command> parts;
						parts.push_back(PCCommand(CommandVerb::SetStat, pc0, IE_STR, 18));
						parts.push_back(PCCommand(CommandVerb::SetStat, pc0, IE_LEVEL, 2));
						parts.push_back(PCCommand(CommandVerb::SetStat, pc0, IE_ARMORCLASS, 5));
						Command batch(CommandVerb::Batch);
						batch.actors.push_back(pc0->GetGlobalID());
						std::vector<uint8_t> bytes = SerializeCommands(parts);
						batch.text.assign(bytes.begin(), bytes.end());
						game->RunCommand(std::move(batch));
						break;
					}
				case 18:
					{
						Command gold(CommandVerb::PartyGold);
						gold.ints = { 250, 0, 0, 0 };
						game->RunCommand(std::move(gold));
						Command var(CommandVerb::SetVariable);
						var.text = "GLOBAL:APPEARANCE";
						var.ints[0] = 2;
						game->RunCommand(std::move(var));
						Command note = PCCommand(CommandVerb::MapNote, pc0, 1);
						note.point = Point(300, 300);
						note.text = "a note";
						game->RunCommand(std::move(note));
						break;
					}
				case 20:
					{
						// rest without the checks (the demo has hostiles around)
						Command rest(CommandVerb::Rest);
						rest.ints = { 0, 0, 1, 0 };
						game->RunCommand(std::move(rest));
						break;
					}
				case 22:
					{
						// the inventory's identification, the spellbook's scribed scroll gone, the
						// record screen's sound set and AI script
						const int slot = int(core->QuerySlot(unsigned(GUISlotOf(pc1, Ruby))));
						game->RunCommand(PCCommand(CommandVerb::InventoryItem, pc1, slot, IE_INV_ITEM_IDENTIFIED, int32_t(BitOp::OR), 0));
						game->RunCommand(PCCommand(CommandVerb::InventoryItem, pc1, slot, 0, 0, 1));
						Command sound = PCCommand(CommandVerb::PlayerSetting, pc0, 1);
						sound.text = "fighter";
						game->RunCommand(std::move(sound));
						game->RunCommand(PCCommand(CommandVerb::PlayerSetting, pc0, 0, SCR_CLASS));
						break;
					}
				default:
					break;
			}
		};
		return scenario;
	}
};

// the verbs do what they say (checked on the local run)
TEST_F(CommandVerbsTest, VerbsChangeTheGame)
{
	auto scenario = VerbScenario(false);
	bool pickedUp = false;
	bool passed = false;
	bool onGround = false;
	bool learnt = false;
	bool memorised = false;
	ieDword gold = 0;
	int rubies0 = 0; // the protagonists carry rubies of their own
	int rubies1 = 0;
	auto check = [&](unsigned int tick) {
		Game* game = core->GetGame();
		const Actor* pc0 = game->GetPC(0, false);
		const Actor* pc1 = game->GetPC(1, false);
		switch (tick) {
			case 2: // after the tick, before the input
				rubies0 = CountItems(pc0, Ruby);
				rubies1 = CountItems(pc1, Ruby);
				break;
			case 3:
				pickedUp = game->GetHeldItem(0) && CountItems(pc0, Ruby) == rubies0 - 1;
				break;
			case 5:
				passed = !game->GetHeldItem(0) && CountItems(pc1, Ruby) == rubies1 + 1;
				EXPECT_EQ(CountItems(pc1, Ruby), rubies1 + 1);
				EXPECT_EQ(CountItems(pc0, Ruby), rubies0 - 1);
				EXPECT_EQ(game->GetHeldItem(0), nullptr);
				break;
			case 7:
				onGround = CountItems(pc1, Ruby) == rubies1 && !game->GetHeldItem(0);
				EXPECT_EQ(CountItems(pc1, Ruby), rubies1);
				EXPECT_EQ(game->GetHeldItem(0), nullptr);
				break;
			case 10:
				learnt = pc0->spellbook.KnowSpell(Detect);
				break;
			case 12:
				memorised = pc0->spellbook.GetMemorizedSpellsCount(Detect, -1, false) == 2;
				break;
			case 18:
				gold = game->PartyGold;
				break;
			default:
				break;
		}
	};
	DeterminismHarness::Run(scenario, check);
	Game* game = core->GetGame();
	const Actor* pc0 = game->GetPC(0, false);
	const Actor* pc1 = game->GetPC(1, false);
	EXPECT_TRUE(pickedUp);
	EXPECT_TRUE(passed);
	EXPECT_TRUE(onGround);
	EXPECT_EQ(CountItems(pc1, Ruby), rubies1); // taken back from the pile, then one destroyed
	EXPECT_TRUE(learnt);
	EXPECT_TRUE(memorised);
	EXPECT_FALSE(pc0->spellbook.KnowSpell(Detect));
	EXPECT_EQ(pc0->GetBase(IE_STR), 18u);
	EXPECT_EQ(pc0->GetBase(IE_LEVEL), 2u);
	EXPECT_EQ(game->PartyGold, gold + 250);
	EXPECT_EQ(CheckVariable(game, "APPEARANCE", "GLOBAL"), 2u);
	EXPECT_EQ(SimulationWriteGuard::Violations(), 0u);
}

// locally the verbs apply at once between ticks; networked they are queued for the tick: the
// state at every tick boundary is the same, no write happens outside a tick, the queued run
// does not change the state between ticks, and the recorded commands replay to the same hashes
TEST_F(CommandVerbsTest, LocalAndQueuedVerbsReplayAlike)
{
	auto local = VerbScenario(false);
	std::vector<Command> recorded;
	local.record = &recorded;
	const auto atOnce = DeterminismHarness::Run(local);
	ASSERT_FALSE(atOnce.empty());
	EXPECT_EQ(SimulationWriteGuard::Violations(), 0u);

	auto networked = VerbScenario(true);
	networked.verifyBetweenTicks = true;
	networked.framesPerTick = 1;
	const auto queued = DeterminismHarness::Run(networked);
	EXPECT_TRUE(DeterminismHarness::SameRuns(atOnce, queued));
	EXPECT_EQ(SimulationWriteGuard::Violations(), 0u);

	std::vector<Command> wire;
	ASSERT_TRUE(DeserializeCommands(SerializeCommands(recorded), wire));
	ASSERT_EQ(wire, recorded);
	size_t verbs = 0;
	for (const Command& cmd : recorded) {
		if (cmd.verb >= CommandVerb::PickUpItem) ++verbs;
	}
	EXPECT_EQ(verbs, 19u); // including tick 22: InventoryItem x2, PlayerSetting x2

	DeterminismHarness::Scenario replay;
	replay.ticks = local.ticks;
	replay.checkpointEvery = 1;
	replay.verifyBetweenTicks = true;
	replay.setup = [](Game* game) {
		Actor* pc0 = game->GetPC(0, false);
		auto* item = new CREItem();
		ASSERT_TRUE(CreateItemCore(item, Ruby, 1, 0, 0));
		pc0->inventory.AddSlotItem(item, SLOT_ONLYINVENTORY);
		game->GetPC(1, false)->SetPosition(pc0->Pos + Point(40, 0), true);
	};
	replay.replay = wire;
	const auto replayed = DeterminismHarness::Run(replay);
	EXPECT_TRUE(DeterminismHarness::SameRuns(atOnce, replayed));
}

// a networked GUI gets a prediction from the same checks the command runs
TEST_F(CommandVerbsTest, NetworkedResultsArePredicted)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	Actor* pc0 = game->GetPC(0, false);
	DeterminismHarness::Tick(game);
	game->GetCommandQueue().networked = true;

	Command learn = PCCommand(CommandVerb::LearnSpell, pc0, 0, -1, -1);
	learn.resref = Detect;
	EXPECT_EQ(game->RunCommand(learn), LSR_OK);
	EXPECT_FALSE(pc0->spellbook.KnowSpell(Detect)); // not yet
	EXPECT_EQ(PredictCommand(*game, PCCommand(CommandVerb::MemorizeSpell, pc0, 0, 0, 0)), 0); // nothing known
	EXPECT_EQ(PredictCommand(*game, PCCommand(CommandVerb::DropItem, pc0, -3)), ASI_FAILED); // nothing held
	DeterminismHarness::Tick(game);
	EXPECT_TRUE(pc0->spellbook.KnowSpell(Detect));
	// learning it again: the prediction is what applying answers
	const int predicted = PredictCommand(*game, learn);
	int value = -1;
	ApplyCommand(*game, learn, &value);
	EXPECT_EQ(predicted, value);
}

// commands from a non-host seat: only what the GUI generates, with valid arguments
TEST_F(CommandVerbsTest, PeerCommandsAreChecked)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	DeterminismHarness::Tick(game);
	Actor* pc0 = game->GetPC(0, false);
	const Actor* stranger = FirstNonParty(game);
	ASSERT_NE(stranger, nullptr);
	const uint64_t before = ComputeStateHash(*game);

	auto peer = [](Command cmd) {
		cmd.seat = 1;
		return cmd;
	};
	auto action = [&](std::string text, ieDword target = 0) {
		return peer(Command::Action(pc0->GetGlobalID(), std::move(text), 0, target));
	};
	auto script = [&](ScriptOp op, std::string text) {
		Command cmd = PCCommand(CommandVerb::Script, pc0, int32_t(op));
		cmd.text = std::move(text);
		return peer(cmd);
	};

	std::vector<std::pair<const char*, Command>> malicious;
	malicious.emplace_back("unlisted action", action("Kill(Myself)"));
	malicious.emplace_back("override", action("ActionOverride(Player2,Kill(Myself))"));
	malicious.emplace_back("xp", action("AddXPObject(Player1,1000000)"));
	malicious.emplace_back("nested object", action("Attack(NearestEnemyOf(Myself))"));
	malicious.emplace_back("point outside", action("MoveToPoint([99999.99999])"));
	malicious.emplace_back("negative point", action("MoveToPoint([-5.-5])"));
	malicious.emplace_back("unknown spell", action("SpellPoint(\"SPWI112\",[300.300])"));
	malicious.emplace_back("missing target", action("NIDSpecial3()", 0xDEADBEEF));
	malicious.emplace_back("empty slot", action("UseItemPoint(\"\",[300.300],30)"));
	malicious.emplace_back("garbage", action("MoveToPoint(((("));
	malicious.emplace_back("too long", action("MoveToPoint([1.1])" + std::string(1000, ' ')));
	malicious.emplace_back("not ours", peer(Command::Action(stranger->GetGlobalID(), "MoveToPoint([300.300])")));
	malicious.emplace_back("console", script(ScriptOp::ExecuteString, "AddGold(100000)"));
	malicious.emplace_back("console xp", script(ScriptOp::ExecuteString, "ActionOverride(Player1,AddXPObject(Player1,1000000))"));
	malicious.emplace_back("cheat spawn", script(ScriptOp::CreateCreature, ""));
	malicious.emplace_back("cheat explore", script(ScriptOp::ExploreArea, ""));
	malicious.emplace_back("bad op", script(ScriptOp(99), ""));
	{
		Command var(CommandVerb::SetVariable);
		var.text = "GLOBAL:CHAPTER";
		var.ints[0] = 7;
		malicious.emplace_back("variable", peer(var));
	}
	{
		Command gold(CommandVerb::PartyGold);
		gold.ints[0] = 50000000;
		malicious.emplace_back("gold", peer(gold));
	}
	malicious.emplace_back("stat", peer(PCCommand(CommandVerb::SetStat, pc0, 9999, 1)));
	const int32_t wizardSlots2 = int32_t(CommandDetail::MemorizableSlotsStat | 1u << 4 | 2u); // wizard level 3
	malicious.emplace_back("too many slots", peer(PCCommand(CommandVerb::SetStat, pc0, wizardSlots2, 1000)));
	malicious.emplace_back("negative slots", peer(PCCommand(CommandVerb::SetStat, pc0, wizardSlots2, -1)));
	malicious.emplace_back("slots and more", peer(PCCommand(CommandVerb::SetStat, pc0, wizardSlots2 | 0x4000, 1)));
	{
		Command cure = PCCommand(CommandVerb::StoreItem, pc0, 0, 1, 0, 3);
		cure.resref = "nostore";
		malicious.emplace_back("cure without a store", peer(cure));
	}
	{
		Command batch(CommandVerb::Batch);
		std::vector<uint8_t> bytes = SerializeCommands({ script(ScriptOp::ExecuteString, "AddGold(100000)") });
		batch.text.assign(bytes.begin(), bytes.end());
		malicious.emplace_back("smuggled in a batch", peer(batch));
		batch.text = "\x05garbage";
		malicious.emplace_back("malformed batch", peer(batch));
	}
	malicious.emplace_back("bad spell type", peer(PCCommand(CommandVerb::MemorizeSpell, pc0, -7, 0, 0)));
	malicious.emplace_back("bad spell level", peer(PCCommand(CommandVerb::MemorizeSpell, pc0, 0, 1000, 0)));
	malicious.emplace_back("bad slot", peer(PCCommand(CommandVerb::PickUpItem, pc0, 100000)));
	malicious.emplace_back("drop without hand", peer(PCCommand(CommandVerb::DropItem, pc0, 3)));
	malicious.emplace_back("flag an empty slot", peer(PCCommand(CommandVerb::InventoryItem, pc0, 100000, IE_INV_ITEM_IDENTIFIED, int32_t(BitOp::OR), 0)));
	malicious.emplace_back("bad item operation", peer(PCCommand(CommandVerb::InventoryItem, pc0, 0, 0, 0, 7)));
	malicious.emplace_back("other script slot", peer(PCCommand(CommandVerb::PlayerSetting, pc0, 0, 0)));
	{
		Command sound = PCCommand(CommandVerb::PlayerSetting, pc0, 1);
		sound.text = "../../etc";
		malicious.emplace_back("sound set path", peer(sound));
	}
	for (int slot = 0; slot < pc0->inventory.GetSlotCount(); ++slot) {
		if (!pc0->inventory.GetSlotItem(ieDword(slot))) continue;
		malicious.emplace_back("free charges", peer(PCCommand(CommandVerb::UseItem, pc0, slot, 0, UI_NOCHARGE)));
		break;
	}

	for (const auto& entry : malicious) {
		EXPECT_FALSE(ApplyCommand(*game, entry.second)) << entry.first;
		EXPECT_EQ(ComputeStateHash(*game), before) << entry.first;
	}
	std::string reason;
	EXPECT_FALSE(CheckPeerCommand(*game, malicious[0].second, &reason));
	EXPECT_NE(reason.find("Kill"), std::string::npos) << reason;

	// what the GUI sends is accepted
	EXPECT_TRUE(CheckPeerCommand(*game, action("MoveToPoint([300.300])"), &reason)) << reason;
	EXPECT_TRUE(CheckPeerCommand(*game, action("NIDSpecial3()", stranger->GetGlobalID()), &reason)) << reason;
	EXPECT_TRUE(CheckPeerCommand(*game, script(ScriptOp::ExecuteString, "MoveToPoint([310.310])"), &reason)) << reason;
	EXPECT_TRUE(ApplyCommand(*game, action("MoveToPoint([300.300])")));
	// a level-up's spell slots (GemRB.SetMemorizableSpellsCount) are a stat command
	EXPECT_TRUE(CheckPeerCommand(*game, peer(PCCommand(CommandVerb::SetStat, pc0, wizardSlots2, 3)), &reason)) << reason;
	EXPECT_TRUE(ApplyCommand(*game, peer(PCCommand(CommandVerb::SetStat, pc0, wizardSlots2, 3))));
	EXPECT_EQ(pc0->spellbook.GetMemorizableSpellsCount(1, 2, false), 3);
	// a temple donation (GemRB.IncreaseReputation) is a store command the party pays; its
	// value is predicted. A peer donates only at a temple's window (Test_GUICommands)
	Command donate(CommandVerb::StoreItem);
	donate.ints = { 500, 0, 0, 4 };
	EXPECT_FALSE(CheckPeerCommand(*game, peer(donate), &reason));
	donate.seat = game->GetCommandQueue().hostSeat;
	game->PartyGold += 500;
	const ieDword gold = game->PartyGold;
	const int predicted = PredictCommand(*game, donate);
	int donated = -1;
	EXPECT_TRUE(ApplyCommand(*game, donate, &donated));
	EXPECT_EQ(donated, predicted);
	EXPECT_EQ(game->PartyGold, gold - 500);
	// an untargeted item use (GemRB.UseItem's TARGET_NONE, GemRB.HasSpecialItem) is on the user
	for (int slot = 0; slot < pc0->inventory.GetSlotCount(); ++slot) {
		if (!pc0->inventory.GetSlotItem(ieDword(slot))) continue;
		const Command use = peer(PCCommand(CommandVerb::UseItem, pc0, slot, 0, UI_SILENT | UI_FAKE));
		EXPECT_TRUE(CheckPeerCommand(*game, use, &reason)) << reason;
		EXPECT_EQ(PredictCommand(*game, use), 1);
		int used = -1;
		ApplyCommand(*game, use, &used); // it used to dereference a null target
		EXPECT_TRUE(used == 0 || used == 1);
		break;
	}
	// and the host may run the console
	Command console = script(ScriptOp::ExecuteString, "SetGlobal(\"S3PEER\",\"GLOBAL\",1)");
	console.seat = game->GetCommandQueue().hostSeat;
	EXPECT_TRUE(ApplyCommand(*game, console));
	DeterminismHarness::Tick(game);
	EXPECT_EQ(CheckVariable(game, "S3PEER", "GLOBAL"), 1u);
}

// the "screen" script actions and triggers see is the party's, not the local camera's
TEST_F(CommandTest, ScreenTriggersFollowTheParty)
{
	Game* game = DeterminismHarness::LoadDemoGame();
	ASSERT_NE(game, nullptr);
	Actor* pc0 = game->GetPC(0, false);
	Actor* pc1 = game->GetPC(1, false);
	pc1->SetPosition(pc0->Pos + Point(60, 20), true);
	const Map* map = pc0->GetCurrentArea();
	const Region view = PartyViewport(map);
	EXPECT_EQ(view.w, 640);
	EXPECT_EQ(view.h, 480);
	const Point mean((pc0->Pos.x + pc1->Pos.x) / 2, (pc0->Pos.y + pc1->Pos.y) / 2);
	EXPECT_EQ(view.Center(), mean);

	GameControl* gc = core->GetGameControl();
	const Actor* stranger = FirstNonParty(game);
	ASSERT_NE(stranger, nullptr);
	auto onScreen = [](Actor* who) { return GameScript::OnScreen(who, nullptr); };
	gc->MoveViewportTo(Point(0, 0), false);
	const int pcSeen = onScreen(pc0);
	const int strangerSeen = onScreen(const_cast<Actor*>(stranger));
	gc->MoveViewportTo(stranger->Pos, true);
	EXPECT_EQ(onScreen(pc0), pcSeen);
	EXPECT_EQ(onScreen(const_cast<Actor*>(stranger)), strangerSeen);
	EXPECT_EQ(pcSeen, 1);
	EXPECT_EQ(PartyViewport(map), view);
}

// which scripts run must not depend on where the local camera looks: neutral creatures used to
// skip their AI while off screen (without the START_ACTIVE feature; the demo has it), now while
// the party does not see them (the demo's riddler diverged at tick 15 before)
TEST_F(CommandTest, ScriptsDoNotDependOnTheCamera)
{
	const bool startActive = core->HasFeature(GFFlags::START_ACTIVE);
	core->ClearFeature(GFFlags::START_ACTIVE);

	auto scenario = ClickScenario();
	scenario.setup = nullptr;
	scenario.verifyBetweenTicks = false;
	scenario.ticks = 300;
	auto onParty = scenario;
	onParty.setup = [](Game* game) {
		// on the demo's neutral riddler, by the party
		core->GetGameControl()->MoveViewportTo(game->GetCurrentArea()->GetActor(ieVariable("riddler"), 0)->Pos, true);
	};
	auto elsewhere = scenario;
	elsewhere.setup = [](Game*) {
		core->GetGameControl()->MoveViewportTo(Point(0, 0), false);
	};
	auto riddlerShown = []() {
		const Actor* riddler = core->GetGame()->GetCurrentArea()->GetActor(ieVariable("riddler"), 0);
		return riddler && core->GetGameControl()->Viewport().PointInside(riddler->Pos);
	};
	const auto a = DeterminismHarness::Run(onParty);
	EXPECT_TRUE(riddlerShown());
	const auto b = DeterminismHarness::Run(elsewhere);
	EXPECT_FALSE(riddlerShown());
	EXPECT_TRUE(DeterminismHarness::SameRuns(a, b));

	if (startActive) core->SetFeature(GFFlags::START_ACTIVE);
}
}

#endif
