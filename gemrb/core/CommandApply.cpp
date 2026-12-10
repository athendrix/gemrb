// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Applying player commands to the simulation (fork/ARCHITECTURE.md, stage S3). Everything here
// runs inside Game::SimulationTick(), at the start of the tick the command is stamped with.
// Commands can come from peers: every lookup is checked, and actors must be ones a player may
// command (party members and creatures under the party's control).

#include "ie_stats.h"

#include "Command.h"
#include "DialogHandler.h"
#include "DisplayMessage.h"
#include "Game.h"
#include "Interface.h"
#include "Map.h"

#include "GUI/GameControl.h"
#include "GameScript/GSUtils.h"
#include "GameScript/GameScript.h"
#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"
#include "Scriptable/InfoPoint.h"

namespace GemRB {

namespace {

	Scriptable* FindScriptable(const Game& game, ieDword globalID)
	{
		if (!globalID) return nullptr;
		for (unsigned int i = 0; i < game.GetLoadedMapCount(); ++i) {
			Map* map = game.GetMap(i);
			Scriptable* scr = map ? map->GetScriptableByGlobalID(globalID) : nullptr;
			if (scr) return scr;
		}
		return game.GetActorByGlobalID(globalID);
	}

	// a creature the players may give orders to
	Actor* FindCommandable(const Game& game, ieDword globalID)
	{
		Actor* actor = game.GetActorByGlobalID(globalID);
		if (!actor) return nullptr;
		if (actor->InParty || actor->GetStat(IE_EA) <= EA_CHARMED) return actor;
		Log(WARNING, "Command", "{} is not under the players' control", fmt::WideToChar { actor->GetName() });
		return nullptr;
	}

	Actor* FirstActor(const Game& game, const Command& cmd)
	{
		if (cmd.actors.empty()) return nullptr;
		return FindCommandable(game, cmd.actors[0]);
	}

	// the GUI shows what commands changed (inventory, spellbook, portraits) once they apply
	void RefreshGUI()
	{
		core->SetEventFlag(EF_COMMANDS);
	}

	bool ApplyAction(const Game& game, const Command& cmd)
	{
		Scriptable* target = FindScriptable(game, cmd.target);
		if ((cmd.flags & (CommandFlag::Direct | CommandFlag::ClickTrigger | CommandFlag::MarkTarget | CommandFlag::OpenContainer | CommandFlag::DialogTarget)) && !target) {
			Log(DEBUG, "Command", "Target {} is gone: {}", cmd.target, cmd.dump());
			return false;
		}

		bool applied = false;
		for (ieDword id : cmd.actors) {
			Actor* actor = FindCommandable(game, id);
			if (!actor) continue;

			Holder<Action> action;
			if (!cmd.text.empty()) {
				action = (cmd.flags & CommandFlag::Direct) ? GenerateActionDirect(cmd.text, target) : GenerateAction(cmd.text);
				if (!action) {
					Log(ERROR, "Command", "Invalid action: {}", cmd.dump());
					return false;
				}
				if (cmd.flags & CommandFlag::Int0) action->int0Parameter = cmd.ints[0];
				if (cmd.flags & CommandFlag::Int1) action->int1Parameter = cmd.ints[1];
				if (cmd.flags & CommandFlag::Int2) action->int2Parameter = cmd.ints[2];
				if (cmd.flags & CommandFlag::Point) action->pointParameter = cmd.point;
				if (cmd.flags & CommandFlag::ResRef) action->resref0Parameter = cmd.resref;
			}

			if (cmd.flags & CommandFlag::StopFirst) actor->Stop();
			if (cmd.flags & CommandFlag::ClearModal) actor->SetModal(Modal::None);
			if (cmd.flags & CommandFlag::DialogTarget) {
				const GameControl* gc = core->GetGameControl();
				if (gc && gc->dialoghandler) gc->dialoghandler->SetTarget(target);
			}
			if (cmd.flags & CommandFlag::ClickTrigger) target->AddTrigger(TriggerEntry(trigger_clicked, actor->GetGlobalID()));
			if (cmd.flags & CommandFlag::MarkTarget) actor->objects.LastMarked = target->GetGlobalID();
			if (cmd.flags & CommandFlag::OpenContainer) core->SetCurrentContainer(actor, Scriptable::As<Container>(target));

			if (action) {
				if (!(cmd.flags & CommandFlag::Append)) {
					actor->CommandActor(std::move(action), !(cmd.flags & CommandFlag::ClearPathKeep));
				} else if (cmd.flags & CommandFlag::InFront) {
					actor->AddActionInFront(std::move(action));
				} else {
					actor->AddAction(std::move(action));
				}
			}
			if (cmd.flags & CommandFlag::SetDestination) actor->Destination = cmd.point;
			if (cmd.flags & CommandFlag::PSTWorldMapping) actor->SetInternalFlag(IF_PST_WMAPPING, BitOp::OR);
			applied = true;
		}
		return applied;
	}

	bool ApplyClickTrigger(const Game& game, const Command& cmd)
	{
		Actor* actor = FirstActor(game, cmd);
		InfoPoint* trap = Scriptable::As<InfoPoint>(FindScriptable(game, cmd.target));
		if (!actor || !trap) return false;

		// pst, eg. ar1500
		if (!trap->GetDialog().IsEmpty()) {
			trap->AddAction("Dialogue([PC])");
			return true;
		}
		// the importer shouldn't load the script if it is unallowed anyway (though deactivated
		// scripts could be reactivated); only the 'trapped' flag should be honoured there. Here
		// we have to check on the reset trap and deactivated flags
		if (trap->Scripts[0] && !(trap->Flags & TRAP_DEACTIVATED) && !game.IsPaused()) {
			trap->AddTrigger(TriggerEntry(trigger_clicked, actor->GetGlobalID()));
			actor->objects.LastMarked = trap->GetGlobalID();
			// directly feeding the event, even if there are actions in the queue
			trap->ExecuteScript(1);
			trap->ProcessActions();
		}
		if (trap->GetUsePoint()) {
			actor->CommandActor(GenerateAction(fmt::format("TriggerWalkTo(\"{}\")", trap->GetScriptName())));
		}
		return true;
	}

	bool ApplyQuickSlot(const Game& game, const Command& cmd)
	{
		Actor* actor = FirstActor(game, cmd);
		if (!actor) return false;
		const auto& ints = cmd.ints;
		switch (cmd.verb) {
			case CommandVerb::SetupQuickSlot:
				if (!actor->PCStats) return false;
				if (ints[0] == -1) {
					actor->InitButtons(actor->GetActiveClass(), true);
				} else if (ints[0] >= 0 && ints[0] <= 11) {
					actor->PCStats->QSlots[ints[0]] = actor->Gemrb2IWD2Qslot(ieByte(ints[1]), ints[0]);
				} else {
					return false;
				}
				break;
			case CommandVerb::SetupQuickSpell:
				{
					if (!actor->PCStats || ints[0] < 0 || size_t(ints[0]) >= actor->PCStats->QuickSpells.size()) return false;
					SpellExtHeader spelldata {};
					actor->spellbook.GetSpellInfo(spelldata, ints[2], ints[1]);
					if (spelldata.spellName.IsEmpty()) return false;
					actor->PCStats->QuickSpells[ints[0]] = spelldata.spellName;
					actor->PCStats->QuickSpellBookType[ints[0]] = static_cast<ieByte>(ints[2]);
					break;
				}
			case CommandVerb::SetupQuickItemSlot:
				if (ints[0] < 0) return false;
				// recache info for potentially changed ammo or weapon ability
				actor->inventory.SetEquipped(static_cast<ieWordSigned>(actor->inventory.GetEquipped()), ieWord(ints[2])); // reset EquippedHeader
				actor->SetupQuickSlot(unsigned(ints[0]), ieWord(ints[1]), ieWord(ints[2]));
				actor->inventory.CacheAllWeaponInfo(); // needs to happen after SetupQuickSlot, so QuickWeaponHeaders is updated already
				break;
			case CommandVerb::SetEquippedQuickSlot:
				{
					int dummy;
					const CREItem* item = actor->inventory.GetUsedWeapon(false, dummy);
					if (item && (item->Flags & IE_INV_ITEM_CURSED)) {
						displaymsg->DisplayConstantString(HCStrings::Cursed, GUIColors::WHITE);
						break;
					}
					// for iwd2 we also need to take care of the paired slot
					// otherwise we'll happily draw a bow and a shield in the same hand
					bool reequip = false;
					if (core->HasFeature(GFFlags::HAS_WEAPON_SETS) && actor->PCStats) {
						// unequip the old one, reequip the new one, if any
						reequip = true;
						int shieldSlot = actor->inventory.GetShieldSlot();
						if (!actor->inventory.IsSlotEmpty(shieldSlot) && actor->inventory.UnEquipItem(shieldSlot, false)) {
							actor->SetUsedShield({}, IE_ANI_WEAPON_INVALID);
						}
					}
					HCStrings ret = actor->SetEquippedQuickSlot(ints[0], ints[1]);
					if (ret == HCStrings::count) {
						// set up the (new) offhand slot again
						if (reequip) {
							int shieldSlot = actor->inventory.GetShieldSlot();
							if (shieldSlot != -1) actor->inventory.EquipItem(shieldSlot);
						}
					} else {
						displaymsg->DisplayConstantString(ret, GUIColors::WHITE);
					}
					break;
				}
			default:
				return false;
		}
		RefreshGUI();
		return true;
	}

}

bool ApplyCommand(Game& game, const Command& cmd)
{
	SimulationWriteGuard::Scope window;
	switch (cmd.verb) {
		case CommandVerb::Action:
			return ApplyAction(game, cmd);
		case CommandVerb::UseExit:
			{
				bool applied = false;
				for (ieDword id : cmd.actors) {
					Actor* actor = FindCommandable(game, id);
					if (!actor) continue;
					actor->UseExit(cmd.target);
					applied = true;
				}
				return applied;
			}
		case CommandVerb::ClickTravel:
			{
				Actor* actor = FirstActor(game, cmd);
				InfoPoint* trap = Scriptable::As<InfoPoint>(FindScriptable(game, cmd.target));
				if (!actor || !trap) return false;
				trap->AddTrigger(TriggerEntry(trigger_clicked, actor->GetGlobalID()));
				actor->objects.LastMarked = trap->GetGlobalID();
				//clear the go closer flag
				trap->GetCurrentArea()->LastGoCloser = 0;
				return true;
			}
		case CommandVerb::ClickTrigger:
			return ApplyClickTrigger(game, cmd);
		case CommandVerb::DialogChoose:
			return core->ApplyDialogChoice(cmd.ints[0], unsigned(cmd.ints[1]), cmd.ints[2] != 0);
		case CommandVerb::Pause:
			return core->SetPause(cmd.ints[0] ? PauseState::On : PauseState::Off, cmd.ints[1]);
		case CommandVerb::SetModal:
			{
				if (cmd.ints[0] < 0 || cmd.ints[0] >= int(Modal::count)) return false;
				bool applied = false;
				for (ieDword id : cmd.actors) {
					Actor* actor = FindCommandable(game, id);
					if (!actor) continue;
					actor->SetModal(Modal(cmd.ints[0]), cmd.ints[1] != 0);
					actor->SetModalSpell(Modal(cmd.ints[0]), cmd.resref);
					if (actor->ModalSpellSkillCheck()) {
						actor->ApplyModal(actor->Modal.Spell); // force immediate effect
					}
					applied = true;
				}
				RefreshGUI();
				return applied;
			}
		case CommandVerb::Stop:
			{
				Actor* actor = FirstActor(game, cmd);
				if (!actor) return false;
				if (cmd.ints[1]) {
					// only a breakable action (GemRB.ClearActions)
					if (actor->GetInternalFlag() & IF_NOINT) {
						Log(MESSAGE, "Command", "Cannot break action!");
						return false;
					}
					// the movement state, not path emptiness: an actor awaiting a path holds none
					// yet and would otherwise look idle here. See Scriptable::InMove.
					if (!actor->HasMovementInProgress() && !actor->Modal.State && !actor->objects.LastTarget && actor->objects.LastTargetPos.IsInvalid() && !actor->objects.LastSpellTarget) {
						Log(MESSAGE, "Command", "No breakable action!");
						return false;
					}
				}
				actor->Stop();
				if (cmd.ints[0]) actor->SetModal(Modal::None);
				RefreshGUI();
				return true;
			}
		case CommandVerb::SetupQuickSlot:
		case CommandVerb::SetupQuickSpell:
		case CommandVerb::SetupQuickItemSlot:
		case CommandVerb::SetEquippedQuickSlot:
			return ApplyQuickSlot(game, cmd);
		case CommandVerb::SwapPCs:
			if (cmd.ints[0] < 1 || cmd.ints[1] < 1) return false;
			game.SwapPCs(unsigned(cmd.ints[0]), unsigned(cmd.ints[1]));
			RefreshGUI();
			return true;
		case CommandVerb::SetFormation:
			if (cmd.ints[0] < 0) {
				game.WhichFormation = ieWord(cmd.ints[1]);
			} else if (cmd.ints[0] <= 4) {
				game.Formations[cmd.ints[0]] = ieWord(cmd.ints[1]);
			} else {
				return false;
			}
			return true;
		case CommandVerb::UseItem:
			{
				Actor* actor = FirstActor(game, cmd);
				if (!actor || cmd.ints[0] < 0) return false;
				bool used = actor->UseItem(ieDword(cmd.ints[0]), cmd.ints[1], nullptr, ieDword(cmd.ints[2]));
				RefreshGUI();
				return used;
			}
		case CommandVerb::ApplySpell:
			{
				Actor* actor = FirstActor(game, cmd);
				if (!actor || cmd.resref.IsEmpty()) return false;
				core->ApplySpell(cmd.resref, actor, actor, 0);
				RefreshGUI();
				return true;
			}
		case CommandVerb::None:
		case CommandVerb::Count:
			break;
	}
	Log(ERROR, "Command", "Unknown command verb: {}", cmd.dump());
	return false;
}

}
