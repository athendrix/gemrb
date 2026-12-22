# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Background5e.py - the 5e background of character generation (rules-spec 1.4a, fork/5e/README.md
# "Character creation"), right after the ability scores (GUICG4).
#
# A 2024 background names three abilities, an Origin feat and two skill proficiencies. The player
# picks the background, then how its abilities grow: +2 to one and +1 to another, or +1 to all
# three (none above 20). The increases go into the scores here; the background itself (its marker
# and origin feat) is given at the end of chargen (CharGenEnd: GemRB.ApplyBackground5e, or a
# session's server from the "Background5e" token, which it checks again).
#
# Without the mod's 5eback.2da there are no backgrounds and Open returns False.

import GemRB
import CommonTables
from GUIDefines import *
from ie_stats import *

Window = None
Backgrounds = []
OnDone = None
Pc = 0
Base = [0] * 6
Chosen = None # the background dict
Increases = [] # (text, increases[6])

AbilityNames = ("Strength", "Dexterity", "Constitution", "Intelligence", "Wisdom", "Charisma")

def Available ():
	try:
		return bool (GemRB.GetBackgrounds5e ())
	except Exception:
		return False

def Open (pc, onDone):
	"""Shows the backgrounds; once one and its increases are chosen, calls onDone (). False when the
	game has no backgrounds."""
	global Backgrounds, OnDone, Pc, Base

	if GemRB.GetGameOptions5e () is None:
		return False
	try:
		Backgrounds = list (GemRB.GetBackgrounds5e ())
	except Exception:
		Backgrounds = []
	if not Backgrounds:
		return False
	OnDone = onDone
	Pc = pc
	Base = [GemRB.GetVar ("Ability " + str(i)) for i in range(6)]
	ShowBackgrounds ()
	return True

def LoadWindow ():
	global Window
	# the import window (GUICG 20): a list, a text, Done and Back. The second page reuses it: a
	# window closed from its own button lives on until the button's handler returns, and its
	# controls would hide those of a new window with the same number
	if not Window:
		Window = GemRB.LoadWindow (20, "GUICG")
	try:
		import CharGenCommon
		CharGenCommon.PositionCharGenWin (Window)
	except Exception:
		pass
	Done = Window.GetControl (0)
	Done.SetText (11973)
	Done.SetDisabled (True)
	Done.MakeDefault ()
	Back = Window.GetControl (1)
	Back.SetText (15416)
	Back.MakeEscape ()
	Title = Window.GetControl (0x10000005) # the window's "Import character"
	if Title:
		Title.SetText ("BACKGROUND")
	return Window

def Describe (background):
	Text = background["Title"] + "\n\n"
	Text += "Abilities: " + ", ".join (AbilityNames[a] for a in background["Abilities"]) + "\n"
	if background["FeatName"]:
		Text += "Origin feat: " + background["FeatName"] + "\n"
	if background["Skills"]:
		Text += "Skills: " + background["Skills"] + "\n"
	if background["Description"]:
		Text += "\n" + background["Description"]
	return Text

def ShowBackgrounds ():
	global Chosen
	Chosen = None
	Window = LoadWindow ()
	Text = Window.GetControl (4)
	Text.SetText ("Choose a background: it gives an Origin feat, two skills, and increases to three abilities.")
	List = Window.GetControl (2)
	Titles = [B["Title"] for B in Backgrounds]
	List.SetOptions (Titles)

	def Select ():
		global Chosen
		Title = List.QueryText ()
		if Title not in Titles:
			return
		Chosen = Backgrounds[Titles.index (Title)]
		Text.SetText (Describe (Chosen))
		Window.GetControl (0).SetDisabled (False)

	List.OnSelect (Select)
	Window.GetControl (0).OnPress (lambda: Chosen and ShowIncreases ())
	Window.GetControl (1).OnPress (BackPress)
	Window.Focus ()

def IncreaseOptions (background):
	"""The 2024 choices: +2/+1 to two of the three abilities, or +1 to each; none above the cap."""
	A = background["Abilities"]
	Options = []
	for Two in A:
		for One in A:
			if One == Two:
				continue
			Inc = [0] * 6
			Inc[Two] = 2
			Inc[One] = 1
			Options.append (("+2 %s, +1 %s" % (AbilityNames[Two], AbilityNames[One]), Inc))
	Inc = [0] * 6
	for a in A:
		Inc[a] = 1
	Options.append (("+1 %s, +1 %s, +1 %s" % tuple (AbilityNames[a] for a in A), Inc))
	Allowed = []
	for Option in Options:
		if GemRB.CheckBackground5e (Encode (background, Option[1]), tuple (Base)) == "":
			Allowed.append (Option)
	return Allowed

def Encode (background, increases):
	return background["Name"] + ":" + ",".join (str(v) for v in increases)

def ShowIncreases ():
	global Increases
	Window = LoadWindow ()
	Text = Window.GetControl (4)
	Increases = IncreaseOptions (Chosen)
	Scores = ", ".join ("%s %d" % (AbilityNames[i][:3].upper (), Base[i]) for i in range(6))
	Text.SetText (Chosen["Title"] + ": how do your abilities grow?\n\nNow: " + Scores)
	List = Window.GetControl (2)
	Titles = [I[0] for I in Increases]
	List.SetOptions (Titles)
	Picked = [None]

	def Select ():
		Title = List.QueryText ()
		if Title not in Titles:
			return
		Picked[0] = Increases[Titles.index (Title)][1]
		After = ", ".join ("%s %d" % (AbilityNames[i][:3].upper (), Base[i] + Picked[0][i]) for i in range(6))
		Text.SetText (Chosen["Title"] + ": " + Title + "\n\nThen: " + After)
		Window.GetControl (0).SetDisabled (False)

	def Done ():
		if Picked[0] is None:
			return
		Finish (Picked[0])

	List.OnSelect (Select)
	Window.GetControl (0).OnPress (Done)
	Window.GetControl (1).OnPress (ShowBackgrounds)
	Window.Focus ()

def Finish (increases):
	GemRB.SetToken ("Background5e", Encode (Chosen, increases))
	for i in range(6):
		Score = Base[i] + increases[i]
		GemRB.SetVar ("Ability " + str(i), Score)
		StatID = CommonTables.Ability.GetValue (i, 3, GTV_INT)
		GemRB.SetPlayerStat (Pc, StatID, Score)
	Close ()
	if OnDone:
		OnDone ()

def BackPress ():
	Close ()
	GemRB.SetToken ("Background5e", "")
	# back to the ability scores
	GemRB.SetNextScript ("CharGen5")

def Close ():
	global Window
	if Window:
		Window.Close ()
		Window = None
