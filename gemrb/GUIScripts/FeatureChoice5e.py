# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# FeatureChoice5e.py - the class feature choices of a level-up (fork/5e/README.md "Class features")
#
# Some 5e class features are chosen when a level is taken: the Warlock's Eldritch Invocations and
# patron, the Sorcerer's Metamagic options. The mod's 5epicks.2da says how many a character has
# at each class level and 5echoice.2da lists the options; the engine works out what is left to
# choose (GemRB.GetFeatureChoices5e). This window asks the player whose seat commands the
# character, right after the level-up (and for a new character's first level); the choice is a
# command (GemRB.ChooseFeature5e) that the server checks again.
#
# Without the mod's tables there are never any choices and this does nothing.

import GemRB
from GUIDefines import *

ChoiceWindow = None
Shown = None # (pc, group) on screen
Postponed = {} # pc -> the choices the player put off ("Later"), asked again once they change
PollInterval = 1000

def Start ():
	"""Starts watching for choices, once per run (a timer cannot be removed from its callback)."""
	if GemRB.GetVar ("FeatureChoice5ePolling"):
		return
	GemRB.SetVar ("FeatureChoice5ePolling", 1)
	GemRB.SetTimer (Poll, PollInterval, -1)

def Mine (pc):
	Seats = GemRB.GetSessionSeats ()
	if Seats is None:
		return True
	try:
		return GemRB.GetPlayerSeat (pc) == Seats["Seat"]
	except Exception:
		return False

def LevelUpOpen ():
	import sys
	LevelUp = sys.modules.get ("LevelUp")
	return LevelUp is not None and getattr (LevelUp, "LevelUpWindow", None)

def Key (Choices):
	return tuple ((C["Group"], C["Pending"], len (C["Options"])) for C in Choices)

def Poll ():
	if ChoiceWindow or LevelUpOpen ():
		return
	try:
		Count = GemRB.GetPartySize ()
	except Exception:
		return
	for pc in range (1, Count + 1):
		if not Mine (pc):
			continue
		try:
			Choices = GemRB.GetFeatureChoices5e (pc)
		except Exception:
			continue
		if not Choices:
			Postponed.pop (pc, None)
			continue
		if Postponed.get (pc) == Key (Choices):
			continue
		Open (pc, Choices)
		return

ListLines = 5

def GroupTitle (Group):
	return {
		"INVOCATION": "Eldritch Invocation",
		"METAMAGIC": "Metamagic",
		"PATRON": "Otherworldly Patron",
		"FEAT": "a Feat or Ability Score Improvement",
		"MASTERY": "a Weapon Mastery",
		"ANCESTRY": "your Giant Ancestry",
		"BARBPATH": "a Primal Path",
		"FTRARCH": "a Martial Archetype",
		"ROGUEARC": "a Roguish Archetype",
		"BARDCOL": "a Bard College",
		"DIVORDER": "a Divine Order",
		"DOMAIN": "a Divine Domain",
		"PRIMORD": "a Primal Order",
		"CIRCLE": "a Druid Circle",
		"OATH": "a Sacred Oath",
		"CONCLAVE": "a Ranger Conclave",
		"TRADITN": "an Arcane Tradition",
		# the Transmuter's Stone: its form first (the groups come in table order), then its benefit
		"TSFORM": "your Transmuter's Stone's form (ring, amulet, cloak or belt)",
		"TSBENE": "your Transmuter's Stone's benefit",
	}.get (Group, Group.title ())

def Open (pc, Choices = None):
	"""The first group with a choice left: pick one of its options (Next cycles them)."""
	global ChoiceWindow, Shown

	if Choices is None:
		Choices = GemRB.GetFeatureChoices5e (pc)
	if not Choices:
		return
	Close ()
	Choice = Choices[0]
	Options = Choice["Options"]
	Shown = (pc, Choice["Group"])
	Selected = [0]
	ChoiceWindow = Window = GemRB.LoadWindow (5, "GUIOPT")
	Window.SetFlags (WF_BORDERLESS, OP_OR)

	def Redraw ():
		Name = GemRB.GetPlayerName (pc, 0) or ""
		Text = "%s: choose %s (%d left).\n\n" % (Name, GroupTitle (Choice["Group"]), Choice["Pending"])
		# a window of the list around the selection (the feats are some forty options)
		First = max (0, min (Selected[0] - ListLines // 2, len (Options) - ListLines))
		Last = min (len (Options), First + ListLines)
		if First > 0:
			Text += "   ...\n"
		for i in range (First, Last):
			Text += "%s%s\n" % ("> " if i == Selected[0] else "   ", Options[i][1])
		if Last < len (Options):
			Text += "   ...\n"
		if len (Options) > ListLines:
			Text += "(%d of %d)\n" % (Selected[0] + 1, len (Options))
		Ref, Title, Description = Options[Selected[0]]
		if Description:
			Text += "\n" + Description
		Window.GetControl (3).SetText (Text)

	def Next ():
		Selected[0] = (Selected[0] + 1) % len (Options)
		Redraw ()

	def Take ():
		GemRB.ChooseFeature5e (pc, Options[Selected[0]][0])
		Close () # the next choice comes with the next poll, once the command is applied

	def Later ():
		Postponed[pc] = Key (Choices)
		Close ()

	Button = Window.GetControl (0)
	Button.SetText ("Choose")
	Button.SetState (IE_GUI_BUTTON_ENABLED)
	Button.OnPress (Take)
	Button.MakeDefault ()
	Button = Window.GetControl (1)
	Button.SetText ("Next")
	Button.SetState (IE_GUI_BUTTON_ENABLED if len (Options) > 1 else IE_GUI_BUTTON_DISABLED)
	Button.OnPress (Next)
	Button = Window.GetControl (2)
	Button.SetText ("Later")
	Button.SetState (IE_GUI_BUTTON_ENABLED)
	Button.OnPress (Later)
	Button.MakeEscape ()
	Redraw ()
	Window.ShowModal (MODAL_SHADOW_GRAY)

def Close ():
	global ChoiceWindow, Shown
	if ChoiceWindow:
		try:
			ChoiceWindow.Close ()
		except Exception:
			pass
		ChoiceWindow = None
	Shown = None
