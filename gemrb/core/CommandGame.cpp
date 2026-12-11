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
}

}
