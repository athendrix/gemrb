# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Run inside a session client's chargen (session-chargen-check.sh): for each character below,
# make it in one party slot with bg2's chargen steps and finish it as single player chargen
# does (CharGenEnd.py), describe it as a session client would (GemRB.SessionDescribe) and make
# that description in another slot as the session's server does (GemRB.SessionCreateLocal),
# then compare the two creatures. Rolled values (hit points, gold), the biography's string
# reference and the reputation (set by the game's difficulty) are left out.
# Both are made at level 1 with no experience (a session's rule, fork/VALHALLA.md "A new game"), and
# both get the campaign's starting experience as the server's start gives it (single player's side
# by hand, the server's by SessionCharGen::GrantStartExperience); the level-ups follow in the game.
# Expects CHECK_OUT, the file the result lines go to. With CHECK_TOB = 1 the characters start a
# Throne of Bhaal game: single player's chargen (oldgame 0) and its start (Game.FixProtagonist:
# the ToB items and innates; CharGenEnd's postSetup) against the server's ToB character and
# SessionCharGen::EnterNewGame's part for it. With CHECK_LIBRARY = 1 it only defines the helpers
# (session-levelup-check.py).
import GemRB
import GUICommon
import CommonTables
import LUSkillsSelection
import LUProfsSelection
import Spellbook
from GUIDefines import *
from ie_stats import *

CHARACTERS = [
	# name, sex, race, class row, kit row name, alignment, abilities, strextra, skills {row: value},
	# profs {"Prof i": stars}, hated race, wizard spells, colours, portrait, sound
	("Anomen Two", 1, "HUMAN", "FIGHTER", "BERSERKER", 0x11, (18, 15, 17, 9, 10, 9), 74, {},
		{4: 2, 9: 1, 13: 1}, 0, [], (30, 26, 47, 12, 72, 71, 0), ("NMALE1", "NMALE1S"), "MALE001"),
	("Aerie Two", 2, "ELF", "FIGHTER_MAGE", None, 0x22, (16, 18, 14, 17, 10, 12), 0, {},
		{4: 1, 10: 1}, 0, ["SPWI112", "SPWI110", "SPWI101"], (30, 26, 47, 12, 1, 71, 8),
		("FELF1", "FELF1S"), "FEMALE002"),
	("Thief Two", 1, "HALFLING", "THIEF", None, 0x33, (9, 18, 16, 12, 10, 10), 0,
		{"PICK_POCKETS": 20, "OPEN_LOCKS": 15, "FIND_TRAPS": 15, "MOVE_SILENTLY": 10},
		{8: 1, 12: 1}, 0, [], (30, 26, 47, 12, 72, 71, 0), ("NMALE2", "NMALE2S"), "MALE002"),
	("Cleric Two", 2, "HUMAN", "CLERIC", None, 0x12, (12, 10, 14, 10, 17, 14), 0, {},
		{15: 1}, 0, [], (30, 26, 47, 12, 72, 71, 0), ("FHUMAN1", "FHUMAN1S"), "FEMALE001"),
	("Ranger Two", 1, "HALF_ELF", "RANGER", None, 0x21, (17, 16, 15, 10, 14, 10), 0, {},
		{4: 2, 9: 1}, 12, [], (30, 26, 47, 12, 72, 71, 0), ("NMALE1", "NMALE1S"), "MALE003"),
]

SKIP_STATS = {IE_HITPOINTS, IE_MAXHITPOINTS, IE_GOLD, IE_REPUTATION}

def Make(slot, spec):
	(name, sex, race, cls, kit, align, abilities, strextra, skills, profs, hated, spells, colors,
		portrait, sound) = spec
	GemRB.CreatePlayer ("charbase", slot | 0x8000, 0, 11)
	GemRB.SetVar ("Slot", slot)
	GemRB.SetPlayerStat (slot, IE_SEX, sex)
	GemRB.SetPlayerStat (slot, IE_RACE, CommonTables.Races.GetValue (race, "ID", GTV_INT))
	# GUICG2.SetClass and GUICG22.NextPress
	import GUICG2
	GUICG2.MyChar = slot
	GemRB.SetVar ("Class", CommonTables.Classes.GetRowIndex (cls) + 1)
	GemRB.SetVar ("Class Kit", 0)
	GemRB.SetVar ("MAGESCHOOL", 0)
	GUICG2.SetClass ()
	if kit:
		GemRB.SetPlayerStat (slot, IE_KIT, CommonTables.KitList.GetValue (kit, "KITIDS", GTV_INT))
	GemRB.SetPlayerStat (slot, IE_ALIGNMENT, align)
	# GUICG4.NextPress
	for i in range(6):
		GemRB.SetPlayerStat (slot, CommonTables.Ability.GetValue (i, 3, GTV_INT), abilities[i])
	GemRB.SetPlayerStat (slot, IE_STREXTRA, strextra)
	# CharGen6: skills, profs and spells cleared, the spell levels set up, priests' spells learnt
	import CharGen6
	CharGen6.OnLoad ()
	# GUICG6 (thieving skills; its window sets each skill's base) and GUICG9 (proficiencies; its
	# window gives rangers their 2WEAPON stars): the points spent go on top, then their NextPress
	import GUICG6, GUICG9
	GUICG6.OnLoad ()
	table = GemRB.LoadTable ("skills")
	for i in range(table.GetRowCount ()):
		points = skills.get (table.GetRowName (i), 0)
		if points:
			GemRB.SetVar ("Skill " + str(i), (GemRB.GetVar ("Skill " + str(i)) or 0) + points)
	if GUICG6.SkillWindow:
		GUICG6.SkillWindow.Close ()
	LUSkillsSelection.SkillsSave (slot)
	GUICG9.OnLoad ()
	for i, stars in profs.items ():
		GemRB.SetVar ("Prof " + str(i), (GemRB.GetVar ("Prof " + str(i)) or 0) + stars)
	GUICG9.SkillWindow.Close ()
	LUProfsSelection.ProfsSave (slot, LUProfsSelection.LUPROFS_TYPE_CHARGEN)
	GemRB.SetPlayerStat (slot, IE_HATEDRACE, hated)
	for spell in spells:
		GemRB.LearnSpell (slot, spell, 0, IE_SPELL_TYPE_WIZARD)
	stats = (IE_METAL_COLOR, IE_MINOR_COLOR, IE_MAJOR_COLOR, IE_SKIN_COLOR, IE_LEATHER_COLOR,
		IE_ARMOR_COLOR, IE_HAIR_COLOR)
	for i in range(7):
		GemRB.SetPlayerStat (slot, stats[i], colors[i])
	GemRB.SetToken ("LargePortrait", portrait[0])
	GemRB.SetToken ("SmallPortrait", portrait[1])
	GemRB.SetPlayerSound (slot, sound)
	GemRB.SetToken ("CHARNAME", name)
	GemRB.SetToken ("BIO", "A test of the session's chargen.")
	return cls

def Snapshot(slot):
	out = {}
	for stat in range(256):
		if stat not in SKIP_STATS:
			out["base %d" % stat] = GemRB.GetPlayerStat (slot, stat, 1)
			out["stat %d" % stat] = GemRB.GetPlayerStat (slot, stat)
	for book in (IE_SPELL_TYPE_WIZARD, IE_SPELL_TYPE_PRIEST, IE_SPELL_TYPE_INNATE):
		for level in range(9):
			known = [GemRB.GetKnownSpell (slot, book, level, i)["SpellResRef"]
				for i in range(GemRB.GetKnownSpellsCount (slot, book, level))]
			out["known %d %d" % (book, level)] = sorted (known)
			out["memorizable %d %d" % (book, level)] = GemRB.GetMemorizableSpellsCount (slot, book, level, 0)
			out["memorized %d %d" % (book, level)] = GemRB.GetMemorizedSpellsCount (slot, book, level, False)
	for s in range(40):
		item = GemRB.GetSlotItem (slot, s)
		out["slot %d" % s] = (item["ItemResRef"], item["Usages0"], item["Flags"]) if item else None
	out["name"] = GemRB.GetPlayerName (slot, 0)
	out["portraits"] = (str(GemRB.GetPlayerPortrait (slot, 0)), str(GemRB.GetPlayerPortrait (slot, 1)))
	return out

def Check():
	import CharGenEnd
	lines = []
	failed = 0
	runGame = CharGenEnd.RunGame
	CharGenEnd.RunGame = lambda pc: None
	tob = 1 if globals().get ("CHECK_TOB") else 0
	oldgame = GemRB.GetVar ("oldgame")
	if tob:
		GemRB.SetVar ("oldgame", 0) # GameCheck.IsTOB: STARTXP2 and no SoA Bhaal powers
	try:
		for n, spec in enumerate(CHARACTERS):
			single = 1
			session = 2 + n
			cls = Make(single, spec)
			text = GemRB.SessionDescribe (single, cls)
			# single player chargen's end, outside the session branch
			GemRB.SetVar ("ValhallaCharGen", 0)
			CharGenEnd.OnLoad ()
			GemRB.SetVar ("ValhallaCharGen", 1)
			if tob:
				# the expansion's start for a fresh ToB game (Game.GameExpansion), then postSetup
				import Game, Spellbook
				Game.FixProtagonist (single)
				# (postSetup's EquipWeapon() is an action: it waits for the game to run)
				if Spellbook.HasSorcererBook (single):
					GemRB.ChargeSpells (single)
			# a session's character is made at level 1 with no experience (GUICG2 in a session
			# chargen, as both sides were made here); the start gives it the campaign's
			# (SessionCharGen::GrantStartExperience), to level up in the game
			made = (GemRB.GetPlayerStat (single, IE_XP, 1), GemRB.GetPlayerStat (single, IE_LEVEL, 1))
			startXP = CommonTables.ClassSkills.GetValue (GUICommon.GetClassRowName (single), "STARTXP2" if tob else "STARTXP", GTV_INT)
			GemRB.SetPlayerStat (single, IE_XP, startXP)
			GemRB.SessionCreateLocal (session, text, tob, 1)
			a = Snapshot (single)
			b = Snapshot (session)
			diffs = [k for k in a if a[k] != b[k]]
			if made != (0, 1) or GemRB.GetPlayerStat (session, IE_LEVEL, 1) != 1 or GemRB.GetPlayerStat (session, IE_XP, 1) != startXP or startXP <= 0:
				failed += 1
				lines.append ("DIFF %s: made with %d XP at level %d, started with %d XP at level %d (want 0 XP at level 1, then %d XP)" % (spec[0],
					made[0], made[1], GemRB.GetPlayerStat (session, IE_XP, 1), GemRB.GetPlayerStat (session, IE_LEVEL, 1), startXP))
			elif diffs:
				failed += 1
				lines.append ("DIFF %s: %s" % (spec[0], "; ".join ("%s %s/%s" % (k, a[k], b[k]) for k in diffs[:20])))
			else:
				lines.append ("SAME %s (%s, made at level 1, starts with %d XP, %d values)" % (spec[0], cls, GemRB.GetPlayerStat (single, IE_XP, 1), len(a)))
	except Exception as e:
		import traceback
		lines.append ("ERROR " + traceback.format_exc ().replace ("\n", " | "))
		failed += 1
	CharGenEnd.RunGame = runGame
	GemRB.SetVar ("oldgame", oldgame)
	lines.append ("RESULT %s" % ("ok" if not failed else "%d failed" % failed))
	with open (CHECK_OUT, "w") as f:
		f.write ("\n".join (lines) + "\n")

if not globals().get ("CHECK_LIBRARY"):
	Check ()
