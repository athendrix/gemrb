// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Applying player commands to the simulation (fork/ARCHITECTURE.md, stage S3). Everything here
// runs inside Game::SimulationTick(), at the start of the tick the command is stamped with.
// Commands can come from peers: every lookup is checked, and actors must be ones a player may
// command (party members and creatures under the party's control).

#include "ie_stats.h"

#include "CommandVerbs.h"
#include "DialogHandler.h"
#include "DisplayMessage.h"
#include "Game.h"
#include "Interface.h"
#include "Map.h"
#include "Rules5e.h"
#include "SessionLevelUp.h"
#include "Spellbook.h"
#include "Store.h"
#include "TileMap.h"
#include "Unique5e.h"

#include "GUI/GameControl.h"
#include "GameScript/GSUtils.h"
#include "GameScript/GameScript.h"
#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"
#include "Scriptable/Door.h"
#include "Scriptable/InfoPoint.h"
#include "Strings/StringConversion.h"

namespace GemRB {

namespace CommandDetail {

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

	bool IsLocal(const Game& game, const Command& cmd)
	{
		return cmd.seat == game.GetCommandQueue().localSeat;
	}

}

namespace {

	using CommandDetail::FindCommandable;
	using CommandDetail::FindScriptable;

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
		// 5e: a bonus-action spell is cast at once and interrupts nothing
		if (CommandDetail::ApplyBonusActionSpell(game, cmd)) return true;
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


	bool ValidBookType(const Spellbook& book, int type)
	{
		return type >= 0 && type < book.GetTypes();
	}

	bool InnateBook(int type)
	{
		if (core->HasFeature(GFFlags::HAS_SPELLLIST)) return type == IE_IWD2_SPELL_INNATE;
		return type == IE_SPELL_TYPE_INNATE;
	}

	// the spellbook verbs; the prediction (applying == false) runs the same checks
	int SpellbookCommand(const Game& game, const Command& cmd, bool apply, bool& applied)
	{
		Actor* actor = apply ? FirstActor(game, cmd) : (cmd.actors.empty() ? nullptr : game.GetActorByGlobalID(cmd.actors[0]));
		if (!actor) return 0;
		Spellbook& book = actor->spellbook;
		const auto& ints = cmd.ints;
		switch (cmd.verb) {
			case CommandVerb::MemorizeSpell:
				{
					if (!ValidBookType(book, ints[0]) || ints[1] < 0 || ints[2] < 0) return 0;
					auto ks = book.GetKnownSpell(ints[0], unsigned(ints[1]), unsigned(ints[2]));
					if (!ks || !book.CanMemorize(*ks)) return 0;
					if (!apply) return 1;
					// auto-refresh innates (memorisation defaults to depleted)
					bool enabled = ints[3] || InnateBook(ints[0]);
					applied = book.MemorizeSpell(std::move(ks), enabled);
					return applied;
				}
			case CommandVerb::UnmemorizeSpell:
				{
					if (!ValidBookType(book, ints[0]) || ints[1] < 0 || ints[2] < 0 || ints[3] < 0 || ints[3] > 2) return 0;
					const CREMemorizedSpell* ms = book.GetMemorizedSpell(ints[0], unsigned(ints[1]), unsigned(ints[2]));
					if (!ms) return 0;
					if (!apply) return 1;
					applied = ints[3] ? book.UnmemorizeSpell(ms->SpellResRef, false, uint8_t(ints[3])) : book.UnmemorizeSpell(ms);
					return applied;
				}
			case CommandVerb::LearnSpell:
				{
					if (cmd.resref.IsEmpty() || (ints[1] != -1 && !ValidBookType(book, ints[1]))) return LSR_INVALID;
					if (!apply) {
						// Actor::LearnSpell's checks, but the chance roll (it draws from the RNG)
						if (!(ints[0] & LS_MEMO) && book.HaveSpell(cmd.resref, 0)) return LSR_KNOWN;
						if (book.KnowSpell(cmd.resref) || !gamedata->Exists(cmd.resref, IE_SPL_CLASS_ID, true)) return LSR_INVALID;
						return LSR_OK;
					}
					int bookMask = ints[1] == -1 ? -1 : 1 << ints[1];
					int ret = actor->LearnSpell(cmd.resref, ieDword(ints[0]), bookMask, ints[2]); // 0 on success
					if (!ret) core->SetEventFlag(EF_ACTION);
					applied = ret == LSR_OK;
					return ret;
				}
			case CommandVerb::RemoveSpell:
				if (ints[3]) {
					if (!ValidBookType(book, ints[0]) || ints[1] < 0 || ints[2] < 0) return 0;
					auto ks = book.GetKnownSpell(ints[0], unsigned(ints[1]), unsigned(ints[2]));
					if (!ks) return 0;
					if (!apply) return 1;
					applied = book.RemoveSpell(ks.get());
					return applied;
				} else {
					if (cmd.resref.IsEmpty()) return 0;
					int known = book.KnowSpell(cmd.resref);
					if (!apply) return known;
					book.RemoveSpell(cmd.resref);
					applied = true;
					return known;
				}
			default:
				return 0;
		}
	}

	// dream scripts of party members (GemRB.RunRestScripts); true if one ran
	bool RunRestScripts(Game& game)
	{
		static int dreamer = -2;
		if (dreamer == -2) {
			AutoTable pdtable = gamedata->LoadTable("pdialog");
			dreamer = pdtable ? pdtable->GetColumnIndex("DREAM_SCRIPT_FILE") : -1;
		}
		if (dreamer < 0) return false;

		AutoTable pdtable = gamedata->LoadTable("pdialog");
		if (!pdtable) return false;
		bool dreamed = false;
		int ii = game.GetPartySize(true); // party size, only alive
		bool bg2expansion = game.Expansion == GAME_TOB;
		while (ii--) {
			Actor* tar = game.GetPC(ii, true);
			const ieVariable& scriptname = tar->GetScriptName();
			if (pdtable->GetRowIndex(scriptname) == TableMgr::npos) continue;
			ResRef resRef = bg2expansion ? ResRef(pdtable->QueryField(scriptname, "25DREAM_SCRIPT_FILE")) : ResRef(pdtable->QueryField(scriptname, "DREAM_SCRIPT_FILE"));
			auto restscript = MakeHolder<GameScript>(resRef, tar, 0, false);
			if (restscript->Update()) {
				// there could be several steps involved, so we can't reliably check tar->Timers.lastRested
				dreamed = true;
			}
		}
		return dreamed;
	}

	// the area a Script/MapNote/Travel command acts in, and its script context
	Scriptable* CommandContext(const Game& game, const Command& cmd, Map*& map)
	{
		Scriptable* context = FindScriptable(game, cmd.target);
		if (!context && !cmd.actors.empty()) context = FindCommandable(game, cmd.actors[0]);
		map = context ? context->GetCurrentArea() : game.GetCurrentArea();
		if (!context) context = map;
		return context;
	}

	bool ApplyScript(Game& game, const Command& cmd)
	{
		Map* map = nullptr;
		Scriptable* context = CommandContext(game, cmd, map);
		if (!map || !context) return false;
		const auto& ints = cmd.ints;
		switch (static_cast<ScriptOp>(ints[0])) {
			case ScriptOp::ExecuteString:
				if (cmd.text.empty()) return false;
				GameScript::ExecuteString(context, cmd.text);
				return true;
			case ScriptOp::CreateCreature:
				{
					if (cmd.resref.IsEmpty()) return false;
					if (ints[1]) {
						map->SpawnCreature(cmd.point, cmd.resref);
					} else {
						const Actor* actor = cmd.actors.empty() ? nullptr : FindCommandable(game, cmd.actors[0]);
						if (!actor) return false;
						map->SpawnCreature(actor->Pos, cmd.resref, Size(10, 10));
					}
					return true;
				}
			case ScriptOp::RevealArea:
				map->ExploreMapChunk(SearchmapPoint(cmd.point), ints[1], ints[2]);
				return true;
			case ScriptOp::ExploreArea:
				map->FillExplored(ints[1] != 0);
				return true;
			case ScriptOp::SetMapDoor:
				{
					Door* door = map->TMap->GetDoor(ieVariable(cmd.text));
					if (!door) return false;
					door->SetDoorOpen(ints[1], 0, 0);
					return true;
				}
			case ScriptOp::SetMapExit:
				{
					size_t split = cmd.text.find('\n');
					InfoPoint* ip = map->TMap->GetInfoPoint(ieVariable(cmd.text.substr(0, split)));
					if (!ip || ip->Type != ST_TRAVEL) return false;
					if (cmd.resref.IsEmpty()) {
						//disable entrance
						ip->Flags |= TRAP_DEACTIVATED;
					} else {
						//activate entrance, set the destination, change the entrance only if supplied
						ip->Flags &= ~TRAP_DEACTIVATED;
						ip->Destination = cmd.resref;
						if (split != std::string::npos) ip->EntranceName = ieVariable(cmd.text.substr(split + 1));
					}
					return true;
				}
			case ScriptOp::SetMapRegion:
				{
					InfoPoint* ip = map->TMap->GetInfoPoint(ieVariable(cmd.text));
					if (!ip) return false;
					if (!cmd.resref.IsEmpty()) {
						ip->Flags &= ~TRAP_DEACTIVATED;
						ip->SetScript(cmd.resref, 0);
					} else {
						ip->Flags |= TRAP_DEACTIVATED;
					}
					return true;
				}
			case ScriptOp::SetMapAnimation:
				{
					if (cmd.resref.IsEmpty()) return false;
					AreaAnimation anim;
					anim.Pos = cmd.point;
					anim.appearance = 0xffffffff; //scheduled for every hour
					anim.Name = cmd.resref;
					anim.BAM = cmd.resref;
					anim.flags = AreaAnimation::Flags(ints[1]);
					anim.sequence = static_cast<AreaAnimation::index_t>(ints[2]);
					anim.height = static_cast<ieWordSigned>(ints[3]);
					map->AddAnimation(anim);
					return true;
				}
			case ScriptOp::Count:
				break;
		}
		return false;
	}

	bool ApplySetVariable(const Game& game, const Command& cmd)
	{
		size_t colon = cmd.text.find(':');
		if (colon == std::string::npos || colon == 0 || colon + 1 >= cmd.text.size() || colon > 8) return false;
		ResRef context(cmd.text.substr(0, colon).c_str());
		std::string name = cmd.text.substr(colon + 1);
		Scriptable* sender = nullptr;
		if (context == "MYAREA" || context == "LOCALS") {
			Map* map = nullptr;
			sender = CommandContext(game, cmd, map);
			if (!sender) return false;
		}
		SetVariable(sender, StringParam(name), ieDword(cmd.ints[0]), context);
		return true;
	}

}

namespace CommandDetail {

	int SetCreatureStat(Actor* actor, unsigned int statID, ieDword value, bool pcf)
	{
		// special AC handling
		if (statID == IE_ARMORCLASS) {
			actor->AC.SetNatural(value);
			return 1;
		} else if (statID == IE_TOHIT) {
			actor->ToHit.SetBase(value);
			return 1;
		}
		if (statID & MemorizableSlotsStat) {
			// level-up and the spellbook set the slots (the bonus slots follow the base count)
			const unsigned int type = (statID >> 4) & 15;
			const unsigned int level = statID & 15;
			if ((statID & ~(MemorizableSlotsStat | 0xFF)) || value > MaxMemorizableSlots) return 0;
			if (!actor->spellbook.GetSpellMemorization(type, level)) return 0;
			actor->spellbook.SetMemorizableSpellsCount(int(value), int(type), level, false);
			return 1;
		}
		//this is a hack, if more PCStats fields are needed, improve it
		if (statID & ExtraSettingsStat) {
			const auto& ps = actor->PCStats;
			if (!ps) return 0;
			statID &= 15;
			ps->ExtraSettings[statID] = value;
			actor->ApplyExtraSettings();
			return 1;
		}
		if (statID >= MAX_STATS) return 0;

		// handle pst's weird visual range
		if (statID == IE_LEVELFIGHTER && core->HasFeature(GFFlags::PST_STATE_FLAGS) && actor->GetStat(IE_SPECIFIC) == 2) {
			Scriptable::VOODOO_VISUAL_RANGE = (14 + value) * 2;
		}

		if (pcf) {
			actor->SetBase(statID, value);
		} else {
			actor->SetBaseNoPCF(statID, value);
		}
		actor->CreateDerivedStats();
		return 1;
	}

}

namespace {

	bool ApplyVerb(Game& game, const Command& cmd, int& value);

	bool ApplyBatch(Game& game, const Command& cmd, int& value)
	{
		std::vector<uint8_t> bytes(cmd.text.begin(), cmd.text.end());
		std::vector<Command> parts;
		if (!DeserializeCommands(bytes, parts)) {
			Log(ERROR, "Command", "Malformed batch: {}", cmd.dump());
			return false;
		}
		bool applied = false;
		for (Command& part : parts) {
			if (part.verb == CommandVerb::Batch) return false;
			// the batch's stamp and seat: a part cannot claim another seat
			part.tick = cmd.tick;
			part.seat = cmd.seat;
			part.sequence = cmd.sequence;
			int partValue = 0;
			applied = ApplyVerb(game, part, partValue) || applied;
			value = partValue;
		}
		RefreshGUI();
		return applied;
	}

	bool ApplyVerb(Game& game, const Command& cmd, int& value)
	{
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
			case CommandVerb::DismissTextScreen:
				return cmd.ints[0] > 0 && game.DismissTextScreen(uint32_t(cmd.ints[0]));
			case CommandVerb::AssignSeat:
				return CommandDetail::ApplyAssignSeat(game, cmd, value);
			case CommandVerb::SetPermissions:
				return CommandDetail::ApplySetPermissions(game, cmd);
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
					// untargeted: on the user (Actor::UseItem needs a target; none crashed it)
					bool used = actor->UseItem(ieDword(cmd.ints[0]), cmd.ints[1], actor, ieDword(cmd.ints[2]));
					value = used;
					RefreshGUI();
					return used;
				}
			case CommandVerb::ApplySpell:
				{
					// the host may name any creature (iwd2 gives NPCs their feat spells); a peer was checked
					Actor* actor = cmd.seat == game.GetCommandQueue().hostSeat && !cmd.actors.empty() ? game.GetActorByGlobalID(cmd.actors[0]) : FirstActor(game, cmd);
					if (!actor || cmd.resref.IsEmpty() || !CommandDetail::PlainResRef(cmd.resref)) return false;
					// the caster is target (GemRB.ApplySpell's casterID), else the actor itself
					Scriptable* caster = cmd.target ? FindScriptable(game, cmd.target) : nullptr;
					core->ApplySpell(cmd.resref, actor, caster ? caster : actor, 0);
					RefreshGUI();
					return true;
				}
			case CommandVerb::PickUpItem:
			case CommandVerb::DropItem:
			case CommandVerb::ContainerItem:
			case CommandVerb::StoreItem:
				{
					bool applied = false;
					if (cmd.verb == CommandVerb::PickUpItem) {
						value = CommandDetail::ApplyPickUpItem(game, cmd, applied);
					} else if (cmd.verb == CommandVerb::DropItem) {
						value = CommandDetail::ApplyDropItem(game, cmd, applied);
					} else if (cmd.verb == CommandVerb::ContainerItem) {
						value = CommandDetail::ApplyContainerItem(game, cmd, applied);
					} else {
						value = CommandDetail::ApplyStoreItem(game, cmd, applied);
					}
					RefreshGUI();
					return applied;
				}
			case CommandVerb::MemorizeSpell:
			case CommandVerb::UnmemorizeSpell:
			case CommandVerb::LearnSpell:
			case CommandVerb::RemoveSpell:
				{
					bool applied = false;
					value = SpellbookCommand(game, cmd, true, applied);
					RefreshGUI();
					return applied;
				}
			case CommandVerb::Rest:
				if (cmd.ints[3]) {
					value = RunRestScripts(game);
					return true;
				}
				if (!game.CanPartyRest(static_cast<RestChecks>(cmd.ints[0]))) {
					value = -1;
					return false;
				}
				{
					// all is well, so do the actual resting
					RestChecks remaining = static_cast<RestChecks>(cmd.ints[0] & (RestChecks::Area | RestChecks::NoRepeats));
					value = game.RestParty(remaining, cmd.ints[1], cmd.ints[2]);
				}
				RefreshGUI();
				return true;
			case CommandVerb::PartyGold:
				if (!cmd.ints[0]) return false;
				if (cmd.ints[1]) {
					game.AddGold(cmd.ints[0]); // with feedback
				} else {
					game.PartyGold = ieDword(std::max<int64_t>(0, int64_t(game.PartyGold) + cmd.ints[0]));
				}
				return true;
			case CommandVerb::Travel:
				{
					Map* map = nullptr;
					CommandContext(game, cmd, map);
					if (!map || cmd.resref.IsEmpty() || cmd.ints[0] < 0) return false;
					int everyone = core->HasFeature(GFFlags::TEAM_MOVEMENT) ? CT_WHOLE : CT_GO_CLOSER;
					map->MoveToNewArea(cmd.resref, ieVariable(cmd.text), unsigned(cmd.ints[0]), everyone, nullptr);
					if (cmd.ints[1] > 0) {
						// the journey's duration, in seconds (AdvanceTime)
						GameScript::ExecuteString(map, fmt::format("AdvanceTime({})", cmd.ints[1]));
					}
					return true;
				}
			case CommandVerb::MapNote:
				{
					Map* map = nullptr;
					CommandContext(game, cmd, map);
					if (!map) return false;
					if (cmd.text.empty()) {
						map->RemoveMapNote(cmd.point);
					} else {
						std::array<ieDword, 5> unknowns {};
						map->AddMapNote(cmd.point, MapNote(StringFromUtf8(cmd.text.c_str()), ieWord(cmd.ints[0]), false, unknowns));
					}
					return true;
				}
			case CommandVerb::SetVariable:
				return ApplySetVariable(game, cmd);
			case CommandVerb::Script:
				return ApplyScript(game, cmd);
			case CommandVerb::SetStat:
				{
					Actor* actor = FirstActor(game, cmd);
					if (!actor || cmd.ints[0] < 0) return false;
					value = CommandDetail::SetCreatureStat(actor, unsigned(cmd.ints[0]), Actor::stat_t(cmd.ints[1]), cmd.ints[2] == 0);
					RefreshGUI();
					return value != 0;
				}
			case CommandVerb::Batch:
				return ApplyBatch(game, cmd, value);
			case CommandVerb::LevelUp:
				{
					Actor* actor = FirstActor(game, cmd);
					SessionLevelUp::Choices choices;
					std::string why;
					const bool applied = actor && SessionLevelUp::Decode(cmd.text, choices, &why) && SessionLevelUp::Apply(game, *actor, choices, &why);
					if (!applied) Log(WARNING, "Command", "Level-up not applied: {}", why);
					value = applied ? 1 : 0;
					RefreshGUI();
					return applied;
				}
			case CommandVerb::TakeClassLevel:
				{
					Actor* actor = FirstActor(game, cmd);
					if (!actor || cmd.ints[0] <= 0) {
						value = int(FifthEditionRules::ClassLevelUp::NotAClass);
						return false;
					}
					value = int(actor->TakeClassLevel5e(ieDword(cmd.ints[0])));
					RefreshGUI();
					return value == int(FifthEditionRules::ClassLevelUp::Ok);
				}
			case CommandVerb::LeaveContainer:
				return core->CloseCurrentContainer() == 0;
			case CommandVerb::LeaveStore:
				{
					const Store* store = core->GetCurrentStore();
					if (!store) return false;
					const ResRef name = store->Name;
					core->CloseCurrentStore();
					CommandDetail::CloseBags(game, name);
					return true;
				}
			case CommandVerb::LeaveParty:
				{
					const bool applied = CommandDetail::ApplyLeaveParty(game, cmd);
					RefreshGUI();
					return applied;
				}
			case CommandVerb::EndCutScene:
				return CommandDetail::ApplyEndCutScene(cmd);
			case CommandVerb::JournalEntry:
				{
					const bool applied = CommandDetail::ApplyJournalEntry(game, cmd);
					RefreshGUI();
					return applied;
				}
			case CommandVerb::Bag:
				{
					const bool applied = CommandDetail::ApplyBag(game, cmd);
					RefreshGUI();
					return applied;
				}
			case CommandVerb::InventoryItem:
				{
					Actor* actor = FirstActor(game, cmd);
					if (!actor || cmd.ints[0] < 0 || cmd.ints[0] >= actor->inventory.GetSlotCount()) return false;
					const ieDword slot = ieDword(cmd.ints[0]);
					// a unique item (5eunique.2da) is never destroyed, nor made droppable or destructible
					const CREItem* unique = actor->inventory.GetSlotItem(slot);
					if (unique && Unique5e::Protected(*unique) &&
					    (cmd.ints[3] != 0 || (ieDword(cmd.ints[1]) & ~ieDword(IE_INV_ITEM_IDENTIFIED | IE_INV_ITEM_SELECTED)))) {
						return false;
					}
					if (cmd.ints[3] == 0) {
						if (cmd.ints[2] < 0 || cmd.ints[2] > int(BitOp::NAND)) return false;
						value = actor->inventory.ChangeItemFlag(slot, ieDword(cmd.ints[1]), BitOp(cmd.ints[2])) ? 1 : 0;
					} else if (cmd.ints[3] == 1) {
						if (cmd.ints[1] < 0 || !actor->inventory.GetSlotItem(slot)) return false;
						actor->inventory.UnEquipItem(slot, false);
						CREItem* removed = actor->inventory.RemoveItem(slot, unsigned(cmd.ints[1]));
						value = removed ? 1 : 0;
						delete removed;
					} else {
						return false;
					}
					RefreshGUI();
					return value != 0;
				}
			case CommandVerb::PlayerSetting:
				{
					Actor* actor = FirstActor(game, cmd);
					if (!actor) return false;
					if (cmd.ints[0] == 0) {
						if (cmd.ints[1] < 0 || cmd.ints[1] >= MAX_SCRIPTS) return false;
						actor->SetScript(cmd.resref, cmd.ints[1], true);
					} else if (cmd.ints[0] == 1) {
						actor->SetSoundFolder(StringFromUtf8(cmd.text.c_str()));
					} else {
						return false;
					}
					RefreshGUI();
					return true;
				}
			case CommandVerb::ApplyEffect:
				{
					bool applied = false;
					value = CommandDetail::ApplyEffectCommand(game, cmd, applied);
					RefreshGUI();
					return applied;
				}
			case CommandVerb::PrepareSpontaneousCast:
				{
					bool applied = false;
					value = CommandDetail::ApplyPrepareSpontaneousCast(game, cmd, applied);
					RefreshGUI();
					return applied;
				}
			case CommandVerb::ConsolidateLoot:
				return CommandDetail::ApplyConsolidateLoot(game, cmd);
			case CommandVerb::Reaction5e:
			case CommandVerb::ReactionSetting5e:
			case CommandVerb::Disengage5e:
			case CommandVerb::Upcast5e:
			case CommandVerb::GameOption5e:
			case CommandVerb::ChooseFeature5e:
			case CommandVerb::EndTurn5e:
			case CommandVerb::SwitchTurnBased5e:
			case CommandVerb::Prepare5e:
				{
					bool applied = false;
					value = CommandDetail::ApplyCombat5e(game, cmd, applied);
					RefreshGUI();
					return applied;
				}
			case CommandVerb::SaveGame:
			case CommandVerb::LoadGame:
			case CommandVerb::NewGame:
			case CommandVerb::CreateCharacter:
			case CommandVerb::RollAbilities:
			case CommandVerb::StartGame:
			case CommandVerb::CharacterAsset:
			case CommandVerb::ConvertImport:
				// a session's server runs them between ticks (Valhalla::Server); nothing to apply
				return false;
			case CommandVerb::None:
			case CommandVerb::Count:
				break;
		}
		Log(ERROR, "Command", "Unknown command verb: {}", cmd.dump());
		return false;
	}

}

bool ApplyCommand(Game& game, const Command& cmd, int* value)
{
	SimulationWriteGuard::Scope window;
	int result = 0;
	if (cmd.seat != game.GetCommandQueue().hostSeat) {
		std::string reason;
		if (!CheckPeerCommand(game, cmd, &reason)) {
			Log(WARNING, "Command", "Refused a command of seat {}: {}: {}", cmd.seat, reason, cmd.dump());
			if (value) *value = 0;
			return false;
		}
	}
	bool applied = ApplyVerb(game, cmd, result);
	if (value) *value = result;
	return applied;
}

int PredictCommand(const Game& game, const Command& cmd)
{
	switch (cmd.verb) {
		case CommandVerb::PickUpItem:
		case CommandVerb::DropItem:
		case CommandVerb::ContainerItem:
		case CommandVerb::StoreItem:
			return CommandDetail::PredictItemCommand(game, cmd);
		case CommandVerb::MemorizeSpell:
		case CommandVerb::UnmemorizeSpell:
		case CommandVerb::LearnSpell:
		case CommandVerb::RemoveSpell:
			{
				bool applied = false;
				return SpellbookCommand(game, cmd, false, applied);
			}
		case CommandVerb::Rest:
			if (cmd.ints[3]) return 0;
			return game.CanPartyRest(static_cast<RestChecks>(cmd.ints[0])) ? 0 : -1;
		case CommandVerb::SetStat:
			return 1;
		case CommandVerb::InventoryItem:
			{
				const Actor* actor = cmd.actors.empty() ? nullptr : CommandDetail::FindCommandable(game, cmd.actors[0]);
				return actor && cmd.ints[0] >= 0 && cmd.ints[0] < actor->inventory.GetSlotCount() && actor->inventory.GetSlotItem(ieDword(cmd.ints[0])) ? 1 : 0;
			}
		case CommandVerb::PlayerSetting:
			return 1;
		case CommandVerb::PrepareSpontaneousCast:
			return CommandDetail::PredictPrepareSpontaneousCast(game, cmd);
		case CommandVerb::Reaction5e:
		case CommandVerb::ReactionSetting5e:
		case CommandVerb::Disengage5e:
		case CommandVerb::Upcast5e:
		case CommandVerb::ChooseFeature5e:
		case CommandVerb::Prepare5e:
			return CommandDetail::PredictCombat5e(game, cmd);
		case CommandVerb::UseItem:
			{
				const Actor* actor = cmd.actors.empty() ? nullptr : CommandDetail::FindCommandable(game, cmd.actors[0]);
				return actor && cmd.ints[0] >= 0 && actor->inventory.GetSlotItem(ieDword(cmd.ints[0])) ? 1 : 0;
			}
		case CommandVerb::TakeClassLevel:
			{
				const Actor* actor = cmd.actors.empty() ? nullptr : CommandDetail::FindCommandable(game, cmd.actors[0]);
				if (!actor || cmd.ints[0] <= 0) return int(FifthEditionRules::ClassLevelUp::NotAClass);
				return int(actor->CheckClassLevelUp5e(ieDword(cmd.ints[0])));
			}
		default:
			return 0;
	}
}
}
