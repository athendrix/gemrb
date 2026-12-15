# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Run inside a session client's chargen (session-chargen-check.sh), after session-chargen-check.py's
# helpers are defined (CHECK_LIBRARY = 1): for each character below, make it twice from the same
# description (GemRB.SessionCreateLocal, the hit points and gold made equal), give both the same
# experience (and for the dual-classes the same dual-class), then level one up, one level at a time
# (a session's rule) until no level is due, with single player's
# LevelUp.py (its window, the proficiency and skill buttons pressed as a player would, Done) and the
# other with the server's computation of the same choices (GemRB.SessionLevelUp, which applies at
# once in this scratch game; SessionCreateLocal replaces what a slot held), and compare the two creatures, hit points included ("Maximum HP" makes
# them deterministic). Also compares GemRB.SessionLevelUpInfo's preview with single player's stats.
# Expects CHECK_OUT, the file the result lines go to, and CHECKS_DIR, this folder.
import GemRB
import GUICommon
import CommonTables
import LUSkillsSelection
import LUProfsSelection
from GUIDefines import *
from ie_stats import *

CHECK_LIBRARY = 1
exec (open (CHECKS_DIR + "/session-chargen-check.py").read ())

def Spec(name, sex, race, cls, kit, align, abilities, skills, profs, hated=0):
	return (name, sex, race, cls, kit, align, abilities, 0, skills, profs, hated, [],
		(30, 26, 47, 12, 72, 71, 0), ("NMALE1", "NMALE1S"), "MALE001")

# spec, experience, dual-class (old class name, new class name, the old class's level) or None
LEVELUPS = [
	(CHARACTERS[0], 250000, None), # a berserker
	(CHARACTERS[1], 300000, None), # an elf fighter/mage
	(CHARACTERS[2], 200000, None), # a halfling thief
	(CHARACTERS[3], 300000, None), # a cleric
	(CHARACTERS[4], 250000, None), # a ranger (its skills from its table)
	(Spec ("Dual Fm", 1, "HUMAN", "FIGHTER", None, 0x11, (17, 15, 16, 17, 10, 9), {}, {4: 2, 9: 1, 13: 1}),
		100000, ("FIGHTER", "MAGE", 7)), # fighter 7 to mage, which passes it (FIGHTER_MAGE: swapped levels)
	(Spec ("Dual Tf", 1, "HUMAN", "THIEF", None, 0x33, (17, 17, 15, 10, 10, 9), {"PICK_POCKETS": 20, "OPEN_LOCKS": 15, "FIND_TRAPS": 15, "MOVE_SILENTLY": 10},
		{8: 1, 12: 1}), 70000, ("THIEF", "FIGHTER", 5)), # thief 5 to fighter (FIGHTER_THIEF)
]

class Press:
	def __init__ (self, value):
		self.Value = value

def DualClass(slot, old, new, level):
	"""The state DualClass.DCMainDonePress leaves (the parts that matter here)."""
	bit = CommonTables.Classes.GetValue (old, "MC_WAS_ID", GTV_INT)
	oldID = CommonTables.ClassText.GetValue (old, "CLASSID", GTV_INT)
	newID = CommonTables.ClassText.GetValue (new, "CLASSID", GTV_INT)
	multi = CommonTables.Classes.FindValue ("MULTI", (1 << (newID - 1)) | (1 << (oldID - 1)))
	multiID = CommonTables.ClassText.GetValue (CommonTables.Classes.GetRowName (multi), "CLASSID", GTV_INT)
	GemRB.SetPlayerStat (slot, IE_MC_FLAGS, GemRB.GetPlayerStat (slot, IE_MC_FLAGS, 1) | bit)
	swap = CommonTables.Classes.GetRowName (multi).split ("_")[0] == old
	GemRB.SetPlayerStat (slot, IE_CLASS, multiID)
	if swap:
		GemRB.SetPlayerStat (slot, IE_LEVEL, level)
		GemRB.SetPlayerStat (slot, IE_LEVEL2, 1)
	else:
		GemRB.SetPlayerStat (slot, IE_LEVEL2, level)
		GemRB.SetPlayerStat (slot, IE_LEVEL, 1)
	GemRB.SetPlayerStat (slot, IE_TOHIT, 20)
	GemRB.SetPlayerStat (slot, IE_XP, 0)

def LevelUpSingle(slot):
	"""Single player's level-up of the character in slot, its points spent as a player would."""
	import LevelUp, GUIREC, PortraitWindow
	# no record or portrait windows in this scratch chargen
	GUIREC.UpdateActorDescription = lambda *args: None
	PortraitWindow.UpdatePortraitWindow = lambda *args: None
	selected = GemRB.GameGetSelectedPCSingle
	GemRB.GameGetSelectedPCSingle = lambda *args: slot
	LevelUp.OpenLevelUpWindow ()
	GemRB.GameGetSelectedPCSingle = selected
	# what the window's news shows (before the old class of a dual-class returns at Done)
	shown = ([GemRB.GetPlayerStat (slot, IE_SAVEVSDEATH + i, 1) for i in range (5)], GemRB.GetPlayerStat (slot, IE_TOHIT, 1), GemRB.GetPlayerStat (slot, IE_LORE, 1))
	GemRB.SetVar ("ProfsTopIndex", 0)
	table = GemRB.LoadTable ("weapprof")
	offset = LUProfsSelection.ProfsTableOffset
	for rounds in range (3):
		for i in range (table.GetRowCount () - offset):
			name = table.GetValue (i + offset, 1)
			if name <= 0 or name > 0x1000000 or not GemRB.GetVar ("ProfsPointsLeft"):
				continue
			LUProfsSelection.ProfsLeftPress (Press (i))
	GemRB.SetVar ("SkillsTopIndex", 0)
	for rounds in range (30):
		for i in LUSkillsSelection.SkillsIndices:
			for n in range (5):
				if LUSkillsSelection.SkillsAssignable and GemRB.GetVar ("SkillPointsLeft"):
					LUSkillsSelection.SkillIncreasePress (Press (i))
	choices = LevelUp.SessionChoices ()
	left = (GemRB.GetVar ("ProfsPointsLeft"), GemRB.GetVar ("SkillPointsLeft"), GemRB.GetVar ("HLACount") or 0)
	LevelUp.LevelUpDonePress ()
	return choices, left, shown

def Snap(slot):
	out = Snapshot (slot)
	for stat in (IE_HITPOINTS, IE_MAXHITPOINTS):
		out["base %d" % stat] = GemRB.GetPlayerStat (slot, stat, 1)
	return out

def CheckLevelUps():
	import CharGenEnd
	lines = []
	failed = 0
	maximumHP = GemRB.GetVar ("Maximum HP")
	GemRB.SetVar ("Maximum HP", 1)
	try:
		for n, (spec, xp, dual) in enumerate (LEVELUPS):
			scratch = 1
			single = 2
			session = 3
			cls = Make (scratch, spec)
			text = GemRB.SessionDescribe (scratch, cls)
			GemRB.SessionCreateLocal (single, text, 0)
			GemRB.SessionCreateLocal (session, text, 0)
			for stat in (IE_HITPOINTS, IE_MAXHITPOINTS, IE_GOLD):
				GemRB.SetPlayerStat (session, stat, GemRB.GetPlayerStat (single, stat, 1))
			for slot in (single, session):
				if dual:
					DualClass (slot, *dual)
				GemRB.SetPlayerStat (slot, IE_XP, xp)
			start = Snap (single)
			if start != Snap (session):
				failed += 1
				lines.append ("DIFF %s before the level-ups" % spec[0])
				continue
			# a session levels up one level at a time (LevelUp.OneLevelAtATime, SessionLevelUp):
			# both sides level up until no level is due, compared after each
			steps = 0
			problem = None
			last = None
			while steps < 40:
				info = GemRB.SessionLevelUpInfo (session)
				if not info:
					break
				before = Snap (single)
				(profs, skills), left, shown = LevelUpSingle (single)
				if left != (0, 0, 0):
					lines.append ("NOTE %s: points left in the window %s" % (spec[0], str(left)))
				applied = GemRB.SessionLevelUp (session, profs, skills)
				a = Snap (single)
				b = Snap (session)
				diffs = [k for k in a if a[k] != b[k]]
				preview = []
				if list (info["Saves"]) != shown[0]:
					preview.append ("saves")
				if info["Thac0"] != shown[1]:
					preview.append ("thac0")
				if info["Lore"] != shown[2]:
					preview.append ("lore")
				# (the unused level stats of a single class go to 0)
				gained = sum (max (0, a["base %d" % s] - before["base %d" % s]) for s in (IE_LEVEL, IE_LEVEL2, IE_LEVEL3))
				levels = "%d/%d/%d -> %d/%d/%d" % (before["base %d" % IE_LEVEL], before["base %d" % IE_LEVEL2], before["base %d" % IE_LEVEL3],
					a["base %d" % IE_LEVEL], a["base %d" % IE_LEVEL2], a["base %d" % IE_LEVEL3])
				steps += 1
				# one level per class at most (a multiclass's classes may rise together)
				oneEach = all (a["base %d" % s] - before["base %d" % s] <= 1 for s in (IE_LEVEL, IE_LEVEL2, IE_LEVEL3))
				if not applied or diffs or preview or gained <= 0 or not oneEach:
					problem = "DIFF %s (level-up %d, %s; applied %s, preview %s, gained %d): %s" % (spec[0], steps, levels, applied,
						",".join (preview) or "ok", gained, "; ".join ("%s %s/%s" % (k, a[k], b[k]) for k in diffs[:20]))
					break
				last = (levels, profs, skills, before["base %d" % IE_MAXHITPOINTS], a["base %d" % IE_MAXHITPOINTS])
			if problem:
				failed += 1
				lines.append (problem)
			elif steps < 2 or GemRB.SessionLevelUpInfo (session):
				failed += 1
				lines.append ("DIFF %s: %d level-ups, %s" % (spec[0], steps, "more due" if steps >= 2 else "want several, one level each"))
			else:
				lines.append ("SAME %s (%s, %d level-ups one level each: %d/%d/%d -> %d/%d/%d; the last %s, profs %s, skills %s, hp %d->%d)" % (spec[0], cls, steps,
					start["base %d" % IE_LEVEL], start["base %d" % IE_LEVEL2], start["base %d" % IE_LEVEL3],
					GemRB.GetPlayerStat (single, IE_LEVEL, 1), GemRB.GetPlayerStat (single, IE_LEVEL2, 1), GemRB.GetPlayerStat (single, IE_LEVEL3, 1),
					last[0], last[1], last[2], last[3], last[4]))
	except Exception as e:
		import traceback
		lines.append ("ERROR " + traceback.format_exc ().replace ("\n", " | "))
		failed += 1
	GemRB.SetVar ("Maximum HP", maximumHP or 0)
	lines.append ("RESULT %s" % ("ok" if not failed else "%d failed" % failed))
	with open (CHECK_OUT, "w") as f:
		f.write ("\n".join (lines) + "\n")

CheckLevelUps ()
