// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The 5e combat verbs (Reaction5e .. ChooseFeature5e) and the bonus-action casts of the Action verb
// (core/Combat5e.h, fork/5e/README.md): their peer checks and appliers.

#include "Combat5e.h"
#include "CommandVerbs.h"
#include "Features5e.h"
#include "Game.h"
#include "GameData.h"
#include "Interface.h"
#include "Map.h"
#include "Rules5e.h"
#include "Spell.h"
#include "Spellbook.h"

#include "GameScript/GSUtils.h"
#include "GameScript/GameScript.h"
#include "Logging/Logging.h"
#include "Scriptable/Actor.h"

#include <algorithm>

namespace GemRB {

namespace {
	bool Refuse(std::string* reason, std::string why)
	{
		if (reason) *reason = std::move(why);
		return false;
	}

	// a reaction key: opportunity attacks, or a reaction spell of 5espells.2da
	bool ReactionKey(const std::string& text, ResRef& key)
	{
		if (text.empty() || text.size() > 8) return false;
		key = ResRef(text.c_str());
		if (key == Combat5e::OpportunityAttack || key == Features5e::DeflectAttacks || key == Features5e::UncannyDodgeKey) return true;
		if (!CommandDetail::PlainResRef(key)) return false;
		const auto* rules = FifthEditionRules::Active().GetSpell(key);
		return rules && rules->action == FifthEditionRules::SpellRules::Action::Reaction;
	}

	// Upcast5e's arguments: the memorisation to spend (ready, at level ints[1]) and the known spell text at the lower level ints[2]
	bool CheckUpcast(const Game& game, const Command& cmd, std::string* reason)
	{
		if (!FifthEditionRules::Active().upcasting) return Refuse(reason, "no upcasting in this game");
		const Actor* actor = cmd.actors.size() == 1 ? CommandDetail::FindCommandable(game, cmd.actors[0]) : nullptr;
		if (!actor) return Refuse(reason, "no such commandable actor");
		const Spellbook& book = actor->spellbook;
		const int type = cmd.ints[0];
		if (type < 0 || type >= book.GetTypes()) return Refuse(reason, "spell book type");
		const int slotLevel = cmd.ints[1];
		const int spellLevel = cmd.ints[2];
		if (slotLevel < 0 || unsigned(slotLevel) >= book.GetSpellLevelCount(type)) return Refuse(reason, "slot level");
		if (spellLevel < 0 || spellLevel >= slotLevel) return Refuse(reason, "an upcast spell is of a lower level than its slot");
		if (!CommandDetail::PlainResRef(cmd.resref) || !CommandDetail::PlainResRef(cmd.text)) return Refuse(reason, "spell names");
		const ResRef spell(cmd.text.c_str());
		// a spell that grows with its slot (Rules5e.Upcastable, the upcast window): every player spell has a 5espells.2da row
		const auto* spellRules = FifthEditionRules::Active().GetSpell(spell);
		if (!spellRules) return Refuse(reason, "not a spell of 5espells.2da");
		if (!spellRules->Upcastable()) return Refuse(reason, "a spell that doesn't grow with its slot");
		if (book.IsPreparedBook(type)) {
			// a prepared caster casts what it prepared: the spell is memorised (ready or spent) at its level
			int preparedType = -1;
			if (book.PreparedLevel(spell, preparedType) != spellLevel || preparedType != type) return Refuse(reason, "the spell is not prepared at that level");
		} else {
			bool known = false;
			for (unsigned int i = 0; i < book.GetKnownSpellsCount(type, unsigned(spellLevel)) && !known; ++i) {
				auto ks = book.GetKnownSpell(type, unsigned(spellLevel), i);
				known = ks && ks->SpellResRef == spell;
			}
			if (!known) return Refuse(reason, "the spell is not known at that level");
		}
		// a free-prepared book spends a slot of its pool at that level (the memorisation named doesn't matter)
		if (book.FreePrepared(type)) {
			if (book.ReadyCharges(type, unsigned(slotLevel)) > 0) return true;
			return Refuse(reason, "no slot of that level left");
		}
		for (unsigned int i = 0; i < book.GetMemorizedSpellsCount(type, unsigned(slotLevel), false); ++i) {
			const CREMemorizedSpell* ms = book.GetMemorizedSpell(type, unsigned(slotLevel), i);
			if (ms && ms->Flags && ms->SpellResRef == cmd.resref) return true;
		}
		return Refuse(reason, "no such ready memorisation");
	}

	// Prepare5e's arguments: a commandable party member's free-prepared book, a spell it may (un)prepare there now
	Actor* CheckPrepare(const Game& game, const Command& cmd, std::string* reason)
	{
		Actor* actor = cmd.actors.size() == 1 ? CommandDetail::FindCommandable(game, cmd.actors[0]) : nullptr;
		if (!actor) return Refuse(reason, "no such commandable actor"), nullptr;
		if (cmd.target || !cmd.text.empty() || cmd.ints[3] || (cmd.flags & CommandFlag::Point)) return Refuse(reason, "unexpected arguments"), nullptr;
		if (cmd.ints[2] != 0 && cmd.ints[2] != 1) return Refuse(reason, "prepare or unprepare"), nullptr;
		const Spellbook& book = actor->spellbook;
		const int type = cmd.ints[0];
		if (type < 0 || type >= book.GetTypes()) return Refuse(reason, "spell book type"), nullptr;
		if (!book.FreePrepared(type)) return Refuse(reason, "not a book that prepares freely"), nullptr;
		if (cmd.ints[1] < 0 || unsigned(cmd.ints[1]) >= book.GetSpellLevelCount(type)) return Refuse(reason, "spell level"), nullptr;
		if (!CommandDetail::PlainResRef(cmd.resref)) return Refuse(reason, "spell name"), nullptr;
		const unsigned int level = unsigned(cmd.ints[1]);
		if (cmd.ints[2] == 1) {
			std::string why;
			if (!book.CanPrepare(type, level, cmd.resref, &why)) return Refuse(reason, why), nullptr;
		} else if (!book.CanUnprepare(type, level, cmd.resref)) {
			return Refuse(reason, "not prepared at that level"), nullptr;
		}
		return actor;
	}

	// ChooseFeature5e's arguments: a commandable actor and an option it may take now (Features5e::CanChooseFeature)
	Actor* CheckChooseFeature(const Game& game, const Command& cmd, std::string* reason)
	{
		Actor* actor = cmd.actors.size() == 1 ? CommandDetail::FindCommandable(game, cmd.actors[0]) : nullptr;
		if (!actor) return Refuse(reason, "no such commandable actor"), nullptr;
		if (cmd.text.empty() || cmd.text.size() > 8 || !CommandDetail::PlainResRef(cmd.text)) return Refuse(reason, "option name"), nullptr;
		std::string why;
		if (!Features5e::CanChooseFeature(*actor, ResRef(cmd.text.c_str()), &why)) return Refuse(reason, why), nullptr;
		return actor;
	}

	// the casts the GUI sends (GameControl::TryToCast): NIDSpecial6/7 at a creature, SpellPoint(NoDec) at a point
	bool BonusCastAction(const std::string& name, bool& deplete, bool& point)
	{
		deplete = name == "NIDSpecial6" || name == "SpellPoint";
		point = name == "SpellPoint" || name == "SpellPointNoDec";
		return deplete || point || name == "NIDSpecial7";
	}
}

namespace CommandDetail {

	bool CheckPeerCombat5e(const Game& game, const Command& cmd, std::string* reason)
	{
		switch (cmd.verb) {
			case CommandVerb::Reaction5e:
				{
					if (cmd.actors.size() != 1) return Refuse(reason, "one actor");
					const auto& prompts = game.reactionPrompts5e;
					auto it = std::find_if(prompts.begin(), prompts.end(), [&cmd](const ReactionPrompt5e& p) { return p.id == uint32_t(cmd.ints[0]); });
					if (it == prompts.end()) return true; // answered already: a no-op
					if (it->actor != cmd.actors[0]) return Refuse(reason, "not that actor's reaction");
					if (cmd.ints[1] != 0 && cmd.ints[1] != 1) return Refuse(reason, "yes or no");
					return true;
				}
			case CommandVerb::ReactionSetting5e:
				{
					ResRef key;
					if (cmd.actors.size() != 1 || !FindCommandable(game, cmd.actors[0])) return Refuse(reason, "no such commandable actor");
					if (!ReactionKey(cmd.text, key)) return Refuse(reason, "not a reaction");
					if (cmd.ints[0] < 0 || cmd.ints[0] > 2) return Refuse(reason, "setting");
					return true;
				}
			case CommandVerb::Disengage5e:
				if (cmd.actors.size() != 1 || !FindCommandable(game, cmd.actors[0])) return Refuse(reason, "no such commandable actor");
				return true;
			case CommandVerb::Upcast5e:
				return CheckUpcast(game, cmd, reason);
			case CommandVerb::GameOption5e:
				return Refuse(reason, "host only");
			case CommandVerb::ChooseFeature5e:
				return CheckChooseFeature(game, cmd, reason) != nullptr;
			case CommandVerb::EndTurn5e:
				return TurnBased5e::CheckEndTurn(game, cmd, reason);
			case CommandVerb::SwitchTurnBased5e:
				return TurnBased5e::CheckSwitch(game, cmd, reason);
			case CommandVerb::Prepare5e:
				return CheckPrepare(game, cmd, reason) != nullptr;
			default:
				return true;
		}
	}

	int ApplyCombat5e(Game& game, const Command& cmd, bool& applied)
	{
		applied = false;
		switch (cmd.verb) {
			case CommandVerb::Reaction5e:
				applied = Combat5e::Answer(game, uint32_t(cmd.ints[0]), cmd.ints[1] != 0);
				if (applied && game.reactionPrompts5e.empty()) {
					// the question paused the game: carry on (as the auto-pause's own unpause)
					core->SetPause(PauseState::Off, PF_QUIET);
					if (!core->GetGameControl()) game.SetPaused(false);
				}
				return applied ? 1 : 0;
			case CommandVerb::ReactionSetting5e:
				{
					Actor* actor = cmd.actors.size() == 1 ? FindCommandable(game, cmd.actors[0]) : nullptr;
					ResRef key;
					if (!actor || !ReactionKey(cmd.text, key) || cmd.ints[0] < 0 || cmd.ints[0] > 2) return 0;
					Combat5e::SetSetting(*actor, key, ActorCombat5e::Setting(cmd.ints[0]));
					applied = true;
					return 1;
				}
			case CommandVerb::Disengage5e:
				{
					Actor* actor = cmd.actors.size() == 1 ? FindCommandable(game, cmd.actors[0]) : nullptr;
					if (!actor || !Combat5e::Enabled()) return 0;
					// the round's action: its attacks are spent
					Combat5e::Disengage(*actor);
					actor->attackcount = 0;
					// in a turn-based fight it is the turn's action
					TurnBased5e::UseAction(*actor);
					applied = true;
					return 1;
				}
			case CommandVerb::Upcast5e:
				{
					if (!CheckUpcast(game, cmd, nullptr)) return 0;
					Actor* actor = FindCommandable(game, cmd.actors[0]);
					Spellbook& book = actor->spellbook;
					if (book.FreePrepared(cmd.ints[0])) {
						if (!book.DepleteLevelCharge(cmd.ints[0], unsigned(cmd.ints[1]))) return 0;
					} else if (!book.UnmemorizeSpell(cmd.resref, true, 2)) {
						return 0;
					}
					Combat5e::SetUpcast(*actor, ResRef(cmd.text.c_str()), cmd.ints[1] - cmd.ints[2]);
					applied = true;
					return 1;
				}
			case CommandVerb::GameOption5e:
				{
					FifthEditionRules::HostOptions options = game.options5e;
					if (!options.Set(cmd.text, cmd.ints[0])) return 0;
					game.SetHostOptions5e(options);
					applied = true;
					return 1;
				}
			case CommandVerb::EndTurn5e:
				// checked again on every machine: the turn may have ended since the seat sent it
				applied = TurnBased5e::ApplyEndTurn(game, cmd);
				return applied ? 1 : 0;
			case CommandVerb::SwitchTurnBased5e:
				applied = TurnBased5e::ApplySwitch(game, cmd);
				return applied ? 1 : 0;
			case CommandVerb::Prepare5e:
				{
					// checked again: the hotlist or the party may have changed since the seat sent it
					Actor* actor = CheckPrepare(game, cmd, nullptr);
					if (!actor) return 0;
					Spellbook& book = actor->spellbook;
					const unsigned int level = unsigned(cmd.ints[1]);
					applied = cmd.ints[2] ? book.Prepare(cmd.ints[0], level, cmd.resref) : book.Unprepare(cmd.ints[0], level, cmd.resref);
					return applied ? 1 : 0;
				}
			case CommandVerb::ChooseFeature5e:
				{
					// checked again: the choice may be gone since the seat sent it
					Actor* actor = CheckChooseFeature(game, cmd, nullptr);
					if (!actor || !Features5e::ChooseFeature(*actor, ResRef(cmd.text.c_str()))) return 0;
					applied = true;
					return 1;
				}
			default:
				return 0;
		}
	}

	int PredictCombat5e(const Game& game, const Command& cmd)
	{
		switch (cmd.verb) {
			case CommandVerb::Upcast5e:
				return CheckUpcast(game, cmd, nullptr) ? 1 : 0;
			default:
				return CheckPeerCombat5e(game, cmd, nullptr) ? 1 : 0;
		}
	}

	bool ApplyBonusActionSpell(const Game& game, const Command& cmd)
	{
		if (!Combat5e::Enabled() || cmd.actors.size() != 1 || !(cmd.flags & CommandFlag::ResRef) || (cmd.flags & CommandFlag::InFront)) return false;
		bool deplete = false;
		bool point = false;
		if (!BonusCastAction(ActionName(cmd.text), deplete, point)) return false;
		const ResRef spell = cmd.resref;
		Actor* actor = FindCommandable(game, cmd.actors[0]);
		if (!actor || (!Combat5e::IsBonusActionSpell(spell) && !Features5e::Quickened(*actor, spell))) return false;
		if (!Combat5e::HasBonusAction(*actor) || Combat5e::SlottedSpellBlocked(*actor, spell) || !Features5e::CanPay(*actor, spell)) return false;
		// not in the middle of casting another spell; nor held, nor somewhere else
		Map* area = actor->GetCurrentArea();
		if (!area || !actor->SpellResRef.IsEmpty() || actor->Immobile()) return false;
		Scriptable* target = point ? nullptr : FindScriptable(game, cmd.target);
		if (!point && (!target || target->GetCurrentArea() != area)) return false;
		const Point pos = point ? cmd.point : target->Pos;
		// in range and sight: else it is cast as an ordinary action (walking there first)
		const unsigned int range = GetSpellDistance(spell, actor, pos);
		if (range != 0x7fffffff && (PersonalDistance(pos, actor) > range || !area->IsVisibleLOS(actor->Pos, pos))) return false;
		const Actor* victim = Scriptable::As<const Actor>(target);
		if (victim && victim != actor && victim->Untargetable(spell, actor)) return false;
		if (deplete && !actor->spellbook.HaveSpell(spell, 0) && !Combat5e::CanCastPrepared(*actor, spell)) return false;

		// cast it now, without casting time; whatever the actor was doing goes on (rules-spec 7a.1)
		const Point savedPos = actor->objects.LastTargetPos;
		const ieDword savedTarget = actor->objects.LastSpellTarget;
		const int savedHeader = actor->SpellHeader;
		actor->SetSpellResRef(spell);
		int duration = point ? actor->CastSpellPoint(pos, deplete, true, false, 0) : actor->CastSpell(target, deplete, true, false, 0);
		if (duration != -1) {
			Combat5e::UseBonusAction(*actor);
			if (point) {
				actor->CastSpellPointEnd(0, true);
			} else {
				actor->CastSpellEnd(0, true);
			}
		}
		actor->SpellResRef.Reset();
		actor->objects.LastTargetPos = savedPos;
		actor->objects.LastSpellTarget = savedTarget;
		actor->SpellHeader = savedHeader;
		Log(COMBAT, "Command", "{} casts {} as a bonus action", fmt::WideToChar { actor->GetShortName() }, spell);
		// a refused cast (silence, a miscast) still answers the command: nothing else happens
		return true;
	}
}

}
