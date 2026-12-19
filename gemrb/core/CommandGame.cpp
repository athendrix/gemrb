// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The last of the M4 left-overs as commands (fork/CLIENT.md §10): the journal's player notes,
// leaving the party and ending the cutscene mode (both host only).
// A note's text travels in the command and becomes game state (Game::AddPlayerNote): its strref
// is a function of the notes alone, it is hashed and saved with the simulation sidecar, and it
// reaches the clients with the game detail. Nothing is written to the TLK or its override.

#include "ie_stats.h"

#include "CommandVerbs.h"
#include "Game.h"
#include "Interface.h"

#include "GameScript/GameScript.h"
#include "Scriptable/Actor.h"

#include <algorithm>

namespace GemRB {

namespace CommandDetail {

	namespace {

		bool Refuse(std::string* reason, const char* why)
		{
			if (reason) *reason = why;
			return false;
		}

		// what GUIJRNL sends: a section of the journal, a chapter, a feedback string of the TLK
		bool JournalArguments(const Command& cmd, std::string* reason)
		{
			if (cmd.ints[0] < 0 || cmd.ints[0] > int32_t(JournalSection::UserBit)) return Refuse(reason, "journal section");
			if (cmd.ints[1] < -1 || cmd.ints[1] > 255) return Refuse(reason, "journal chapter");
			if (cmd.ints[2] < -1 || (cmd.ints[2] >= 0 && ieDword(cmd.ints[2]) >= Game::PlayerNoteBase)) return Refuse(reason, "feedback string");
			return true;
		}

	}

	bool CheckPeerJournalEntry(const Game&, const Command& cmd, std::string* reason)
	{
		// a peer writes notes; adding or deleting strrefs is the host's (scripts, the console)
		if (cmd.text.empty()) return Refuse(reason, "journal strrefs are host only");
		if (!cmd.actors.empty() || cmd.target || !cmd.resref.IsEmpty() || cmd.ints[3]) return Refuse(reason, "journal note arguments");
		if (!Game::ValidPlayerNote(cmd.text)) return Refuse(reason, "journal note text");
		return JournalArguments(cmd, reason);
	}

	bool ApplyJournalEntry(Game& game, const Command& cmd)
	{
		const ieStrRef feedback = cmd.ints[2] < 0 ? ieStrRef::INVALID : ieStrRef(cmd.ints[2]);
		if (cmd.text.empty() && cmd.ints[0] == -1) {
			const ieStrRef strref = ieStrRef(cmd.ints[3]);
			game.DeleteJournalEntry(strref);
			game.DeletePlayerNote(strref);
			return true;
		}
		if (!JournalArguments(cmd, nullptr)) return false;
		ieStrRef strref = ieStrRef(cmd.ints[3]);
		if (!cmd.text.empty()) {
			strref = game.AddPlayerNote(cmd.text);
			if (strref == ieStrRef::INVALID) return false;
		}
		ieDword chapter = ieDword(cmd.ints[1]);
		if (cmd.ints[1] == -1) chapter = game.GetGlobal("CHAPTER", -1);
		game.AddJournalEntry(strref, JournalSection(cmd.ints[0]), ieByte(chapter), feedback);
		return true;
	}

	bool ApplyLeaveParty(Game& game, const Command& cmd)
	{
		Actor* actor = cmd.actors.size() == 1 ? game.GetActorByGlobalID(cmd.actors[0]) : nullptr;
		if (!actor || !actor->InParty || cmd.ints[0] < 0 || cmd.ints[0] > 2) return false;
		if (cmd.ints[0]) {
			if (cmd.ints[0] == 2) {
				GameScript::SetLeavePartyDialogFile(actor, nullptr);
			}
			if (actor->GetBase(IE_HITPOINTS) > 0) {
				actor->Stop();
				actor->AddAction("Dialogue([PC])");
			}
		}
		game.LeaveParty(actor, false);
		return true;
	}

	bool ApplyEndCutScene(const Command&)
	{
		core->SetCutSceneMode(false);
		return true;
	}

	// --- seats (fork/CLIENT.md §10a) ---------------------------------------------------------

	namespace {
		bool RefuseSeat(std::string* reason, const char* why)
		{
			if (reason) *reason = why;
			return false;
		}

		bool SeatInRange(int32_t seat)
		{
			return seat >= 0 && seat < int32_t(Game::MaxSeats);
		}
	}

	bool CheckAssignSeat(const Game& game, const Command& cmd, std::string* reason)
	{
		if (cmd.target || !cmd.text.empty() || !cmd.resref.IsEmpty() || cmd.flags || !cmd.point.IsZero() || cmd.ints[2] || cmd.ints[3]) {
			return RefuseSeat(reason, "unexpected arguments");
		}
		if (!SeatInRange(cmd.ints[0])) return RefuseSeat(reason, "no such seat");
		if (cmd.actors.empty()) {
			// a seat's party back to the host
			if (cmd.ints[0] != Game::HostSeat || !SeatInRange(cmd.ints[1])) return RefuseSeat(reason, "a seat's party goes back to the host");
			return true;
		}
		if (cmd.ints[1]) return RefuseSeat(reason, "unexpected arguments");
		for (size_t i = 0; i < cmd.actors.size(); ++i) {
			const Actor* actor = game.GetActorByGlobalID(cmd.actors[i]);
			if (!actor || !actor->InParty || game.InParty(actor) < 0) return RefuseSeat(reason, "not a party member");
			if (std::find(cmd.actors.begin(), cmd.actors.begin() + std::ptrdiff_t(i), cmd.actors[i]) != cmd.actors.begin() + std::ptrdiff_t(i)) {
				return RefuseSeat(reason, "a party member named twice");
			}
		}
		return true;
	}

	bool ApplyAssignSeat(Game& game, const Command& cmd, int& changed)
	{
		changed = 0;
		std::string reason;
		if (!CheckAssignSeat(game, cmd, &reason)) {
			Log(WARNING, "Command", "Seat assignment refused: {}: {}", reason, cmd.dump());
			return false;
		}
		if (cmd.actors.empty()) {
			changed = int(game.ReleaseSeat(uint8_t(cmd.ints[1])));
		} else {
			for (ieDword id : cmd.actors) {
				if (game.SeatOf(id) == uint8_t(cmd.ints[0])) continue;
				game.AssignSeat(id, uint8_t(cmd.ints[0]));
				++changed;
			}
		}
		if (changed) core->SetEventFlag(EF_PORTRAIT); // who commands whom shows on the portraits
		return true;
	}

	bool CheckSetPermissions(const Game&, const Command& cmd, std::string* reason)
	{
		if (!cmd.actors.empty() || cmd.target || !cmd.text.empty() || !cmd.resref.IsEmpty() || cmd.flags || !cmd.point.IsZero() || cmd.ints[2] || cmd.ints[3]) {
			return RefuseSeat(reason, "unexpected arguments");
		}
		if (!SeatInRange(cmd.ints[0])) return RefuseSeat(reason, "no such seat");
		if (cmd.ints[0] == Game::HostSeat) return RefuseSeat(reason, "the host's seat has every permission");
		if (cmd.ints[1] < 0 || cmd.ints[1] > int32_t(SeatPermission::All)) return RefuseSeat(reason, "unknown permissions");
		return true;
	}

	bool ApplySetPermissions(Game& game, const Command& cmd)
	{
		std::string reason = "host only";
		if (cmd.seat != Game::HostSeat || !CheckSetPermissions(game, cmd, &reason)) {
			Log(WARNING, "Command", "Permissions refused: {}: {}", reason, cmd.dump());
			return false;
		}
		const uint8_t seat = uint8_t(cmd.ints[0]);
		if (game.SeatPermissions(seat) == uint8_t(cmd.ints[1])) return true;
		game.SetSeatPermissions(seat, uint8_t(cmd.ints[1]));
		core->SetEventFlag(EF_PORTRAIT); // the party control window shows them
		return true;
	}

	namespace {
		// the verbs that move items (inventory, ground, containers): SeatPermission::OthersInventory lets a seat name
		// the party members of other seats in them
		bool InventoryVerb(CommandVerb verb)
		{
			return verb == CommandVerb::PickUpItem || verb == CommandVerb::DropItem || verb == CommandVerb::ContainerItem;
		}

		bool SeatCommands(const Game& game, ieDword id, uint8_t seat, std::string* reason, bool anyPartyMember = false)
		{
			const Actor* actor = game.GetActorByGlobalID(id);
			if (!actor) {
				if (reason) *reason = fmt::format("no actor {}", id);
				return false;
			}
			if (actor->InParty) {
				if (game.SeatOf(actor) == seat || anyPartyMember) return true;
				if (reason) *reason = fmt::format("actor {} belongs to another seat", id);
				return false;
			}
			// charmed creatures and summons answer to every seat
			if (actor->GetStat(IE_EA) <= EA_CHARMED) return true;
			if (reason) *reason = fmt::format("actor {} is not under the players' control", id);
			return false;
		}
	}

	bool DropWouldDisplace(const Game& game, const Command& cmd, ieDword id)
	{
		const Actor* actor = game.GetActorByGlobalID(id);
		if (!actor || !actor->InParty || game.SeatOf(actor) == cmd.seat) return false;
		const int slot = cmd.ints[0];
		if (slot < 0 || size_t(slot) > core->GetInventorySize()) return false;
		const CREItem* there = actor->inventory.GetSlotItem(core->QuerySlot(unsigned(slot)));
		if (!there) return false;
		// the same item stacks on it; anything else would be swapped out
		const CREItem* held = game.GetHeldItem(cmd.seat);
		return !held || held->ItemResRef != there->ItemResRef;
	}

	bool CheckSeatOwnership(const Game& game, const Command& cmd, std::string* reason)
	{
		// the host hands party members over; whom it names are not commanded by it
		if (cmd.verb == CommandVerb::AssignSeat) return true;
		// with SeatPermission::OthersInventory a seat moves the items of every party member
		const bool others = InventoryVerb(cmd.verb) && game.SeatMay(cmd.seat, SeatPermission::OthersInventory);
		// without it a seat may still GIVE: put what it holds into another seat's party member (nothing is taken
		// out of it, or displaced: ApplyDropItem refuses a swap too)
		const bool give = cmd.verb == CommandVerb::DropItem && !others;
		for (ieDword id : cmd.actors) {
			if (!SeatCommands(game, id, cmd.seat, reason, others || give)) return false;
			if (give && DropWouldDisplace(game, cmd, id)) {
				if (reason) *reason = fmt::format("actor {} belongs to another seat: the item would swap with theirs", id);
				return false;
			}
		}
		switch (cmd.verb) {
			case CommandVerb::DropItem:
				// the party member handing the item over (the receiver itself, for the inventory window of another seat's member)
				if (cmd.target && !(give && !cmd.actors.empty() && cmd.target == cmd.actors[0]) &&
				    !SeatCommands(game, cmd.target, cmd.seat, reason, others)) {
					return false;
				}
				break;
			case CommandVerb::SwapPCs:
				for (size_t i = 0; i < 2; ++i) {
					const int slot = cmd.ints[i];
					const Actor* pc = slot >= 0 && slot < game.GetPartySize(false) ? game.GetPC(size_t(slot), false) : nullptr;
					if (!pc || game.SeatOf(pc) != cmd.seat) {
						if (reason) *reason = fmt::format("party slot {} is not this seat's", slot);
						return false;
					}
				}
				break;
			case CommandVerb::Batch:
				{
					std::vector<uint8_t> bytes(cmd.text.begin(), cmd.text.end());
					std::vector<Command> parts;
					if (!DeserializeCommands(bytes, parts)) {
						if (reason) *reason = "malformed batch";
						return false;
					}
					for (Command& part : parts) {
						if (part.verb == CommandVerb::Batch) {
							if (reason) *reason = "nested batch";
							return false;
						}
						part.seat = cmd.seat;
						if (!CheckSeatOwnership(game, part, reason)) return false;
					}
					break;
				}
			default:
				break;
		}
		return true;
	}

	namespace {
		bool Forbidden(std::string* reason, const char* what)
		{
			if (reason) *reason = fmt::format("the host has not allowed this seat to {}", what);
			return false;
		}

		// StoreItem's modes that spend the party's gold: a cure, a donation, a trade buying or identifying, a drink, a room
		bool SpendsGold(const Command& cmd)
		{
			switch (cmd.ints[3]) {
				case 3:
				case 4:
				case 6:
				case 7:
					return true;
				case 5:
					{
						const auto action = static_cast<StoreActionFlags>(cmd.ints[1]);
						return bool(action & (StoreActionFlags::Buy | StoreActionFlags::ID));
					}
				default:
					return false;
			}
		}

		bool StartsDialogue(const Command& cmd)
		{
			if (cmd.verb != CommandVerb::Action) return false;
			if (cmd.flags & CommandFlag::DialogTarget) return true;
			const std::string name = ActionName(cmd.text);
			return name == "Dialogue" || name == "Dialog" || name == "Interact" || name == "PlayerDialogue";
		}
	}

	bool CheckSeatPermissions(const Game& game, const Command& cmd, std::string* reason)
	{
		const uint8_t seat = cmd.seat;
		if (seat == Game::HostSeat || seat >= Game::MaxSeats) return true; // the host, the session's own commands
		switch (cmd.verb) {
			case CommandVerb::StoreItem:
				if (SpendsGold(cmd) && !game.SeatMay(seat, SeatPermission::StoreGold)) return Forbidden(reason, "spend the party's gold");
				break;
			case CommandVerb::Travel:
			case CommandVerb::ClickTravel:
			case CommandVerb::UseExit:
				if (!game.SeatMay(seat, SeatPermission::Travel)) return Forbidden(reason, "move the party to another area");
				break;
			case CommandVerb::Action:
				if (StartsDialogue(cmd) && !game.SeatMay(seat, SeatPermission::Dialogue)) return Forbidden(reason, "start conversations");
				break;
			case CommandVerb::Pause:
				if (!game.SeatMay(seat, SeatPermission::Pause)) return Forbidden(reason, "pause the game");
				break;
			case CommandVerb::LevelUp:
			case CommandVerb::TakeClassLevel:
			case CommandVerb::ChooseFeature5e:
			case CommandVerb::SetStat:
			case CommandVerb::PlayerSetting:
				if (!game.SeatMay(seat, SeatPermission::LevelUp)) return Forbidden(reason, "level up or change characters");
				break;
			case CommandVerb::SetPermissions:
				return Forbidden(reason, "manage permissions (host only)");
			case CommandVerb::Batch:
				{
					std::vector<uint8_t> bytes(cmd.text.begin(), cmd.text.end());
					std::vector<Command> parts;
					if (!DeserializeCommands(bytes, parts)) {
						if (reason) *reason = "malformed batch";
						return false;
					}
					for (Command& part : parts) {
						if (part.verb == CommandVerb::Batch) {
							if (reason) *reason = "nested batch";
							return false;
						}
						part.seat = seat;
						if (!CheckSeatPermissions(game, part, reason)) return false;
					}
					break;
				}
			default:
				break;
		}
		return true;
	}
}

}
