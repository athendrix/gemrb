# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# GameOptions5e.py - the host's 5e game options (rules-spec 7b, fork/5e/README.md), chosen once
# when a new game starts: in a Valhalla session's lobby (ValhallaStart.py, sent with the NewGame
# command) and on the single-player new game (Start2.py; applied with GemRB.SetGameOption5e once
# the game exists). The engine keeps them in the game state (saved and hashed).
#
# Without the mod's 5erules.2da there is nothing to choose: Available () is False and every
# caller goes on as before.

import GemRB
import GameCheck
from GUIDefines import *

# name, label, values (value, text), description
Options = (
	("OPPORTUNITY_ATTACKS", "Opportunity attacks", ((1, "On"), (0, "Off")),
		"Leaving an enemy's reach provokes an opportunity attack, which uses its reaction. Disengage avoids it."),
	("ONE_SLOTTED_SPELL", "Spells per round", ((1, "One slotted spell"), (0, "Unlimited")),
		"The 2024 rule: one spell that uses a spell slot per round (cantrips, innate abilities and reactions are free)."),
	("CHARACTER_LEVEL_CAP", "Level cap", ((20, "20"), (30, "30"), (40, "40"), (0, "None")),
		"The highest character level. 5e ends at 20; Throne of Bhaal can go further."),
	("XP_PER_LEVEL_ABOVE_20", "XP per level above 20", ((0, "As level 20"), (300000, "300,000"), (500000, "500,000")),
		"The experience each character level above 20 costs."),
	("MULTICLASS_XP_PERCENT", "Multiclass XP", ((75, "75%"), (50, "50%"), (100, "100%")),
		"The share of a character level's experience a multiclass level-up costs."),
	("ABILITY_SCORES", "Ability scores", ((0, "Rolled"), (1, "Point buy"), (2, "Standard array")),
		"How new characters get their ability scores: rolled (reroll as often as you like), 27-point buy (8-15), or the standard array 15, 14, 13, 12, 10, 8. A background then adds +2/+1 or +1/+1/+1."),
	("LEVELUP_HP", "Level-up hit points", ((0, "Average"), (1, "Rolled")),
		"Hit points gained at a level-up after the first: the fixed average of the hit die (half plus one), or rolled."),
	("TURN_BASED", "Turn-based combat", ((0, "Off"), (1, "On")),
		"Fights are played in turns: when enemies come in sight everyone rolls initiative and acts in turn (move, action, bonus action; reactions on others' turns). Outside fights, cutscenes and dialogue the game runs in real time. The host can switch it during the game (the Turn_Based key)."),
	("TURN_TIMEOUT", "Turn time limit", ((0, "Off"), (30, "30 s"), (60, "60 s"), (120, "120 s")),
		"Turn-based combat: a player's turn ends by itself after this long (Off: only End Turn ends it)."),
)

Chosen = {}
OptionsWindow = None

def Available ():
	return GemRB.GetGameOptions5e (1) is not None

def Defaults ():
	"""The tables' options (5erules.2da)."""
	return dict (GemRB.GetGameOptions5e (1) or {})

def Encode (values):
	"""The NewGame command's text: NAME=VALUE;..."""
	return ";".join ("%s=%d" % (name, values[name]) for name in sorted (values))

def Apply (values, local = False):
	"""Sets the running game's options (the host's commands; local: this machine's scratch game only)."""
	current = GemRB.GetGameOptions5e () or {}
	for name, value in values.items ():
		if current.get (name) != value:
			GemRB.SetGameOption5e (name, value, 1 if local else 0)

def ValueText (option, value):
	for v, text in option[2]:
		if v == value:
			return text
	return str (value)

def Open (onDone, onBack = None):
	"""Shows the options; Done calls onDone (values), Back onBack ()."""

	global OptionsWindow, Chosen

	Chosen = Defaults ()
	# the chargen class window (GUICG 2): a text area, Done, Back and a column of buttons
	OptionsWindow = Window = GemRB.LoadWindow (2, "GUICG")
	TextArea = Window.GetControl (13)
	TextArea.SetText ("5e game options: press an option to change it. They are chosen once, for the whole game.")

	def ButtonText (option):
		return option[1] + ": " + ValueText (option, Chosen.get (option[0], option[2][0][0]))

	Buttons = []
	def Press (index):
		option = Options[index]
		values = [v for v, _ in option[2]]
		current = Chosen.get (option[0], values[0])
		Chosen[option[0]] = values[(values.index (current) + 1) % len (values)] if current in values else values[0]
		Buttons[index].SetText (ButtonText (option))
		TextArea.SetText (option[1] + ": " + ValueText (option, Chosen[option[0]]) + "\n\n" + option[3])

	cids = list (range (2, 10)) + list (range (15, 19))
	for j, option in enumerate (Options):
		Button = Window.GetControl (cids[j])
		if not Button:
			if not GameCheck.IsAnyEE ():
				continue
			Button = Window.CreateButton (cids[j], 22, 416, 340, 32)
			Button.SetSprites ("guichlng", 0, 0, 1, 2, 3)
			Button.SetFlags (IE_GUI_BUTTON_PICTURE, OP_OR)
			Button.SetFlags (IE_GUI_BUTTON_NO_IMAGE, OP_NAND)
		Button.SetFlags (IE_GUI_BUTTON_RADIOBUTTON, OP_NAND)
		Button.SetText (ButtonText (option))
		Button.OnPress (lambda i = j: Press (i))
		Button.SetState (IE_GUI_BUTTON_ENABLED if len (option[2]) > 1 else IE_GUI_BUTTON_DISABLED)
		Buttons.append (Button)
	for cid in cids[len (Options):]:
		Button = Window.GetControl (cid)
		if Button:
			Button.SetState (IE_GUI_BUTTON_DISABLED)
			Button.SetText ("")
	MultiButton = Window.GetControl (10)
	if MultiButton:
		MultiButton.SetState (IE_GUI_BUTTON_DISABLED)
		MultiButton.SetText ("")

	def DonePress ():
		values = dict (Chosen)
		Close ()
		onDone (values)

	def BackPress ():
		Close ()
		if onBack:
			onBack ()

	DoneButton = Window.GetControl (0)
	DoneButton.SetText (11973)
	DoneButton.SetState (IE_GUI_BUTTON_ENABLED)
	DoneButton.MakeDefault ()
	DoneButton.OnPress (DonePress)
	BackButton = Window.GetControl (14)
	BackButton.SetText (15416)
	BackButton.MakeEscape ()
	BackButton.OnPress (BackPress)
	Window.ShowModal (MODAL_SHADOW_GRAY)

def Close ():
	global OptionsWindow
	if OptionsWindow:
		OptionsWindow.Close ()
		OptionsWindow = None

# the single-player new game: the options wait for the game (Start2.NewSingle loads it first)
# the options chosen for a new game, until its chargen ends (LoadGame clears the tokens, so they
# stay here: the GUI's modules live as long as the process)
Pending = ""

def SetPending (values):
	global Pending
	Pending = Encode (values)

def ApplyPending ():
	"""Applies the options chosen for a new game to its game (idempotent). CharGen runs before
	LoadGame (None) has replaced the game, so the ability screen (GUICG4) and CharGenEnd apply them
	again; CharGenEnd then forgets them (ClearPending)."""
	text = Pending
	if not text:
		return
	values = {}
	for part in text.split (";"):
		if "=" in part:
			name, value = part.split ("=", 1)
			values[name] = int (value)
	# a pre-generated character's scratch game: never the session's (Valhalla lobby)
	try:
		Apply (values, bool (GemRB.GetVar ("Pregenerate5e")))
	except RuntimeError:
		pass # no game yet

def ClearPending ():
	global Pending
	Pending = ""
