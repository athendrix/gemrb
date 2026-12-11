# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# The level-up of 5e per-class levels (5erules.2da PER_CLASS_LEVELS; fork/5e/README.md): the class
# picker shown before the level-up window, and what LevelUp.py does differently for the chosen class.
# The rules are in PerClass5e.py (pure functions); the engine keeps the class levels
# (GemRB.GetClassLevels5e) and applies the level (GemRB.TakeClassLevel5e: class level, character
# level, hit points, class abilities).

import GemRB
import GameCheck
import GUICommon
import CommonTables
import PerClass5e
import Rules5e
from GUIDefines import *
from ie_stats import *

# (pc, class ID) chosen for the level-up in progress
Choice = None

PickerWindow = None
PickerButtons = {}

ABILITY_STATS = { "STR": IE_STR, "DEX": IE_DEX, "CON": IE_CON, "INT": IE_INT, "WIS": IE_WIS, "CHA": IE_CHR }

def ClassName (classID):
	return GUICommon.GetClassRowName (classID, "class")

def Eligible (pc):
	"""PER_CLASS_LEVELS is on and the character is single-classed (or already has per-class levels)."""

	if not Rules5e.PerClassLevels () or GameCheck.IsIWD2 ():
		return False
	if GemRB.GetClassLevels5e (pc):
		return True
	# the multiclasses have class IDs of their own
	if GUICommon.IsDualClassed (pc):
		return False
	return GemRB.GetPlayerStat (pc, IE_CLASS) in PerClass5e.SINGLE_CLASSES

def ClassLevels (pc):
	"""The class levels by class ID: the engine's per-class levels, or {IE_CLASS: IE_LEVEL}."""

	levels = GemRB.GetClassLevels5e (pc)
	if levels:
		return dict(levels)
	return { GemRB.GetPlayerStat (pc, IE_CLASS): max(1, GemRB.GetPlayerStat (pc, IE_LEVEL, 1)) }

def AbilityScores (pc):
	return { name: GemRB.GetPlayerStat (pc, stat, 1) for name, stat in ABILITY_STATS.items () }

def GameClasses ():
	"""The game's single classes in the order of CLASSES.2DA (the chargen order)."""

	classes = []
	for i in range (CommonTables.Classes.GetRowCount ()):
		name = CommonTables.Classes.GetRowName (i)
		if CommonTables.Classes.GetValue (name, "MULTI", GTV_INT):
			continue
		classID = CommonTables.ClassText.GetValue (name, "CLASSID", GTV_INT)
		if classID in PerClass5e.SINGLE_CLASSES and classID not in classes:
			classes.append (classID)
	return classes

def Options (pc):
	"""The picker's (class ID, level, PerClass5e result) for this character."""

	levels = ClassLevels (pc)
	prerequisites = { cls: Rules5e.Prerequisites (ClassName (cls)) for cls in PerClass5e.SINGLE_CLASSES }
	primary = ClassName (GemRB.GetPlayerStat (pc, IE_CLASS))
	return PerClass5e.PickerOptions (levels, GameClasses (), prerequisites, AbilityScores (pc), \
		GemRB.GetPlayerStat (pc, IE_XP), Rules5e.XPTable (primary), Rules5e.CharacterLevelCap (), Rules5e.XPPerLevelAbove20 ())

def CanLevelUp (pc):
	"""The record screen's level-up button for eligible characters."""

	return any (result == PerClass5e.OK for cls, level, result in Options (pc))

def NeedsChoice (pc):
	return Eligible (pc) and (Choice is None or Choice[0] != pc)

def Active (pc):
	"""The level-up in progress takes a per-class level: a class other than the only one."""

	if Choice is None or Choice[0] != pc:
		return False
	levels = ClassLevels (pc)
	return len(levels) > 1 or Choice[1] not in levels

def ChosenClass ():
	return Choice[1] if Choice else 0

def ClearChoice ():
	global Choice
	Choice = None

###################################################
# the picker: the chargen class window (GUICG 2), one button per class with its level

def OpenClassPicker (pc, onChosen):
	"""Shows the classes; Done calls onChosen () with Choice set, Back cancels the level-up."""

	global PickerWindow, PickerButtons, Choice

	Choice = None
	PickerWindow = Window = GemRB.LoadWindow (2, "GUICG")
	PickerButtons = {}
	options = Options (pc)
	GemRB.SetVar ("PerClass5e", 0)

	TextArea = Window.GetControl (13)
	TextArea.SetText (17242)

	DoneButton = Window.GetControl (0)
	DoneButton.SetText (11973)
	DoneButton.SetDisabled (True)
	DoneButton.MakeDefault ()

	def ClassPress ():
		classID = GemRB.GetVar ("PerClass5e")
		text = CommonTables.ClassText.GetValue (ClassName (classID), "DESCSTR", GTV_REF)
		TextArea.SetText (text)
		DoneButton.SetDisabled (False)

	def DonePress ():
		global Choice
		classID = GemRB.GetVar ("PerClass5e")
		if not classID:
			return
		Choice = (pc, classID)
		ClosePicker ()
		onChosen ()

	def BackPress ():
		ClosePicker ()

	j = 0
	for classID, level, result in options:
		# the chargen layout: controls 2-9, then 15-18 (and a new one for the EE shaman)
		cid = j + 7 if j > 7 else j + 2
		j += 1
		Button = Window.GetControl (cid)
		if not Button:
			if not GameCheck.IsAnyEE ():
				continue
			Button = Window.CreateButton (cid, 22, 416, 340, 32)
			Button.SetSprites ("guichlng", 0, 0, 1, 2, 3)
			Button.SetFlags (IE_GUI_BUTTON_PICTURE, OP_OR)
			Button.SetFlags (IE_GUI_BUTTON_NO_IMAGE, OP_NAND)
		Button.SetFlags (IE_GUI_BUTTON_RADIOBUTTON, OP_OR)
		label = GemRB.GetString (CommonTables.ClassText.GetValue (ClassName (classID), "LOWER", GTV_INT))
		if level:
			label += " " + str(level)
		Button.SetText (label)
		Button.SetVarAssoc ("PerClass5e", classID)
		Button.OnPress (ClassPress)
		Button.SetState (IE_GUI_BUTTON_ENABLED if result == PerClass5e.OK else IE_GUI_BUTTON_DISABLED)
		PickerButtons[classID] = Button
	# the remaining chargen controls
	for cid in list(range (j + 2, 10)) + list(range (max(15, j + 7), 19)):
		Button = Window.GetControl (cid)
		if Button:
			Button.SetState (IE_GUI_BUTTON_DISABLED)
			Button.SetText ("")
	MultiButton = Window.GetControl (10)
	if MultiButton:
		MultiButton.SetState (IE_GUI_BUTTON_DISABLED)
		MultiButton.SetText ("")

	BackButton = Window.GetControl (14)
	BackButton.SetText (15416)
	BackButton.MakeEscape ()
	BackButton.OnPress (BackPress)
	DoneButton.OnPress (DonePress)
	Window.ShowModal (MODAL_SHADOW_GRAY)

def ClosePicker ():
	global PickerWindow
	if PickerWindow:
		PickerWindow.Close ()
		PickerWindow = None

###################################################
# the level-up window for the chosen class (LevelUp.py)

def LevelLists (pc):
	"""Classes, Level and LevelDiff for LevelUp.py: the chosen class, its next level, one level."""

	classID = ChosenClass ()
	level = ClassLevels (pc).get (classID, 0) + 1
	return [classID], [level, 0, 0], [1, 0, 0]

def NewLevels (pc):
	levels = ClassLevels (pc)
	levels[ChosenClass ()] = levels.get (ChosenClass (), 0) + 1
	return levels

def HitDice (classID, pc):
	"""The hit point table rows (sides, rolls, bonus) of a class (its kit's table when it has one)."""

	HPClassTable = GemRB.LoadTable ("hpclass", False, True)
	if not HPClassTable:
		return []
	rowName = ClassName (classID)
	Kit = GUICommon.GetKitIndex (pc)
	if Kit and CommonTables.KitList.GetValue (Kit, 7) == classID: # CLASS
		KitName = GUICommon.GetKitRowName (pc, True, Kit)
		if HPClassTable.GetRowIndex (KitName) is not None:
			rowName = KitName
	if HPClassTable.GetRowIndex (rowName) is None:
		return []
	table = GemRB.LoadTable (HPClassTable.GetValue (rowName, "TABLE", GTV_STR), False, True)
	if not table:
		return []
	return [(table.GetValue (i, 0, GTV_INT), table.GetValue (i, 1, GTV_INT), table.GetValue (i, 2, GTV_INT)) \
		for i in range (table.GetRowCount ())]

def HitPointGain (pc):
	"""The hit points the chosen class's level brings (GemRB.TakeClassLevel5e adds them)."""

	classID = ChosenClass ()
	return PerClass5e.ClassLevelHitPoints (HitDice (classID, pc), NewLevels (pc)[classID])

def SetupStats (pc):
	"""THAC0 and 2e saves of the first class at the new character level; lore of the chosen class."""

	import LUCommon
	total = PerClass5e.CharacterLevel (NewLevels (pc))
	LUCommon.SetupSavingThrows (pc, [total, 0, 0])
	LUCommon.SetupThaco (pc, [total, 0, 0])

	LoreTable = GemRB.LoadTable ("lore")
	name = ClassName (ChosenClass ())
	if name == "SORCERER":
		name = "MAGE"
	elif name == "MONK":
		name = "CLERIC"
	rate = LoreTable.GetValue (name, "RATE", GTV_INT)
	if rate:
		GemRB.SetPlayerStat (pc, IE_LORE, GemRB.GetPlayerStat (pc, IE_LORE, 1) + rate)

def SlotTable (tableName, level, size):
	"""A slot table's row for a class level (counts by spell level from 1)."""

	if not tableName or tableName == "*":
		return [0] * size
	table = GemRB.LoadTable (tableName, False, True)
	if not table:
		return [0] * size
	return [table.GetValue (str(level), str(i + 1), GTV_INT) or 0 for i in range (min(size, table.GetColumnCount ()))]

def ClassBook (classID):
	"""The book of a class and its slot table: ("WIZARD", MAGESPELL) or ("PRIEST", CLERICSPELL/DRUIDSPELL)."""

	import Spellbook
	name = ClassName (classID)
	mage = CommonTables.ClassSkills.GetValue (name, "MAGESPELL", GTV_STR)
	cleric = CommonTables.ClassSkills.GetValue (name, "CLERICSPELL", GTV_STR)
	druid = CommonTables.ClassSkills.GetValue (name, "DRUIDSPELL", GTV_STR)
	if mage != "*":
		return "WIZARD", mage
	if cleric != "*":
		return "PRIEST", cleric
	if druid != "*":
		return "PRIEST", Spellbook.GetPriestSpellTable (druid)
	return None, None

def SpellSlots (levels):
	"""The slots of both books for these class levels (PerClass5e.CombinedSlots)."""

	books, tables, kinds = {}, {}, {}
	for cls in levels:
		books[cls], tables[cls] = ClassBook (cls)
		kinds[cls] = Rules5e.CasterKind (ClassName (cls))
		if kinds[cls] == "*" and books[cls]:
			# without CASTER data: casters with a book count as full casters
			kinds[cls] = "FULL"
	sizes = { "WIZARD": 9, "PRIEST": 7 }
	own = lambda cls, level: SlotTable (tables[cls], level, sizes.get (books[cls], 9))
	full = lambda casterLevel: SlotTable ("MXSPLWIZ", casterLevel, 9)
	return PerClass5e.CombinedSlots (levels, kinds, books, own, full)

def NewSpellSlots (pc):
	"""(old wizard, new wizard, old priest, new priest) slot counts for the level-up news."""

	old = SpellSlots (ClassLevels (pc))
	new = SpellSlots (NewLevels (pc))
	return old["WIZARD"], new["WIZARD"], old["PRIEST"], new["PRIEST"]

def SetSpellSlots (pc, wizard, priest):
	"""Sets both books' slot counts (they can also shrink when the shared slots are split anew)."""

	for i in range (len(wizard)):
		GemRB.SetMemorizableSpellsCount (pc, wizard[i], IE_SPELL_TYPE_WIZARD, i)
	for i in range (len(priest)):
		GemRB.SetMemorizableSpellsCount (pc, priest[i], IE_SPELL_TYPE_PRIEST, i)

def TakeLevel (pc):
	"""Applies the chosen class's level in the engine; returns the GemRB.TakeClassLevel5e result."""

	result = GemRB.TakeClassLevel5e (pc, ChosenClass ())
	if result != PerClass5e.OK:
		print ("PerClass5e: could not take a level in class", ChosenClass (), "result", result)
	return result
