# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# GUIScript for session-eet5e.sh: two players make 5e characters for a Baldur's Gate game on EET with
# the bg5e mod, the way the GUI makes them (session-chargen-check.py's Make for the BG2 steps, the
# background as Background5e.py chooses it, the name typed into chargen's name window or its Random
# name), then play in Candlekeep. Run with CHECKS_DIR (this folder) and WORK (the run's folder) set.

import GemRB
import GUICommon
from GUIDefines import *
from ie_restype import *
from ie_stats import *

CHECK_LIBRARY = 1
exec (open (CHECKS_DIR + "/session-chargen-check.py").read ())

# name (typed or random), sex, race, class, kit, alignment, abilities (the standard array, before the
# background), strextra, skills, profs, hated race, wizard spells, colours, portrait, voice
SEATS = [
	("", 1, "HUMAN", "FIGHTER", None, 0x11, (15, 13, 14, 8, 12, 10), 0, {}, {1: 2, 4: 2}, 0, [],
		(30, 26, 47, 12, 72, 71, 0), None, "MALE001"),
	("", 2, "HALFLING", "THIEF", None, 0x22, (8, 15, 14, 13, 12, 10), 0, {"PICK_POCKETS": 10, "OPEN_LOCKS": 10, "FIND_TRAPS": 10, "MOVE_SILENTLY": 10},
		{2: 1, 7: 1}, 0, [], (30, 26, 47, 12, 1, 71, 8), None, "FEMALE001"),
]

def Note (Text):
	with open (WORK + "/notes.txt", "a") as f:
		f.write (Text + "\n")

def Portrait (sex):
	Table = GemRB.LoadTable ("PICTURES")
	for i in range (Table.GetRowCount ()):
		Name = Table.GetRowName (i)
		if Table.GetValue (Name, "GENDER", GTV_INT) == sex and GemRB.HasResource (Name + "M", RES_BMP) and GemRB.HasResource (Name + "S", RES_BMP):
			return (Name + "M", Name + "S")
	raise RuntimeError ("no portrait")

def Background (n):
	"""Background5e.py's choice: the first background, its first allowed increases."""
	import Background5e
	Backgrounds = list (GemRB.GetBackgrounds5e ())
	Background5e.Pc = 1
	Background5e.OnDone = None
	Background5e.Base = [GemRB.GetPlayerStat (1, CommonTables.Ability.GetValue (i, 3, GTV_INT)) for i in range (6)]
	for i in range (6):
		GemRB.SetVar ("Ability " + str (i), Background5e.Base[i])
	for B in Backgrounds:
		Options = Background5e.IncreaseOptions (B)
		if Options:
			Background5e.Chosen = B
			Background5e.Finish (Options[0][1])
			Note ("seat %d background %s %s" % (n, B["Name"], Options[0][0]))
			return
	raise RuntimeError ("no background fits")

def Prepare (n):
	"""The steps up to the name (then OpenName)."""
	s = list (SEATS[n])
	s[13] = Portrait (s[1])
	Make (1, tuple (s))
	Background (n)

def OpenName ():
	"""Chargen's name window, empty. Make's GUICG6 sends a class without thief skills on to GUICG9
	(SetNextScript): its window, opened since, goes first."""
	import GUICG9
	if GUICG9.SkillWindow:
		GUICG9.SkillWindow.Close ()
		GUICG9.SkillWindow = None
	GemRB.SetToken ("CHARNAME", "")
	import GUICG5
	GUICG5.OnLoad ()

def RandomName ():
	import GUICG5
	GUICG5.RandomPress ()

def Finish (n):
	"""Done in the name window, then the end of chargen (the character goes to the server)."""
	import GUICG5
	Name = GUICG5.NameField.QueryText ()
	Note ("seat %d name '%s'" % (n, Name))
	if not Name:
		raise RuntimeError ("no name typed")
	GemRB.SetToken ("CHARNAME", Name)
	GUICG5.NameWindow.Close ()
	import CharGenEnd
	CharGenEnd.OnLoad ()

def Where (tag):
	Note ("%s: area %s, party %d, %s" % (tag, GemRB.GetCurrentArea (), GemRB.GetPartySize (),
		", ".join ("%s lvl %d hp %d xp %d" % (GemRB.GetPlayerName (i, 0), GemRB.GetPlayerStat (i, IE_LEVEL), GemRB.GetPlayerStat (i, IE_HITPOINTS),
			GemRB.GetPlayerStat (i, IE_XP)) for i in range (1, GemRB.GetPartySize () + 1))))

def Act (slot, action):
	"""A script action for party slot (the host's full authority, a peer's allowlist)."""
	GemRB.ExecuteString (action, slot)

def OpenSave ():
	"""The save window's new slot: the name field focused for the player to type in."""
	import GUISAVE
	GUISAVE.OpenSaveWindow ()
	Button = type ("Slot", (), {"Value": 99}) ()
	GUISAVE.OpenConfirmWindow (Button)
	GUISAVE.ConfirmWindow.GetControl (GUISAVE.ctrl_offset[7]).Focus ()

def Save ():
	import GUISAVE
	Name = GUISAVE.ConfirmWindow.GetControl (GUISAVE.ctrl_offset[7]).QueryText ()
	Note ("save name '%s'" % Name)
	GUISAVE.ConfirmedSaveGame (GemRB.GetVar ("TopIndex") + 99)

def Load (Name):
	for Game in GemRB.GetSaveGames ():
		if Game.GetName () == Name:
			import LoadScreen
			LoadScreen.StartLoadScreen ()
			GemRB.LoadGame (Game)
			GemRB.EnterGame ()
			Note ("loading '%s'" % Name)
			return
	Note ("no save named '%s' among %s" % (Name, [G.GetName () for G in GemRB.GetSaveGames ()]))

def ChooseOne (pc):
	"""The first option of the first choice left (a Weapon Mastery, a Divine Order...), as Choose in
	FeatureChoice5e's window does; then that window goes (it comes back for what is left)."""
	import FeatureChoice5e
	FeatureChoice5e.Close ()
	Choices = GemRB.GetFeatureChoices5e (pc)
	if Choices:
		Ref = Choices[0]["Options"][0][0]
		Note ("pc %d chooses %s for %s" % (pc, Ref, Choices[0]["Group"]))
		GemRB.ChooseFeature5e (pc, Ref)

def Ready (pc):
	"""The chapter text closed and the choices left for later."""
	import TextScreen, FeatureChoice5e
	TextScreen.EndTextScreen ()
	FeatureChoice5e.Close ()
	Choices = GemRB.GetFeatureChoices5e (pc)
	if Choices:
		FeatureChoice5e.Postponed[pc] = FeatureChoice5e.Key (Choices)
	# the camera follows the party (the options' "always center"), for the shots
	GemRB.GameControlSetScreenFlags (SF_ALWAYSCENTER, OP_OR)
