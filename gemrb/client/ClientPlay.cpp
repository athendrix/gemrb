// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "ClientPlay.h"

#include "Command.h"
#include "DialogHandler.h"
#include "Game.h"
#include "Interface.h"
#include "ScriptEngine.h"

#include "GUI/GameControl.h"
#include "GUI/TextArea.h"
#include "Logging/Logging.h"
#include "Scriptable/Actor.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <vector>

namespace GemRB {

ClientPlay::ClientPlay(std::unique_ptr<NetTransport> transport, uint8_t seat, ClientOptions opts)
	: link(std::move(transport), seat), options(std::move(opts))
{
	// a view is acknowledged once the commands it led to are on their way (lockstep servers)
	link.DeferAcknowledgements(true);
}

void ClientPlay::Fail(const std::string& why)
{
	Log(ERROR, "Client", "{}", why);
	error = why;
	failed = true;
	running = false;
}

void ClientPlay::GameEntered(Game& game)
{
	entered = &game;
	applied = 0;
	// whatever the GUI queued for the local game it made is not the server's business
	CommandQueue& queue = game.GetCommandQueue();
	queue.Clear();
	// GUI-synchronous verbs are queued too (and so sent), never applied here
	queue.networked = true;
}

void ClientPlay::Script(Game& game, uint32_t tick)
{
	if (options.script == "dialogue") {
		DialogueScript(game, tick);
		return;
	}
	if (options.script == "walk") {
		WalkScript(game, tick);
		return;
	}
	// (ticks counted from the first view shown) what the GUI does for a click, a key or a button:
	// the same functions, so the same commands
	if (tick == 0 || tick == 74) core->RequestPause(PauseState::Off, PF_QUIET);
	if (tick == 69) core->RequestPause(PauseState::On, PF_QUIET);

	const GameControl* gc = core->GetGameControl();
	if (!gc || !world.HasView() || world.Latest().areas.empty()) return;
	Actor* pc0 = game.GetPC(0, false);
	Actor* pc1 = game.GetPC(1, false);
	Actor* rabbit = nullptr;
	for (const Valhalla::ViewActor& record : world.Latest().areas[0].actors) {
		if (!(record.flags & uint8_t(Valhalla::ActorFlag::InParty))) {
			rabbit = presenter.Mirror(record.id);
			break;
		}
	}
	if (!pc0 || !pc1 || !rabbit) return;

	switch (tick) {
		case 1:
			gc->TryToAttack(pc0, rabbit);
			break;
		case 2:
			gc->CreateMovement(pc1, Point(700, 800), false);
			break;
		case 39:
			gc->TryToAttack(pc1, rabbit);
			break;
		default:
			break;
	}
}

void ClientPlay::DialogueScript(Game& game, uint32_t tick)
{
	const GameControl* gc = core->GetGameControl();
	if (!gc || !world.HasView() || world.Latest().areas.empty()) return;
	// the space bar while the game is paused (the demo's chapter screen pauses its first tick)
	const bool paused = world.Latest().flags & uint8_t(Valhalla::ViewFlag::Paused);
	if (paused && !talked) {
		if (tick % 2 == 0) core->RequestPause(PauseState::Off, PF_QUIET);
		return;
	}
	if (!talked) {
		// a click on the riddler (its short name is the demo's string 8) with the talk cursor
		constexpr uint32_t RiddlerName = 8;
		Actor* pc0 = game.GetPC(0, false);
		for (const Valhalla::ViewActor& record : world.Latest().areas[0].actors) {
			if (record.flags & uint8_t(Valhalla::ActorFlag::InParty) || record.name != RiddlerName) continue;
			Actor* riddler = presenter.Mirror(record.id);
			if (!pc0 || !riddler) break;
			gc->TryToTalk(pc0, riddler);
			talked = true;
		}
		return;
	}

	// answers, by the strrefs of riddler.d: "Who are you?", "What do you mean?", "Fine,
	// whatever, see you later." (an exit); a state without them takes its button
	const ClientWorld::Dialogue& dialogue = world.CurrentDialogue();
	if (!dialogue.shown || dialogue.serial == answeredSerial || !(gc->GetDialogueFlags() & DF_IN_DIALOG)) return;
	// the state reached the world with this view; its window shows it once the events are presented
	if (!gc->dialoghandler || gc->dialoghandler->GetChoiceSerial() != dialogue.serial) return;
	static const uint32_t answers[] = { 11, 20, 23 };
	TextArea* ta = core->GetMessageTextArea();
	for (uint32_t want : answers) {
		for (size_t i = 0; i < dialogue.choiceRefs.size() && ta; ++i) {
			if (dialogue.choiceRefs[i] != want) continue;
			// what a click on the option does
			ta->SelectAvailableOption(i);
			answeredSerial = dialogue.serial;
			++dialogueChoices;
			return;
		}
	}
	if (dialogue.button) {
		// the continue or end button's handler
		if (auto gui = core->GetGUIScriptEngine()) gui->RunFunction("GUIWORLD", "CloseContinueWindow");
		answeredSerial = dialogue.serial;
		++dialogueChoices;
	}
}

void ClientPlay::WalkScript(Game& game, uint32_t tick)
{
	const GameControl* gc = core->GetGameControl();
	if (!gc || !world.HasView() || world.Latest().areas.empty()) return;
	const Valhalla::ViewActor* record = walker ? world.Actor(walker) : nullptr;
	if (record) {
		// how far the mirror's walker got: where the view has it (the check compares the mirror)
		const int dx = int(record->x) - walkFromX;
		const int dy = int(record->y) - walkFromY;
		walked = std::max(walked, std::max(std::abs(dx), std::abs(dy)));
		return;
	}
	if (walker || tick < 2) return;
	// a tap on open ground 120 pixels away with the seat's own party member selected (what
	// GameControl::CommandSelectedMovement does for one actor); nothing else: no pause key
	Actor* pc = nullptr;
	for (Actor* selected : game.selected) {
		if (selected->InParty) {
			pc = selected;
			break;
		}
	}
	if (!pc) return;
	record = world.Actor(pc->GetGlobalID());
	if (!record) return;
	walker = pc->GetGlobalID();
	walkFromX = int(record->x);
	walkFromY = int(record->y);
	gc->CreateMovement(pc, Point(walkFromX - 120, walkFromY), false, false, CommandFlag::StopFirst);
}

std::string ClientPlay::CheckDialogue() const
{
	// what the server shows (the view's flag, the events) and what the GUI shows agree
	const ClientWorld::Dialogue& dialogue = world.CurrentDialogue();
	const bool viewSays = world.Latest().flags & uint8_t(Valhalla::ViewFlag::Dialogue);
	if (viewSays != dialogue.open) return "the dialogue events and the view's dialogue flag differ";
	const GameControl* gc = core->GetGameControl();
	if (!gc) return std::string();
	if (bool(gc->GetDialogueFlags() & DF_IN_DIALOG) != dialogue.open) return "the dialogue window does not follow the server's dialogue";
	if (dialogue.shown && gc->dialoghandler && gc->dialoghandler->GetChoiceSerial() != dialogue.serial) return "the dialogue window's choices name another state";
	return std::string();
}

void ClientPlay::SendCommands(Game& game)
{
	CommandQueue& queue = game.GetCommandQueue();
	if (!queue.Pending()) return;
	const std::vector<Command>& pending = queue.PendingCommands();
	// in lists the server takes (its per-list limits), oldest first
	constexpr size_t PerList = 16;
	for (size_t first = 0; first < pending.size(); first += PerList) {
		const size_t last = std::min(pending.size(), first + PerList);
		const std::vector<Command> part(pending.begin() + std::ptrdiff_t(first), pending.begin() + std::ptrdiff_t(last));
		std::vector<uint8_t> list = SerializeCommands(part);
		if (list.size() > ClientNet::MaxCommandBytes) {
			Log(WARNING, "Client", "Dropping a command list of {} bytes", list.size());
			continue;
		}
		link.SendCommands(list);
	}
	queue.Clear();
}

void ClientPlay::Frame(Game* game, tick_t now)
{
	link.Poll(world, now);
	// what arrived before the server left is still shown (its last view, when it stopped)
	const auto closed = [this]() {
		if (link.Open() || !running) return false;
		Fail(link.Error().empty() ? std::string("the connection to the server closed") : link.Error());
		return true;
	};
	if (!game || game != entered) {
		closed(); // still in the GUI's start screens
		return;
	}
	const uint64_t nowUs = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
	if (lastFrameUs && frameTimes.size() < 1000000) frameTimes.push_back(uint32_t(std::min<uint64_t>(nowUs - lastFrameUs, 0xFFFFFFFF)));
	lastFrameUs = nowUs;

	if (world.HasView() && world.Views() != applied) {
		if (!applied) firstTick = world.Latest().tick;
		applied = world.Views();
		presenter.Apply(world, *game);
		if (options.check) {
			const std::string why = presenter.Check(world, *game);
			if (!why.empty()) {
				Fail("the mirror differs from the view of tick " + std::to_string(world.Latest().tick) + ": " + why);
				return;
			}
			++checked;
		}
		if (!options.script.empty()) Script(*game, world.Latest().tick - firstTick);
		if (options.ticks && world.Latest().tick - firstTick >= options.ticks) {
			running = false;
			// a walk the mirror never showed (the party stood where it started)
			if (options.script == "walk" && walked < 16) {
				Fail("the walk was sent, but the party member was seen " + std::to_string(walked) + " pixels from where it started");
				return;
			}
		}
	}
	// sounds, text, overhead text and dialogue of the ticks the views showed
	if (world.HasView()) {
		presenter.PresentEvents(world.TakeEvents());
		// a chapter screen pauses the game until a player closes it: this client's GUI shows it
		presenter.PresentTextScreen(world, *game);
		const bool inDialogue = world.CurrentDialogue().open;
		if (wasInDialogue && !inDialogue) ++dialoguesClosed;
		wasInDialogue = inDialogue;
		if (options.check) {
			// a tick's events come in their own message right after its view: a frame can hold the
			// view without them (most often the last tick, as the server exits), so a disagreement
			// counts only once a later view has come and it is still there
			const std::string why = CheckDialogue();
			if (why.empty()) {
				dialogueMismatchAt = 0;
			} else if (!dialogueMismatchAt) {
				dialogueMismatchAt = world.Views();
			} else if (world.Views() >= dialogueMismatchAt + 2) {
				Fail("tick " + std::to_string(world.Latest().tick) + ": " + why);
				return;
			}
		}
	}
	// party sheets and the game's detail, as they complete (also between views)
	if (world.HasView()) {
		const std::vector<uint32_t> changed = world.TakeChangedDetails();
		if (!changed.empty()) presenter.ApplyDetails(world, *game, changed);
	}
	if (closed()) return;
	presenter.Interpolate(world, world.Alpha(now, options.tickMs));
	SendCommands(*game);
	link.Acknowledge();
}

}
