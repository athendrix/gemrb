// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "TurnBased5e.h"

#include "ie_stats.h"

#include "Combat5e.h"
#include "Command.h"
#include "DetMath.h"
#include "DisplayMessage.h"
#include "Game.h"
#include "Interface.h"
#include "Map.h"
#include "Rules5e.h"

#include "GUI/GameControl.h"
#include "Logging/Logging.h"
#include "Scriptable/Actor.h"

#include <algorithm>
#include <cstdlib>

namespace GemRB {

bool TurnBasedState5e::operator==(const TurnBasedState5e& o) const
{
	return active == o.active && suspended == o.suspended && round == o.round && roundBase == o.roundBase && order == o.order &&
		current == o.current && turnSerial == o.turnSerial && turnStart == o.turnStart && turnTicks == o.turnTicks &&
		idleTicks == o.idleTicks && moved == o.moved && moveBudget == o.moveBudget && flags == o.flags &&
		worldTicks == o.worldTicks && actionClock == o.actionClock;
}

namespace TurnBased5e {
	// a script-driven creature's turn ends after this many ticks of doing nothing, and at the latest
	// after two rounds' worth of ticks (12 seconds)
	static constexpr uint32_t IdleTicks = 30;
	static uint32_t ScriptTurnLimit()
	{
		return 2 * std::max(1u, core->Time.round_size);
	}
	// the walking speed BG's movement rate 9 gives (Actor::CalculateSpeedFromRate: 1500 / rate)
	static constexpr int WalkScale30Feet = 1500 / 9;

	int SpeedFeet(const Actor& actor)
	{
		const int walkScale = actor.CalculateSpeed(false);
		if (walkScale <= 0) return 0;
		return Clamp(30 * WalkScale30Feet / walkScale, 0, 120);
	}

	uint32_t StepLength(int dx, int dy)
	{
		// feet = sqrt((dx / 16)² + (dy / 12)²), in 1/48 ft: sqrt((3 dx)² + (4 dy)²)
		const uint64_t x = uint64_t(std::abs(int64_t(dx))) * 3;
		const uint64_t y = uint64_t(std::abs(int64_t(dy))) * 4;
		return uint32_t(DetMath::ISqrt(x * x + y * y));
	}

	bool Enabled(const Game& game)
	{
		return game.rules5e.loaded && game.options5e.turnBased;
	}

	bool Governs(const Game& game)
	{
		return game.turnBased5e.active && !game.turnBased5e.suspended;
	}

	static bool Dead(const Actor& actor)
	{
		return actor.GetStat(IE_STATE_ID) & STATE_DEAD;
	}

	bool Frozen(const Game& game, const Actor& actor)
	{
		if (!Governs(game) || Dead(actor)) return false;
		return actor.GetGlobalID() != game.turnBased5e.Current();
	}

	bool IsTurnOf(const Game& game, const Actor& actor)
	{
		return Governs(game) && actor.GetGlobalID() == game.turnBased5e.Current();
	}

	uint32_t Round(const Game& game)
	{
		return game.turnBased5e.roundBase + game.turnBased5e.round;
	}

	uint32_t TimeoutTicks(const Game& game)
	{
		return uint32_t(std::max(0, game.options5e.turnTimeout)) * core->Time.defaultTicksPerSec;
	}

	// --- who fights ---

	static bool Hostile(const Actor& actor)
	{
		return actor.GetStat(IE_EA) > EA_EVILCUTOFF;
	}

	static bool Ally(const Actor& actor)
	{
		return actor.GetStat(IE_EA) <= EA_GOODCUTOFF;
	}

	// a creature that can take part: alive, here, not removed (imprisonment, ...)
	static bool Present(const Actor& actor)
	{
		return actor.ValidTarget(GA_NO_DEAD | GA_NO_UNSCHEDULED) && !actor.GetStat(IE_AVATARREMOVAL) && actor.GetCurrentArea();
	}

	static bool PartyIn(const Game& game, const Map* map)
	{
		for (int i = 0; i < game.GetPartySize(false); ++i) {
			const Actor* pc = game.GetPC(size_t(i), false);
			if (pc && pc->GetCurrentArea() == map && !Dead(*pc)) return true;
		}
		return false;
	}

	static bool TargetsParty(const Game& game, const Actor& actor)
	{
		for (ieDword id : { actor.objects.LastTarget, actor.objects.LastSpellTarget }) {
			if (!id) continue;
			const Actor* target = game.GetActorByGlobalID(id);
			if (target && target->InParty) return true;
		}
		return false;
	}

	// a hostile the party sees (the auto-pause's "enemy seen"): what starts a fight
	static bool SeenHostile(const Actor& actor)
	{
		if (!Hostile(actor) || !Present(actor) || (actor.GetInternalFlag() & IF_STOPATTACK)) return false;
		if (!actor.ValidTarget(GA_NO_HIDDEN)) return false;
		return actor.GetCurrentArea()->IsVisible(actor.Pos);
	}

	// a hostile still fighting the party: alive, in the party's area, seen or going for the party
	static bool HostileInFight(const Game& game, const Actor& actor)
	{
		if (!Hostile(actor) || !Present(actor) || !PartyIn(game, actor.GetCurrentArea())) return false;
		return actor.GetCurrentArea()->IsVisible(actor.Pos) || TargetsParty(game, actor);
	}

	// whether actor belongs in the fight (party members, allies in sight, hostiles in the fight)
	static bool Belongs(const Game& game, const Actor& actor)
	{
		if (!Present(actor) || !PartyIn(game, actor.GetCurrentArea())) return false;
		if (actor.InParty) return true;
		if (Ally(actor)) return actor.GetCurrentArea()->IsVisible(actor.Pos);
		return HostileInFight(game, actor) && !(actor.GetInternalFlag() & IF_STOPATTACK);
	}

	// every creature that belongs, by global ID (the order in which initiative is rolled)
	static std::vector<Actor*> Candidates(const Game& game)
	{
		std::vector<Actor*> found;
		for (size_t m = 0; m < game.GetLoadedMapCount(); ++m) {
			const Map* map = game.GetMap(unsigned(m));
			if (!map || !PartyIn(game, map)) continue;
			for (Actor* actor : map->GetAllActors()) {
				if (Belongs(game, *actor)) found.push_back(actor);
			}
		}
		std::sort(found.begin(), found.end(), [](const Actor* a, const Actor* b) { return a->GetGlobalID() < b->GetGlobalID(); });
		found.erase(std::unique(found.begin(), found.end()), found.end());
		return found;
	}

	static bool AnySeenHostile(const Game& game)
	{
		for (size_t m = 0; m < game.GetLoadedMapCount(); ++m) {
			const Map* map = game.GetMap(unsigned(m));
			if (!map || !PartyIn(game, map)) continue;
			for (const Actor* actor : map->GetAllActors()) {
				if (SeenHostile(*actor)) return true;
			}
		}
		return false;
	}

	static bool AnyHostileInFight(const Game& game)
	{
		for (const TurnCombatant5e& c : game.turnBased5e.order) {
			const Actor* actor = game.GetActorByGlobalID(c.id);
			if (actor && HostileInFight(game, *actor)) return true;
		}
		return false;
	}

	// the order: higher initiative first, then the higher DEX score, then the lower global ID
	static bool Before(const TurnCombatant5e& a, const TurnCombatant5e& b)
	{
		if (a.initiative != b.initiative) return a.initiative > b.initiative;
		if (a.dex != b.dex) return a.dex > b.dex;
		return a.id < b.id;
	}

	static TurnCombatant5e RollInitiative(const Actor& actor)
	{
		TurnCombatant5e c;
		c.id = actor.GetGlobalID();
		const int dex = int(actor.GetStat(IE_DEX));
		c.dex = uint8_t(Clamp(dex, 0, 255));
		// the simulation's dice: the same on every machine
		c.initiative = int16_t(core->Roll(1, 20, 0) + FifthEditionRules::AbilityModifier(dex));
		return c;
	}

	static bool InOrder(const TurnBasedState5e& tb, ieDword id)
	{
		return std::any_of(tb.order.begin(), tb.order.end(), [id](const TurnCombatant5e& c) { return c.id == id; });
	}

	// a party member a seat plays (not panicking, berserk, confused or charmed by the enemy)
	static bool PlayerDriven(const Actor& actor)
	{
		if (!actor.InParty || !Ally(actor)) return false;
		return !(actor.GetStat(IE_STATE_ID) & (STATE_PANIC | STATE_BERSERK | STATE_CONFUSED));
	}

	// no turn to take: helpless, asleep, held
	static bool CannotAct(const Actor& actor)
	{
		return Dead(actor) || (actor.GetStat(IE_STATE_ID) & (STATE_HELPLESS | STATE_SLEEP)) || actor.Immobile();
	}

	static void Feedback(const Game& game, const std::u16string& text, const Actor* actor)
	{
		(void) game;
		if (!displaymsg || !core->HasFeedback(FT_COMBAT)) return;
		if (actor) {
			displaymsg->DisplayStringName(text, GUIColors::WHITE, actor);
		} else {
			displaymsg->DisplayString(text, GUIColors::WHITE, nullptr);
		}
	}

	static void BeginTurn(Game& game)
	{
		TurnBasedState5e& tb = game.turnBased5e;
		++tb.turnSerial;
		tb.turnStart = game.RealTime;
		tb.turnTicks = 0;
		tb.idleTicks = 0;
		tb.moved = 0;
		tb.flags = 0;
		Actor* actor = game.GetActorByGlobalID(tb.Current());
		if (!actor) return;
		tb.moveBudget = uint32_t(SpeedFeet(*actor)) * MoveUnits;
		if (PlayerDriven(*actor)) tb.flags |= TurnBasedState5e::PlayerTurn;
		// the round of attacks begins on the turn (AttackRoundGate), not before
		actor->attackcount = 0;
		actor->Timers.roundStart = 0;
		// what happens once a round at its start (concentration, class features)
		Combat5e::TurnStart(*actor);
		Log(COMBAT, "TurnBased5e", "Round {}, turn {}: {} (initiative {})", tb.round, tb.turnSerial, fmt::WideToChar { actor->GetShortName() },
		    tb.order[tb.current].initiative);
		Feedback(game, fmt::format(u"Round {}: {}'s turn", tb.round, actor->GetShortName()), nullptr);
	}

	// world time passes: the turn's share of the round (effects, durations, timers)
	static void AdvanceWorld(Game& game, uint32_t ticks)
	{
		for (uint32_t t = 0; t < ticks; ++t) {
			game.AdvanceTime(1);
			game.UpdateWeather();
			for (size_t m = 0; m < game.GetLoadedMapCount(); ++m) {
				game.GetMap(unsigned(m))->UpdateEffects();
			}
		}
		game.turnBased5e.actionClock = std::max(game.turnBased5e.actionClock, uint32_t(game.GameTime));
	}

	// drops creatures that left the fight (dead, gone, away from the party); the current one stays
	static void Prune(Game& game)
	{
		TurnBasedState5e& tb = game.turnBased5e;
		const ieDword currentID = tb.Current();
		std::vector<TurnCombatant5e> kept;
		uint32_t current = 0;
		for (size_t i = 0; i < tb.order.size(); ++i) {
			const TurnCombatant5e& c = tb.order[i];
			const Actor* actor = game.GetActorByGlobalID(c.id);
			const bool keep = c.id == currentID || (actor && Belongs(game, *actor));
			if (i == tb.current) current = uint32_t(kept.size());
			if (keep) kept.push_back(c);
		}
		tb.order = std::move(kept);
		tb.current = current;
	}

	// creatures that joined the fight (came in sight, were summoned, turned hostile) roll initiative
	static void AddNewcomers(Game& game)
	{
		TurnBasedState5e& tb = game.turnBased5e;
		for (const Actor* actor : Candidates(game)) {
			if (InOrder(tb, actor->GetGlobalID())) continue;
			const TurnCombatant5e c = RollInitiative(*actor);
			auto at = std::find_if(tb.order.begin(), tb.order.end(), [&c](const TurnCombatant5e& o) { return Before(c, o); });
			const uint32_t index = uint32_t(at - tb.order.begin());
			tb.order.insert(at, c);
			// before the current creature: its turn this round has passed, it acts from the next one
			if (index <= tb.current && tb.order.size() > 1) ++tb.current;
			Log(COMBAT, "TurnBased5e", "{} joins the fight, initiative {}", fmt::WideToChar { actor->GetShortName() }, c.initiative);
		}
	}

	void StartFight(Game& game, const std::vector<Actor*>& combatants)
	{
		TurnBasedState5e& tb = game.turnBased5e;
		tb = TurnBasedState5e();
		std::vector<Actor*> sorted = combatants;
		std::sort(sorted.begin(), sorted.end(), [](const Actor* a, const Actor* b) { return a->GetGlobalID() < b->GetGlobalID(); });
		for (const Actor* actor : sorted) {
			if (InOrder(tb, actor->GetGlobalID())) continue;
			tb.order.push_back(RollInitiative(*actor));
		}
		std::stable_sort(tb.order.begin(), tb.order.end(), Before);
		if (tb.order.empty()) return;
		tb.active = true;
		tb.roundBase = Combat5e::Round(game);
		tb.round = 1;
		tb.current = 0;
		tb.actionClock = game.GameTime;
		Log(COMBAT, "TurnBased5e", "Turn-based fight: {} combatants", tb.order.size());
		Feedback(game, u"Combat: turn-based", nullptr);
		BeginTurn(game);
	}

	void EndFight(Game& game)
	{
		if (!game.turnBased5e.active) return;
		Log(COMBAT, "TurnBased5e", "The turn-based fight ends after {} rounds", game.turnBased5e.round);
		game.turnBased5e = TurnBasedState5e();
		Feedback(game, u"Combat over: real time", nullptr);
	}

	void NextTurn(Game& game)
	{
		TurnBasedState5e& tb = game.turnBased5e;
		if (!tb.active) return;
		const uint32_t roundSize = std::max(1u, core->Time.round_size);
		// the turn's share of what is left of the round: the rest split evenly over the turns left (the last
		// takes the remainder), so a round of turns is a round of world time even when creatures join or leave
		const uint32_t count = uint32_t(std::max<size_t>(1, tb.order.size()));
		const uint32_t turnsLeft = count - std::min(tb.current, count - 1);
		const uint32_t remaining = roundSize > tb.worldTicks ? roundSize - tb.worldTicks : 0;
		const uint32_t step = turnsLeft <= 1 ? remaining : remaining / turnsLeft;
		AdvanceWorld(game, step);
		tb.worldTicks += step;

		// the creature whose turn ended: no attacks left over into others' turns
		if (Actor* actor = game.GetActorByGlobalID(tb.Current())) {
			actor->attackcount = 0;
		}
		// creatures that left the fight (the one whose turn ended too, if it died); the next turn is the
		// first one kept after it
		const uint32_t following = tb.current + 1;
		std::vector<TurnCombatant5e> kept;
		uint32_t current = 0;
		for (size_t i = 0; i < tb.order.size(); ++i) {
			const Actor* actor = game.GetActorByGlobalID(tb.order[i].id);
			if (!actor || !Belongs(game, *actor)) continue;
			if (i < following) ++current;
			kept.push_back(tb.order[i]);
		}
		tb.order = std::move(kept);
		tb.current = current;
		if (tb.current >= tb.order.size()) {
			// the round is over: the rest of its 6 seconds
			if (tb.worldTicks < roundSize) AdvanceWorld(game, roundSize - tb.worldTicks);
			tb.worldTicks = 0;
			++tb.round;
			tb.current = 0;
		}
		// the host switched the mode off (it takes effect between turns); no one left to fight
		if (!Enabled(game) || tb.order.empty() || !AnyHostileInFight(game)) {
			EndFight(game);
			return;
		}
		BeginTurn(game);
	}

	static bool Held(const Game& game)
	{
		if (game.InCutscene()) return true;
		const GameControl* gc = core->GetGameControl();
		return gc && gc->InDialog();
	}

	bool BeforeTick(Game& game)
	{
		TurnBasedState5e& tb = game.turnBased5e;
		if (!tb.active) {
			if (!Enabled(game) || Held(game) || !AnySeenHostile(game)) return false;
			StartFight(game, Candidates(game));
			if (!tb.active) return false;
		}
		// cutscenes and dialogue: real time meanwhile; the fight resumes where it was
		const bool held = Held(game);
		if (held != tb.suspended) {
			tb.suspended = held;
			Log(COMBAT, "TurnBased5e", held ? "Suspended by a cutscene or dialogue" : "Resumed");
			if (!held) tb.actionClock = std::max(tb.actionClock, uint32_t(game.GameTime));
		}
		if (tb.suspended) return false;

		AddNewcomers(game);
		Prune(game);
		if (tb.order.empty() || !AnyHostileInFight(game)) {
			EndFight(game);
			return false;
		}
		++tb.actionClock;
		return true;
	}

	void AfterTick(Game& game)
	{
		TurnBasedState5e& tb = game.turnBased5e;
		if (!Governs(game)) return;
		Actor* actor = game.GetActorByGlobalID(tb.Current());
		if (!actor || !Belongs(game, *actor) || CannotAct(*actor)) {
			NextTurn(game);
			return;
		}
		++tb.turnTicks;
		if (tb.flags & TurnBasedState5e::PlayerTurn) {
			if (!PlayerDriven(*actor)) {
				// out of its player's hands (panic, charm): its script plays the rest of the turn
				tb.flags &= uint8_t(~TurnBasedState5e::PlayerTurn);
			} else {
				const uint32_t timeout = TimeoutTicks(game);
				if (timeout && tb.turnTicks >= timeout) {
					Feedback(game, u"Time is up", actor);
					NextTurn(game);
				}
				return;
			}
		}
		// a creature's script plays the turn: it ends when its action is done, its movement is used up
		// while it still wants to move, or it has nothing to do
		bool done = tb.turnTicks >= ScriptTurnLimit();
		if ((tb.flags & TurnBasedState5e::AttackRound) && actor->attackcount == 0 && !actor->HasAttackProjectile()) done = true;
		if ((tb.flags & TurnBasedState5e::CastStarted) && actor->CurrentActionInterruptible) done = true;
		if (tb.flags & TurnBasedState5e::MoveSpent) done = true;
		if (!actor->GetCurrentAction() && !actor->GetNextAction() && !actor->InMove()) {
			++tb.idleTicks;
		} else {
			tb.idleTicks = 0;
		}
		if (tb.idleTicks >= IdleTicks) done = true;
		if (done) NextTurn(game);
	}

	// --- the active creature's tokens ---

	static TurnBasedState5e* ActiveFor(const Actor& actor)
	{
		Game* game = core->GetGame();
		if (!game || !IsTurnOf(*game, actor)) return nullptr;
		return &game->turnBased5e;
	}

	int AttackRoundGate(Actor& actor)
	{
		const Game* game = core->GetGame();
		if (!game || !Governs(*game)) return -1;
		TurnBasedState5e* tb = ActiveFor(actor);
		// frozen creatures do not attack (opportunity attacks take another way)
		if (!tb) return 0;
		if (tb->flags & (TurnBasedState5e::AttackRound | TurnBasedState5e::ActionUsed)) return 0;
		tb->flags |= TurnBasedState5e::AttackRound | TurnBasedState5e::ActionUsed;
		return 1;
	}

	bool MayCast(const Actor& actor)
	{
		const TurnBasedState5e* tb = ActiveFor(actor);
		return !tb || !(tb->flags & TurnBasedState5e::ActionUsed);
	}

	void NoteCast(Actor& actor, bool bonus)
	{
		TurnBasedState5e* tb = ActiveFor(actor);
		if (!tb || bonus) return;
		tb->flags |= TurnBasedState5e::ActionUsed | TurnBasedState5e::CastStarted;
	}

	void UseAction(Actor& actor)
	{
		TurnBasedState5e* tb = ActiveFor(actor);
		if (tb) tb->flags |= TurnBasedState5e::ActionUsed;
	}

	bool MayStep(Game& game, Actor& actor)
	{
		TurnBasedState5e& tb = game.turnBased5e;
		if (!IsTurnOf(game, actor) || !actor.InMove()) return true;
		if (tb.moved < tb.moveBudget) return true;
		// out of movement: the walk stops here
		if (!(tb.flags & TurnBasedState5e::MoveSpent)) {
			tb.flags |= TurnBasedState5e::MoveSpent;
			Feedback(game, u"No movement left this turn", &actor);
		}
		actor.ClearPath(true);
		// a player's walking order is done with; its other orders wait (a script-driven turn ends)
		if ((tb.flags & TurnBasedState5e::PlayerTurn) && actor.GetCurrentAction() && actor.CurrentActionInterruptible) {
			actor.ReleaseCurrentAction();
		}
		return false;
	}

	void Stepped(Game& game, const Actor& actor, const Point& oldPos)
	{
		if (!IsTurnOf(game, actor) || actor.Pos == oldPos) return;
		game.turnBased5e.moved += StepLength(actor.Pos.x - oldPos.x, actor.Pos.y - oldPos.y);
	}

	int MovementLeftFeet(const Game& game)
	{
		const TurnBasedState5e& tb = game.turnBased5e;
		if (!tb.active || tb.moved >= tb.moveBudget) return 0;
		return int((tb.moveBudget - tb.moved) / MoveUnits);
	}

	// --- EndTurn5e ---

	static bool Refuse(std::string* reason, const char* why)
	{
		if (reason) *reason = why;
		return false;
	}

	bool CheckEndTurn(const Game& game, const Command& cmd, std::string* reason)
	{
		if (cmd.actors.size() != 1 || cmd.target || !cmd.text.empty() || cmd.ints[1] || cmd.ints[2] || cmd.ints[3]) {
			return Refuse(reason, "malformed end turn");
		}
		if (!Governs(game)) return Refuse(reason, "no turn-based fight");
		const TurnBasedState5e& tb = game.turnBased5e;
		if (cmd.actors[0] != tb.Current()) return Refuse(reason, "not that creature's turn");
		if (cmd.ints[0] < 0 || uint32_t(cmd.ints[0]) != tb.turnSerial) return Refuse(reason, "not the current turn");
		if (!(tb.flags & TurnBasedState5e::PlayerTurn)) return Refuse(reason, "the creature's own script plays this turn");
		const Actor* actor = game.GetActorByGlobalID(cmd.actors[0]);
		if (!actor || !actor->InParty) return Refuse(reason, "not a party member");
		// the seat that commands it (the host's for party members no seat has)
		if (game.SeatOf(actor) != cmd.seat) return Refuse(reason, "another seat's turn");
		return true;
	}

	bool ApplyEndTurn(Game& game, const Command& cmd)
	{
		std::string reason;
		if (!CheckEndTurn(game, cmd, &reason)) {
			Log(DEBUG, "TurnBased5e", "End turn refused: {}", reason);
			return false;
		}
		NextTurn(game);
		return true;
	}

	bool CheckSwitch(const Game& game, const Command& cmd, std::string* reason)
	{
		if (!cmd.actors.empty() || cmd.target || !cmd.text.empty() || cmd.ints[1] || cmd.ints[2] || cmd.ints[3]) {
			return Refuse(reason, "malformed switch");
		}
		if (cmd.ints[0] != 0 && cmd.ints[0] != 1) return Refuse(reason, "on or off");
		// the host's alone, as the game's other options
		if (cmd.seat != Game::HostSeat) return Refuse(reason, "host only");
		if (!game.rules5e.loaded) return Refuse(reason, "not a 5e game");
		return true;
	}

	bool ApplySwitch(Game& game, const Command& cmd)
	{
		std::string reason;
		if (!CheckSwitch(game, cmd, &reason)) {
			Log(DEBUG, "TurnBased5e", "Switch refused: {}", reason);
			return false;
		}
		FifthEditionRules::HostOptions options = game.options5e;
		if (!options.Set("TURN_BASED", cmd.ints[0])) return false;
		if (options == game.options5e) return true;
		game.SetHostOptions5e(options);
		// in a fight, off takes effect when the current turn ends (NextTurn)
		Feedback(game, cmd.ints[0] ? u"Turn-based combat: on" : (game.turnBased5e.active ? u"Turn-based combat: off after this turn" : u"Turn-based combat: off"), nullptr);
		return true;
	}
}

}
