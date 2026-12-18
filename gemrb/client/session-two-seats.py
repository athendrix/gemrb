# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The characters of session-two-seats.sh, made in a session client's chargen as its windows would:
# Roll (n) sets up character n in the scratch game's slot 1 and asks the server for an ability
# roll (GUICG4.SessionRoll); Finish (n) takes the roll, makes the character with it and ends
# chargen (CharGenEnd.py: the description goes to the server, which checks it like any other).
# Expects CHECKS_DIR (session-chargen-check.py's folder).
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
