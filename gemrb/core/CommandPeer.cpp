// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Peer safety (fork/ARCHITECTURE.md, S3): what a non-host seat may send. ApplyCommand() runs
// CheckPeerCommand() for every command whose seat is not the queue's host seat, on every
// machine alike (it reads only the game state), and refuses (and logs) what it rejects. A
// network layer may also run it on receipt, to drop and report a misbehaving peer early.

#include "ie_stats.h"

#include "CommandVerbs.h"
#include "Game.h"
#include "Interface.h"
#include "Map.h"
#include "Rules5e.h"
#include "SessionAssets.h"
#include "SessionCharGen.h"
#include "SessionLevelUp.h"
#include "Spellbook.h"
#include "TileMap.h"
#include "Unique5e.h"

#include "GameScript/GameScript.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"
#include "Scriptable/Door.h"

#include <algorithm>
#include <array>
#include <cctype>

namespace GemRB {

namespace CommandDetail {

	std::string ActionName(const std::string& text)
	{
		size_t end = text.find('(');
		std::string name = text.substr(0, end);
		// GenerateAction ignores surrounding blanks
		name.erase(std::remove_if(name.begin(), name.end(), [](char c) { return c == ' ' || c == '\t'; }), name.end());
		return name;
	}

}

namespace {

	using CommandDetail::ActionName;

	// a name that becomes a file or folder name (Valhalla refuses control characters there)
	bool HasControlCharacter(const std::string& text)
	{
		return std::any_of(text.begin(), text.end(), [](char c) { return uint8_t(c) < 0x20 || uint8_t(c) == 0x7F; });
	}

	// the script actions the GUI generates (GameControl clicks, the action bar, inventory)
	constexpr std::array<const char*, 33> PeerActions {
		"MoveToPoint", "RunToPoint", "AddWayPoint",
		// talk, defend (protect), attack, the other click verbs (GameControl::PerformActionOn & co.)
		"NIDSpecial1", "NIDSpecial2", "NIDSpecial3", "NIDSpecial4", "NIDSpecial5", "NIDSpecial6",
		"NIDSpecial7", "NIDSpecial8", "NIDSpecial9",
		"BashDoor", "PickPockets", "PickLock", "RemoveTraps", "UseContainer",
		"Spell", "SpellNoDec", "SpellPoint", "SpellPointNoDec", "UseItem", "UseItemPoint",
		"Attack", "Interact", "Dialogue",
		// GUI buttons run through GemRB.ExecuteString
		"EquipWeapon", "EquipMostDamagingMelee", "EquipRanged",
		"NoAction", "Wait", "ProtectPoint", "Hide"
	};

	// script variables the GUI sets in normal play (GemRB.SetGlobal)
	constexpr std::array<const char*, 4> PeerVariables { "APPEARANCE", "TutorialLesson", "partyScriptsActive", "Specialist" };

	constexpr size_t MaxPeerText = 512;

	bool Refuse(std::string* reason, std::string why)
	{
		if (reason) *reason = std::move(why);
		return false;
	}

	bool ObjectGiven(const Holder<Object>& object)
	{
		return object && !object->isNull();
	}

	bool PointInside(const Map* map, const Point& p)
	{
		Size size = map->GetSize();
		return p.x >= 0 && p.y >= 0 && p.x < size.w && p.y < size.h;
	}

	bool HasSpell(Actor* actor, const ResRef& spell)
	{
		return !spell.IsEmpty() && (actor->spellbook.HaveSpell(spell, 0) || actor->spellbook.KnowSpell(spell));
	}

	bool HasItemIn(const Actor* actor, int slot)
	{
		return slot >= 0 && slot < actor->inventory.GetSlotCount() && actor->inventory.GetSlotItem(unsigned(slot));
	}

	// one call, its parentheses balanced, nothing after it (GenerateAction is lenient)
	bool WellFormed(const std::string& text)
	{
		int depth = 0;
		bool quoted = false;
		bool closed = false;
		for (char c : text) {
			if (closed && c != ' ') return false;
			if (c == '"') quoted = !quoted;
			if (quoted) continue;
			if (c == '(') {
				++depth;
			} else if (c == ')') {
				if (--depth < 0) return false;
				if (depth == 0) closed = true;
			}
		}
		return closed && depth == 0 && !quoted;
	}

	bool CheckPeerAction(const Game& game, const Command& cmd, std::string* reason)
	{
		if (cmd.text.empty()) {
			// a parameterless Action (destination reticle, stop first, ...): only harmless flags
			return true;
		}
		if (cmd.text.size() > MaxPeerText) return Refuse(reason, "action text too long");
		std::string name = ActionName(cmd.text);
		if (!IsPeerAllowedAction(name)) return Refuse(reason, "action not allowed: " + name);
		if (!WellFormed(cmd.text)) return Refuse(reason, "malformed action");

		Holder<Action> action = GenerateAction(cmd.text);
		if (!action) return Refuse(reason, "action does not parse");
		// no ActionOverride-style sender and no free object references: a target comes by ID
		bool direct = cmd.flags & CommandFlag::Direct;
		if (ObjectGiven(action->objects[0]) || ObjectGiven(action->objects[2]) || (!direct && ObjectGiven(action->objects[1]))) {
			return Refuse(reason, "object references are not allowed");
		}

		const Scriptable* target = CommandDetail::FindScriptable(game, cmd.target);
		if (cmd.target && !target) return Refuse(reason, "target does not exist");
		if (cmd.actors.empty()) return Refuse(reason, "no actor");

		Point point = (cmd.flags & CommandFlag::Point) ? cmd.point : action->pointParameter;
		ResRef resref = (cmd.flags & CommandFlag::ResRef) ? cmd.resref : action->resref0Parameter;
		int int0 = (cmd.flags & CommandFlag::Int0) ? cmd.ints[0] : action->int0Parameter;

		for (ieDword id : cmd.actors) {
			Actor* actor = CommandDetail::FindCommandable(game, id);
			if (!actor) return Refuse(reason, "actor not under the players' control");
			const Map* map = actor->GetCurrentArea();
			if (!map) return Refuse(reason, "actor in no area");
			if (target && target->GetCurrentArea() != map) return Refuse(reason, "target in another area");
			if ((name.find("Point") != std::string::npos || (cmd.flags & (CommandFlag::Point | CommandFlag::SetDestination))) && !PointInside(map, point)) {
				return Refuse(reason, "point outside the area");
			}
			if (name == "BashDoor") {
				ieVariable obj(action->variable0Parameter);
				if (!map->TMap->GetDoor(obj) && !map->TMap->GetContainer(obj)) return Refuse(reason, "no such door or container");
			}
			if (name.rfind("Spell", 0) == 0 || name == "NIDSpecial6" || name == "NIDSpecial7") {
				if (!HasSpell(actor, resref)) return Refuse(reason, "spell not available to the actor");
			}
			if (name.rfind("UseItem", 0) == 0 || name == "NIDSpecial5") {
				if (!HasItemIn(actor, int0)) return Refuse(reason, "no item in that slot");
			}
		}
		return true;
	}

	bool CheckPeerVariable(const Command& cmd, std::string* reason)
	{
		size_t colon = cmd.text.find(':');
		std::string name = colon == std::string::npos ? std::string() : cmd.text.substr(colon + 1);
		for (const char* allowed : PeerVariables) {
			if (name == allowed) return true;
		}
		return Refuse(reason, "variable not allowed: " + cmd.text);
	}

	// the whole batch being checked (CheckBatchPart's), for the rules that look past the earlier parts
	const std::vector<Command>*& CheckedBatch()
	{
		static const std::vector<Command>* batch = nullptr;
		return batch;
	}

	// DualClass.DCMainDonePress as one batch: it marks the actor's (first) old class
	bool DualClassBatch(const Actor* actor)
	{
		const std::vector<Command>* batch = CheckedBatch();
		if (!batch || (actor->GetBase(IE_MC_FLAGS) & MC_WAS_ANY)) return false;
		return std::any_of(batch->begin(), batch->end(), [actor](const Command& part) {
			return part.verb == CommandVerb::SetStat && part.actors.size() == 1 && part.actors[0] == actor->GetGlobalID() &&
				part.ints[0] == int32_t(IE_MC_FLAGS) && (ieDword(part.ints[1]) & MC_WAS_ANY);
		});
	}

	bool CheckPeerLevelUp(const Game& game, const Command& cmd, const std::vector<Command>* earlier, std::string* reason)
	{
		const Actor* actor = cmd.actors.size() == 1 ? CommandDetail::FindCommandable(game, cmd.actors[0]) : nullptr;
		if (!actor || !actor->InParty) return Refuse(reason, "not a party member under the players' control");
		if (cmd.target || !cmd.resref.IsEmpty() || cmd.ints[0] || cmd.ints[1] || cmd.ints[2] || cmd.ints[3]) return Refuse(reason, "level-up arguments");
		// it opens its batch: the spells and HLAs picked follow it
		if (earlier && !earlier->empty()) return Refuse(reason, "the level-up must open its batch");
		SessionLevelUp::Choices choices;
		std::string why;
		if (!SessionLevelUp::Decode(cmd.text, choices, &why) || !SessionLevelUp::Check(*actor, choices, &why)) return Refuse(reason, "level-up: " + why);
		return true;
	}

	// the stat's base value before cmd: what an earlier part of its batch set, else the actor's
	ieDword PreviousStat(const Actor* actor, unsigned int stat, const std::vector<Command>* earlier)
	{
		if (earlier) {
			for (auto it = earlier->rbegin(); it != earlier->rend(); ++it) {
				if (it->verb == CommandVerb::SetStat && it->ints[0] == int32_t(stat) && !it->actors.empty() && it->actors[0] == actor->GetGlobalID()) {
					return ieDword(it->ints[1]);
				}
			}
		}
		if (stat == IE_TOHIT) return ieDword(actor->ToHit.GetBase());
		return actor->GetBase(stat);
	}

	bool InRange(int32_t value, int32_t low, int32_t high, std::string* reason)
	{
		if (value < low || value > high) return Refuse(reason, "stat value out of range");
		return true;
	}

	// GemRB.SetPlayerStat from a non-host seat: only the stats the level-up, dual-class, record
	// and spellbook windows change during play, on a party member the seat commands, within
	// bounds (fork/CLIENT.md §10). The level-up arithmetic itself is not redone here.
	bool CheckPeerStat(const Game& game, const Command& cmd, const std::vector<Command>* earlier, std::string* reason)
	{
		const Actor* actor = cmd.actors.size() == 1 ? CommandDetail::FindCommandable(game, cmd.actors[0]) : nullptr;
		if (!actor || !actor->InParty) return Refuse(reason, "not a party member under the players' control");
		if (cmd.ints[2] != 0 && cmd.ints[2] != 1) return Refuse(reason, "stat flags");
		if (cmd.ints[0] < 0) return Refuse(reason, "no such stat");
		const unsigned int stat = unsigned(cmd.ints[0]);
		const int32_t value = cmd.ints[1];

		if (stat & CommandDetail::MemorizableSlotsStat) {
			if ((stat & ~(CommandDetail::MemorizableSlotsStat | 0xFFu)) || value < 0 || ieDword(value) > CommandDetail::MaxMemorizableSlots) {
				return Refuse(reason, "memorizable slots out of range");
			}
			return true;
		}
		if (stat & CommandDetail::ExtraSettingsStat) {
			// the modal feats' levels (Spellbook.py: expertise, power attack, ...)
			if (stat & ~(CommandDetail::ExtraSettingsStat | 0xFu)) return Refuse(reason, "no such setting");
			return InRange(value, 0, 5, reason);
		}
		if (stat >= MAX_STATS) return Refuse(reason, "no such stat");

		const bool thirdEdition = core->HasFeature(GFFlags::RULES_3ED);
		const ieDword previous = PreviousStat(actor, stat, earlier);
		// where the simulation computes level-ups (LevelUp), a peer may not improve these itself
		const bool bounded = CommandDetail::LevelUpStatsBounded(actor);
		const bool gain = int64_t(value) > int64_t(previous);
		const char* computed = "a level-up's gains come from the LevelUp command";
		switch (stat) {
			case IE_HITPOINTS:
			case IE_MAXHITPOINTS:
				// a level's (or toughness') gain, or less
				if (value < 0 || int64_t(value) > int64_t(previous) + 255) return Refuse(reason, "hit points out of range");
				if (gain && !bounded) return Refuse(reason, computed);
				return true;
			case IE_TOHIT:
				if (!bounded && int64_t(value) < int64_t(previous)) return Refuse(reason, computed);
				return InRange(value, 0, 40, reason);
			case IE_SAVEVSDEATH:
			case IE_SAVEVSWANDS:
			case IE_SAVEVSPOLY:
			case IE_SAVEVSBREATH:
			case IE_SAVEVSSPELL:
				if (!bounded && int64_t(value) < int64_t(previous)) return Refuse(reason, computed);
				return InRange(value, 0, 40, reason);
			case IE_LEVEL:
			case IE_LEVEL2:
			case IE_LEVEL3:
				{
					if (!InRange(value, 0, 50, reason)) return false;
					if (ieDword(value) <= previous) return true;
					if (!bounded) return Refuse(reason, computed);
					// a gain: only to a level the experience makes due (XP after the batch's earlier parts)
					ieDword xp = PreviousStat(actor, IE_XP, earlier);
					if (core->HasFeature(GFFlags::PST_STATE_FLAGS)) {
						xp = std::max({ xp, PreviousStat(actor, IE_XP_MAGE, earlier), PreviousStat(actor, IE_XP_THIEF, earlier) });
					}
					const int due = CommandDetail::LevelDue(actor, xp);
					if (due >= 0 && value > due) return Refuse(reason, "a level the experience does not give");
					return true;
				}
			case IE_LORE:
			case IE_LOCKPICKING:
			case IE_STEALTH:
			case IE_TRAPS:
			case IE_PICKPOCKET:
			case IE_TRACKING:
			case IE_HIDEINSHADOWS:
			case IE_DETECTILLUSIONS:
			case IE_SETTRAPS:
				if (gain && !bounded) return Refuse(reason, computed);
				return InRange(value, 0, 255, reason);
			case IE_FREESLOTS: // pst's proficiency points
				return InRange(value, 0, 255, reason);
			case IE_HATEDRACE:
				return InRange(value, 0, 255, reason);
			case IE_IDENTIFYMODE: // the spell's identify mode ends
				return InRange(value, 0, 0, reason);
			case IE_XP:
				// dual-classing resets it; the GUI never adds experience
				if (value < 0 || ieDword(value) > previous) return Refuse(reason, "experience may only drop");
				return true;
			case IE_MC_FLAGS:
				// dual-classing marks the old class
				if ((ieDword(value) & previous) != previous || (ieDword(value) & ~previous & ~ieDword(MC_WAS_ANY))) {
					return Refuse(reason, "only an old class may be marked");
				}
				// one old class: a character dual-classes once
				if ((ieDword(value) & ~previous & MC_WAS_ANY) && ((previous & MC_WAS_ANY) || actor->GetBase(IE_MC_FLAGS) & MC_WAS_ANY)) {
					return Refuse(reason, "already dual-classed");
				}
				return true;
			case IE_CLASS:
				{
					// level-up re-applies the class (0, then itself); dual-classing combines the
					// single old class with one new one
					const ieDword current = actor->GetBase(IE_CLASS);
					if (value == 0 || ieDword(value) == current || ieDword(value) == previous) return true;
					const int oldMask = Actor::ClassMultiMask(current);
					const int newMask = value > 0 ? Actor::ClassMultiMask(ieDword(value)) : -1;
					if (oldMask != 0 || newMask <= 0 || current > 31 || !(newMask & (1 << (current - 1)))) {
						return Refuse(reason, "not a dual-class of the current class");
					}
					int classes = 0;
					for (int bits = newMask; bits; bits &= bits - 1) ++classes;
					if (classes != 2) return Refuse(reason, "not a dual-class of the current class");
					return true;
				}
			default:
				break;
		}
		if (stat >= IE_PROFICIENCYBASTARDSWORD && stat <= IE_PROFICIENCYCLUB && !thirdEdition) {
			// bg2 keeps the old class's stars in bits 3-5 (LUProfsSelection.ProfsSave)
			if (gain && !bounded) return Refuse(reason, computed);
			return InRange(value, 0, DualClassBatch(actor) ? 0x3f : 5, reason);
		}
		if (stat >= IE_METAL_COLOR && stat <= IE_HAIR_COLOR) { // the paper doll's colours
			return InRange(value, 0, 255, reason);
		}
		if (thirdEdition) {
			// iwd2's level-up: skills, racial enemies, class levels, resistances, kits, flags
			if (stat >= IE_ALCHEMY && stat <= IE_MAGICDEVICE) return InRange(value, 0, 255, reason);
			if (stat == IE_UNUSED_SKILLPTS) return InRange(value, 0, 255, reason);
			if (stat >= IE_HATEDRACE2 && stat <= IE_HATEDRACE8) return InRange(value, 0, 255, reason);
			if (stat >= IE_LEVELBARBARIAN && stat <= IE_LEVELCLASS13) return InRange(value, 0, 30, reason);
			if (stat >= IE_RESISTFIRE && stat <= IE_RESISTMISSILE) return InRange(value, 0, 100, reason);
			if (stat == IE_KIT || stat == IE_SPECFLAGS) {
				// only adding a kit, or locking a class out (SPECF_MONKOFF, SPECF_PALADINOFF)
				const ieDword added = ieDword(value) & ~previous;
				if ((ieDword(value) & previous) != previous) return Refuse(reason, "flags may only be added");
				if (stat == IE_SPECFLAGS && (added & ~ieDword(SPECF_MONKOFF | SPECF_PALADINOFF))) return Refuse(reason, "flags may only be added");
				if (stat == IE_KIT && (added & (added - 1))) return Refuse(reason, "one kit at a time");
				return true;
			}
		}
		return Refuse(reason, "stat not changed by the GUI in play");
	}
}

namespace CommandDetail {

	bool LevelUpStatsBounded(const Actor* actor)
	{
		if (!SessionLevelUp::Supported() || DualClassBatch(actor)) return true;
		// PerClassLevelUp.Eligible: single classes (and per-class characters) level up in the GUI
		if (FifthEditionRules::Active().perClassLevels) {
			if (!actor->CurrentClassLevels5e().Taken().empty()) return true;
			if (Actor::ClassMultiMask(actor->GetBase(IE_CLASS)) == 0 && !(actor->GetBase(IE_MC_FLAGS) & MC_WAS_ANY)) return true;
		}
		return false;
	}

	const Command* EarlierLevelUp(const Actor* actor, const std::vector<Command>* earlier)
	{
		if (!earlier || !actor) return nullptr;
		for (const Command& part : *earlier) {
			if (part.verb == CommandVerb::LevelUp && part.actors.size() == 1 && part.actors[0] == actor->GetGlobalID()) return &part;
		}
		return nullptr;
	}
}

bool IsPeerAllowedAction(const std::string& actionName) noexcept
{
	for (const char* allowed : PeerActions) {
		if (actionName == allowed) return true;
	}
	return false;
}

namespace {

	bool CheckPeer(const Game& game, const Command& cmd, const std::vector<Command>* earlier, std::string* reason);
	bool CheckBatchPart(const Game& game, const std::vector<Command>& parts, size_t index, std::string* reason);
}

bool CheckPeerCommand(const Game& game, const Command& cmd, std::string* reason)
{
	// a session server's seats command only their own party members (fork/CLIENT.md §10a)
	if (game.GetCommandQueue().seatOwnership && !CommandDetail::CheckSeatOwnership(game, cmd, reason)) return false;
	// and only what the host allows them (fork/CLIENT.md §10b)
	if (game.GetCommandQueue().seatOwnership && !CommandDetail::CheckSeatPermissions(game, cmd, reason)) return false;
	return CheckPeer(game, cmd, nullptr, reason);
}

namespace {

	bool CheckPeer(const Game& game, const Command& cmd, const std::vector<Command>* earlier, std::string* reason)
	{
		if (cmd.text.size() > MaxPeerText && cmd.verb != CommandVerb::Batch && cmd.verb != CommandVerb::JournalEntry) return Refuse(reason, "text too long");
		static_assert(SessionLevelUp::MaxChoices <= MaxPeerText, "a level-up's choices fit a peer's text");
		switch (cmd.verb) {
			case CommandVerb::Action:
				return CheckPeerAction(game, cmd, reason);
			case CommandVerb::UseItem:
				{
					const Actor* actor = cmd.actors.empty() ? nullptr : game.GetActorByGlobalID(cmd.actors[0]);
					if (!actor || !HasItemIn(actor, cmd.ints[0])) return Refuse(reason, "no item in that slot");
					// what the GUI sends (GemRB.UseItem, GemRB.HasSpecialItem): no free charges or hits
					if (cmd.ints[2] & ~(UI_SILENT | UI_FAKE | UI_NOAURA)) return Refuse(reason, "item use flags");
					return true;
				}
			case CommandVerb::ApplySpell:
				return CommandDetail::CheckPeerApplySpell(game, cmd, earlier, reason);
			case CommandVerb::LearnSpell:
				// in a batch, CheckBatchPart() sees the whole batch (the scroll that is used, the level gained)
				return CommandDetail::CheckPeerLearnSpell(game, cmd, nullptr, 0, reason);
			case CommandVerb::ApplyEffect:
				return CommandDetail::CheckPeerEffect(game, cmd, earlier, reason);
			case CommandVerb::PrepareSpontaneousCast:
				return CommandDetail::CheckSpontaneousCast(game, cmd, reason);
			case CommandVerb::Bag:
				return CommandDetail::CheckBag(game, cmd, false, reason);
			case CommandVerb::JournalEntry:
				return CommandDetail::CheckPeerJournalEntry(game, cmd, reason);
			case CommandVerb::DismissTextScreen:
				// any seat: the open screen's serial or a no-op (fork/CLIENT.md §8a)
				if (!cmd.actors.empty() || cmd.target || cmd.ints[0] <= 0 || cmd.ints[1] || cmd.ints[2] || cmd.ints[3] || !cmd.text.empty() || !cmd.resref.IsEmpty()) {
					return Refuse(reason, "text screen serial");
				}
				return true;
			case CommandVerb::SaveGame:
			case CommandVerb::LoadGame:
			case CommandVerb::NewGame:
			case CommandVerb::CreateCharacter:
			case CommandVerb::RollAbilities:
			case CommandVerb::StartGame:
			case CommandVerb::CharacterAsset:
			case CommandVerb::ConvertImport:
				return CheckSessionCommand(cmd, reason);
			case CommandVerb::AssignSeat:
				// the host hands party members to the seats; a leaving seat's go back (the session's own)
				if (cmd.seat != Game::HostSeat && cmd.seat != CommandQueue::SessionSeat) return Refuse(reason, "host only");
				return CommandDetail::CheckAssignSeat(game, cmd, reason);
			case CommandVerb::SetPermissions:
				// the host manages what the seats may do (fork/CLIENT.md §10b)
				if (cmd.seat != Game::HostSeat) return Refuse(reason, "host only");
				return CommandDetail::CheckSetPermissions(game, cmd, reason);
			case CommandVerb::LeaveParty:
			case CommandVerb::EndCutScene:
				// they change the party and the game flow for every seat (fork/CLIENT.md §10)
				return Refuse(reason, "host only");
			case CommandVerb::StoreItem:
				return CommandDetail::CheckPeerStoreItem(game, cmd, reason);
			case CommandVerb::ConsolidateLoot:
				if (cmd.actors.size() != 1 || cmd.target || !CommandDetail::FindCommandable(game, cmd.actors[0])) {
					return Refuse(reason, "no such commandable actor");
				}
				return true;
			case CommandVerb::PartyGold:
				// the stores price their trades on the server; a peer may only show the gold (bg1's feedback)
				if (cmd.ints[0] != 0) return Refuse(reason, "gold changes only through the stores");
				return true;
			case CommandVerb::SetVariable:
				return CheckPeerVariable(cmd, reason);
			case CommandVerb::Script:
				if (cmd.ints[0] == int32_t(ScriptOp::RevealArea)) return true;
				if (cmd.ints[0] == int32_t(ScriptOp::ExecuteString)) {
					Command action = Command::Action(cmd.actors.empty() ? 0 : cmd.actors[0], cmd.text, 0, cmd.target);
					action.actors = cmd.actors;
					return CheckPeerAction(game, action, reason);
				}
				return Refuse(reason, "host-only script operation");
			case CommandVerb::SetStat:
				return CheckPeerStat(game, cmd, earlier, reason);
			case CommandVerb::InventoryItem:
				{
					const Actor* actor = cmd.actors.empty() ? nullptr : game.GetActorByGlobalID(cmd.actors[0]);
					if (!actor || !HasItemIn(actor, cmd.ints[0])) return Refuse(reason, "no item in that slot");
					// what the inventory and spellbook windows do: mark identified, destroy a scribed scroll
					if (cmd.ints[3] == 0 && (cmd.ints[1] != int32_t(IE_INV_ITEM_IDENTIFIED) || cmd.ints[2] != int32_t(BitOp::OR))) {
						return Refuse(reason, "only identifying");
					}
					if (cmd.ints[3] != 0 && cmd.ints[3] != 1) return Refuse(reason, "unknown item operation");
					const CREItem* item = actor->inventory.GetSlotItem(ieDword(cmd.ints[0]));
					if (cmd.ints[3] == 1 && item && Unique5e::Protected(*item)) return Refuse(reason, "a unique item is never destroyed");
					return true;
				}
			case CommandVerb::PlayerSetting:
				// the record screen's customisation: the AI script, the sound set (plain names only)
				if (cmd.ints[0] == 0) {
					if (cmd.ints[1] != SCR_CLASS) return Refuse(reason, "only the class script slot");
					return true;
				}
				if (cmd.ints[0] == 1) {
					if (cmd.text.size() > 32) return Refuse(reason, "sound set name too long");
					for (char c : cmd.text) {
						if (!isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-' && c != '#') return Refuse(reason, "sound set name");
					}
					return true;
				}
				return Refuse(reason, "unknown setting");
			case CommandVerb::LevelUp:
				return CheckPeerLevelUp(game, cmd, earlier, reason);
			case CommandVerb::TakeClassLevel:
				// the level-up rules (switch, prerequisites, caps, XP) are checked when applied
				if (cmd.ints[0] <= 0 || !FifthEditionRules::IsPerClassClass(ieDword(cmd.ints[0]))) {
					return Refuse(reason, "not a class for per-class levels");
				}
				if (cmd.actors.empty() || !CommandDetail::FindCommandable(game, cmd.actors[0])) {
					return Refuse(reason, "no such commandable actor");
				}
				return true;
			case CommandVerb::Batch:
				{
					std::vector<uint8_t> bytes(cmd.text.begin(), cmd.text.end());
					std::vector<Command> parts;
					if (!DeserializeCommands(bytes, parts)) return Refuse(reason, "malformed batch");
					for (Command& part : parts) {
						if (part.verb == CommandVerb::Batch) return Refuse(reason, "nested batch");
						part.seat = cmd.seat;
					}
					const std::vector<Command>* outer = CheckedBatch();
					CheckedBatch() = &parts;
					bool ok = true;
					for (size_t i = 0; i < parts.size() && ok; ++i) {
						ok = CheckBatchPart(game, parts, i, reason);
					}
					CheckedBatch() = outer;
					return ok;
				}
			case CommandVerb::Reaction5e:
			case CommandVerb::ReactionSetting5e:
			case CommandVerb::Disengage5e:
			case CommandVerb::Upcast5e:
			case CommandVerb::GameOption5e:
			case CommandVerb::ChooseFeature5e:
			case CommandVerb::EndTurn5e:
			case CommandVerb::SwitchTurnBased5e:
			case CommandVerb::Prepare5e:
				return CommandDetail::CheckPeerCombat5e(game, cmd, reason);
			case CommandVerb::None:
			case CommandVerb::Count:
				return Refuse(reason, "unknown verb");
			default:
				// the other verbs validate their arguments when applied
				return true;
		}
	}

	bool CheckBatchPart(const Game& game, const std::vector<Command>& parts, size_t index, std::string* reason)
	{
		const Command& part = parts[index];
		if (part.verb == CommandVerb::LearnSpell) {
			if (part.text.size() > MaxPeerText) return Refuse(reason, "text too long");
			return CommandDetail::CheckPeerLearnSpell(game, part, &parts, index, reason);
		}
		const std::vector<Command> before(parts.begin(), parts.begin() + std::ptrdiff_t(index));
		if (part.verb == CommandVerb::ApplySpell) {
			if (part.text.size() > MaxPeerText) return Refuse(reason, "text too long");
			return CommandDetail::CheckPeerApplySpell(game, part, &before, reason, index + 1 < parts.size() ? &parts[index + 1] : nullptr);
		}
		return CheckPeer(game, part, &before, reason);
	}
}

bool IsSessionVerb(CommandVerb verb)
{
	switch (verb) {
		case CommandVerb::SaveGame:
		case CommandVerb::LoadGame:
		case CommandVerb::NewGame:
		case CommandVerb::CreateCharacter:
		case CommandVerb::RollAbilities:
		case CommandVerb::StartGame:
		case CommandVerb::CharacterAsset:
		case CommandVerb::ConvertImport:
			return true;
		default:
			return false;
	}
}

bool CheckSessionCommand(const Command& cmd, std::string* reason)
{
	const bool host = cmd.seat == Game::HostSeat || cmd.seat == CommandQueue::SessionSeat;
	const bool noObjects = cmd.actors.empty() && !cmd.target && cmd.resref.IsEmpty() && !cmd.flags;
	switch (cmd.verb) {
		case CommandVerb::SaveGame:
			// any seat (co-op); a name, not a path: the server makes the folder
			if (!noObjects || cmd.ints[0] < 0 || cmd.ints[0] > 1 || cmd.ints[1] < 0 || cmd.ints[2] || cmd.ints[3] ||
			    cmd.text.size() > 64 || (cmd.ints[0] == 0 && cmd.text.empty()) ||
			    cmd.text.find_first_of("/\\:") != std::string::npos || HasControlCharacter(cmd.text)) {
				return Refuse(reason, "save name");
			}
			return true;
		case CommandVerb::LoadGame:
			// a savegame folder of the server's, by name
			if (!noObjects || cmd.ints[0] || cmd.ints[1] || cmd.ints[2] || cmd.ints[3] ||
			    cmd.text.empty() || cmd.text.size() > 80 || cmd.text.find_first_of("/\\:") != std::string::npos || cmd.text[0] == '.' ||
			    HasControlCharacter(cmd.text)) {
				return Refuse(reason, "savegame folder name");
			}
			return true;
		case CommandVerb::NewGame:
			// it ends the game for every seat, as the host's start menu does; 0 SoA, 1 ToB, 2 Baldur's Gate,
			// 3 Siege of Dragonspear
			if (!host) return Refuse(reason, "host only");
			if (!noObjects || cmd.ints[0] < 0 || cmd.ints[0] > 3 || cmd.ints[1] || cmd.ints[2] || cmd.ints[3]) {
				return Refuse(reason, "new game campaign");
			}
			// the 5e host options (FifthEditionRules::HostOptions::Encode)
			if (cmd.text.size() > 512 || !FifthEditionRules::HostOptions().Decode(cmd.text)) return Refuse(reason, "new game options");
			return true;
		case CommandVerb::StartGame:
			if (!host) return Refuse(reason, "host only");
			if (!noObjects || cmd.ints[0] || cmd.ints[1] || cmd.ints[2] || cmd.ints[3] || !cmd.text.empty()) {
				return Refuse(reason, "start game fields");
			}
			return true;
		case CommandVerb::RollAbilities:
			// table row names: the server looks them up (and refuses what it does not find)
			if (!noObjects || cmd.ints[0] < 0 || cmd.ints[0] > 1023 || cmd.ints[1] || cmd.ints[2] || cmd.ints[3] ||
			    cmd.text.empty() || cmd.text.size() > 64 ||
			    !std::all_of(cmd.text.begin(), cmd.text.end(), [](char c) { return std::isalnum(uint8_t(c)) || c == '_' || c == ','; })) {
				return Refuse(reason, "ability roll fields");
			}
			return true;
		case CommandVerb::CreateCharacter:
			// the description is parsed and checked by the server (SessionCharGen::Decode, Validate)
			if (!noObjects || cmd.ints[0] || cmd.ints[1] || cmd.ints[2] || cmd.ints[3] || cmd.text.empty() ||
			    cmd.text.size() > MaxCharacterDescription || cmd.text.find('\0') != std::string::npos) {
				return Refuse(reason, "character description");
			}
			return true;
		case CommandVerb::ConvertImport:
			// an import name (SessionCharGen::ValidImportName): the server reads its own copy or the seat's upload
			if (!noObjects || cmd.ints[0] || cmd.ints[1] || cmd.ints[2] || cmd.ints[3] || !SessionCharGen::ValidImportName(cmd.text)) {
				return Refuse(reason, "import name");
			}
			return true;
		case CommandVerb::CharacterAsset:
			// the bytes are checked by the server once the file is complete (SessionAssets::TakeChunk)
			if (!noObjects || !SessionAssets::CheckChunkFields(cmd.ints[0], cmd.ints[1], cmd.ints[2], cmd.ints[3], cmd.text.size())) {
				return Refuse(reason, "upload fields");
			}
			return true;
		default:
			return true;
	}
}
}
