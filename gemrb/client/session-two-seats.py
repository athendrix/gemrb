# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The characters of session-two-seats.sh, made in a session client's chargen as its windows would:
# Roll (n) sets up character n in the scratch game's slot 1 and asks the server for an ability
# roll (GUICG4.SessionRoll); Finish (n) takes the roll, makes the character with it and ends
# chargen (CharGenEnd.py: the description goes to the server, which checks it like any other).
# Seat 1 instead picks its own portrait and voice set (PickOwn), types its name on the system
# keyboard (OpenName, End) and in the game exports its character (Select, OpenExport, Export).
# Expects CHECKS_DIR (session-chargen-check.py's folder) and WORK (the run's folder).
import GemRB
import GUICommon
from GUIDefines import *
from ie_restype import RES_BMP
from ie_stats import *

CHECK_LIBRARY = 1
exec (open (CHECKS_DIR + "/session-chargen-check.py").read ())

# name, sex, race, class, kit, alignment, (abilities: the roll's), strextra (the roll's), skills,
# profs {"Prof i": stars}, hated race, wizard spells, colours, portrait (from the game's own), voice
SEATS = [
	("Host Hero", 1, "HUMAN", "FIGHTER", None, 0x11, None, 0, {}, {4: 2, 9: 1, 13: 1}, 0, [],
		(30, 26, 47, 12, 72, 71, 0), None, "MALE001"),
	("Host Friend", 2, "HUMAN", "FIGHTER", None, 0x22, None, 0, {}, {4: 2, 9: 2}, 0, [],
		(30, 26, 47, 12, 1, 71, 8), None, "FEMALE001"),
	("Seat Two", 2, "DWARF", "FIGHTER", None, 0x12, None, 0, {}, {4: 1, 9: 2, 13: 1}, 0, [],
		(30, 26, 47, 12, 72, 71, 0), None, "FEMALE002"),
]

def Portrait (sex):
	"""The first of the game's portraits for the sex (GUIPortraitCommon: PICTURES, M and S)."""
	Table = GemRB.LoadTable ("PICTURES")
	for i in range (Table.GetRowCount ()):
		Name = Table.GetRowName (i)
		if Table.GetValue (Name, "GENDER", GTV_INT) == sex and GemRB.HasResource (Name + "M", RES_BMP) and GemRB.HasResource (Name + "S", RES_BMP):
			return (Name + "M", Name + "S")
	raise RuntimeError ("no portrait")

def Spec (n, roll = None, strExtra = 0):
	s = list (SEATS[n])
	s[6] = tuple (roll) if roll else (15, 15, 15, 10, 10, 10)
	s[7] = strExtra
	s[13] = Portrait (s[1])
	return tuple (s)

def Roll (n):
	Make (1, Spec (n))
	Serial = GemRB.SessionRollAbilities (GUICommon.GetRaceRowName (1), GUICommon.GetClassRowName (1), GUICommon.GetKitIndex (1))
	GemRB.SetVar ("TwoSeatsRoll", Serial)

def Finish (n):
	Info = GemRB.GetSessionInfo ()
	if Info["RollSerial"] <= GemRB.GetVar ("TwoSeatsRoll"):
		raise RuntimeError ("no roll yet")
	Make (1, Spec (n, Info["Roll"], Info["RollStrExtra"]))
	import CharGenEnd
	CharGenEnd.OnLoad ()

def Note (Text):
	"""A line in WORK/notes.txt (the harness checks them)."""
	with open (WORK + "/notes.txt", "a") as f:
		f.write (Text + "\n")

# Seat 1's own files and typed name: the host's file prompt (the harness's --pick-file answers it,
# ValhallaStart.PollPick hands the answer over) and its system keyboard (--type types into it).
# (kept on a module: the harness runs this file afresh for every call, the answer comes in between)
import ValhallaStart
Picks = ValhallaStart.__dict__.setdefault ("TwoSeatsPicks", {})

def PickOwn (Kind):
	"""Asks for a file of the player's own, as chargen's Custom portrait and voice buttons do."""
	def Picked (Answer):
		Picks[Kind] = Answer
	if not ValhallaStart.PickFile (Kind, Picked):
		raise RuntimeError ("the host takes no %s files" % Kind)

def Prepare (n):
	"""Character n with the roll and the picked portrait and voice set, up to its name."""
	for Kind in ("portrait", "voice"):
		Answer = Picks.get (Kind)
		if not Answer or Answer["State"] != "picked":
			raise RuntimeError ("no %s picked: %s" % (Kind, Answer))
	Note ("picked: portraits %s %s, voice set %s" % (Picks["portrait"]["Large"], Picks["portrait"]["Small"], Picks["voice"]["Sound"]))
	Info = GemRB.GetSessionInfo ()
	if Info["RollSerial"] <= GemRB.GetVar ("TwoSeatsRoll"):
		raise RuntimeError ("no roll yet")
	s = list (Spec (n, Info["Roll"], Info["RollStrExtra"]))
	s[13] = (Picks["portrait"]["Large"], Picks["portrait"]["Small"])
	s[14] = Picks["voice"]["Sound"]
	Make (1, tuple (s))

def OpenName ():
	"""Chargen's name window, empty, its field focused: the system keyboard opens on it."""
	GemRB.SetToken ("CHARNAME", "")
	import GUICG5
	GUICG5.OnLoad ()

def End (n):
	"""The typed name, then the end of chargen: the uploads go first (one large message), then the character."""
	import GUICG5
	Name = GUICG5.NameField.QueryText ()
	Note ("typed name '%s'" % Name)
	if Name != SEATS[n][0]:
		raise RuntimeError ("typed '%s', not '%s'" % (Name, SEATS[n][0]))
	GemRB.SetToken ("CHARNAME", Name)
	GUICG5.NameWindow.Close ()
	import CharGenEnd
	CharGenEnd.OnLoad ()

def Select (Name):
	"""Selects the party member named Name, as a click on its portrait does."""
	for Slot in range (1, GemRB.GetPartySize () + 1):
		if GemRB.GetPlayerName (Slot, 0) == Name:
			GemRB.GameSelectPC (Slot, True, SELECT_REPLACE)
			GemRB.GameSelectPCSingle (Slot) # the one the record screen shows
			Note ("selected %s: %s" % (Name, Selected ()))
			return
	raise RuntimeError ("no %s in the party" % Name)

def Selected ():
	return [GemRB.GetPlayerName (Slot, 0) for Slot in range (1, GemRB.GetPartySize () + 1) if GemRB.GameIsPCSelected (Slot)]

def OpenExport ():
	"""The record screen's Export for the selected party member: its name field focused."""
	Note ("export window with %s selected" % Selected ())
	import GUIRECCommon
	GUIRECCommon.OpenExportWindow ()

def Export ():
	import GUIRECCommon
	pc = GemRB.GameGetSelectedPCSingle ()
	Note ("export name '%s' for %s" % (GUIRECCommon.NameField.QueryText (), GemRB.GetPlayerName (pc, 0)))
	GUIRECCommon.ExportDonePress ()
