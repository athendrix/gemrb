# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Reactions5e.py - the 5e reaction prompts (rules-spec 7a, fork/5e/README.md)
#
# A party member whose reaction is set to Ask stops the game (an auto-pause) when it could take
# it: an opportunity attack, or a reaction spell such as Shield. The engine keeps the question in
# the game state (GemRB.GetReactionPrompts5e); the player whose seat commands the creature answers
# it here (GemRB.AnswerReaction5e, a command), and the game goes on once every question is
# answered. Every seat sees that the game waits and for whom.
#
# Without the mod's ACTION_ECONOMY switch there are never any prompts and this does nothing.

import GemRB
from GUIDefines import *

PromptWindow = None
Shown = None # the prompt ID on screen
PollInterval = 250

def Start ():
	"""Starts watching for prompts, once per run (a timer cannot be removed from its callback)."""
	if GemRB.GetVar ("Reactions5ePolling"):
		return
	GemRB.SetVar ("Reactions5ePolling", 1)
	GemRB.SetTimer (Poll, PollInterval, -1)

def MySeat ():
	Seats = GemRB.GetSessionSeats ()
	return None if Seats is None else Seats["Seat"]

def Mine (Prompt):
	Seat = MySeat ()
	if Seat is None:
		return True
	try:
		return GemRB.GetPlayerSeat (Prompt["Actor"]) == Seat
	except Exception:
		return False

def Poll ():
	global Shown
	try:
		Prompts = GemRB.GetReactionPrompts5e ()
	except Exception:
		return
	Current = [P for P in Prompts if P["ID"] == Shown]
	if Current:
		return
	Close ()
	for Prompt in Prompts:
		if Mine (Prompt):
			Show (Prompt)
			return
	if Prompts:
		Waiting (Prompts[0])

def Text (Prompt):
	return "%s can react to %s: %s.\nTake the reaction?" % (Prompt["ActorName"], Prompt["SourceName"], Prompt["ReactionName"])

def Show (Prompt):
	global PromptWindow, Shown

	Shown = Prompt["ID"]
	PromptWindow = Window = GemRB.LoadWindow (5, "GUIOPT")
	Window.SetFlags (WF_BORDERLESS, OP_OR)

	def Answer (Take, Always = False):
		if Always:
			GemRB.SetReaction5e (Prompt["Actor"], Prompt["Reaction"], 0)
		GemRB.AnswerReaction5e (Prompt["ID"], Prompt["Actor"], 1 if Take else 0)
		Close ()

	Button = Window.GetControl (0)
	Button.SetText ("Take it")
	Button.SetState (IE_GUI_BUTTON_ENABLED)
	Button.OnPress (lambda: Answer (True))
	Button.MakeDefault ()
	Button = Window.GetControl (1)
	Button.SetText ("Always")
	Button.SetState (IE_GUI_BUTTON_ENABLED)
	Button.OnPress (lambda: Answer (True, True))
	Button = Window.GetControl (2)
	Button.SetText ("Not now")
	Button.SetState (IE_GUI_BUTTON_ENABLED)
	Button.OnPress (lambda: Answer (False))
	Button.MakeEscape ()
	Window.GetControl (3).SetText (Text (Prompt))
	Window.ShowModal (MODAL_SHADOW_GRAY)

def Waiting (Prompt):
	"""Another seat's question: say whom the game waits for, in the message window (once)."""
	global Shown
	Shown = Prompt["ID"]
	Messages = GemRB.GetView ("MsgSys", 0)
	if Messages:
		Messages.Append ("[color=ffff00]Waiting for %s's player: %s may react to %s.[/color]\n" % \
			(Prompt["ActorName"], Prompt["ReactionName"], Prompt["SourceName"]))

def Close ():
	global PromptWindow, Shown
	if PromptWindow:
		try:
			PromptWindow.Close ()
		except Exception:
			pass
		PromptWindow = None
	Shown = None

def CycleSetting (Actor, Key):
	"""Always -> Never -> Ask -> Always for one reaction (GemRB.GetReactions5e); the new setting."""
	Current = dict (GemRB.GetReactions5e (Actor)).get (Key, 0)
	New = (Current + 1) % 3
	GemRB.SetReaction5e (Actor, Key, New)
	return New
