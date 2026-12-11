# SPDX-FileCopyrightText: 2015 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

import GemRB
from GUIDefines import *
import GUIClasses
import inspect

# all test groups return a tuple: (successes, failures, msg)
# all test cases return a tuple: (status, msg)

# runs individual test groups and keeps score
def RunTests():
	groups = [ RunTextAreaTests, RunRadialMenuTests, RunRules5eTests, RunMulticlass5eTests, RunPerClass5eTests ]

	successes = 0
	failures = 0
	msg = "\n"
	for group in groups:
		results = group ()
		successes += results[0]
		failures += results[1]
		msg += results[2] + "\n"

	total = successes + failures
	msg += "TOTAL tests: %d\tsuccess: %d\tfailure: %d\n" %(total, successes, failures)
	return DisplayTestResult ("TESTS", failures, 0, msg)[1]

def DisplayTestResult (name, actual, expected, intro=""):
	status = (actual == expected)
	if status:
		msg = "%s:\t\t[color=00ff00]passed[/color]\n" %(name)
	else:
		msg = "%s:\t\t[color=ff0000]FAILURE![/color]\n" %(name)
		print("Expected:+" + repr(expected) + "+")
		print("Actual  :+" + repr(actual) + "+")

	return (status, intro+msg)

# returns function name
def Me():
	f = inspect.currentframe().f_back
	name = f.f_code.co_name
	# strip prefix
	return name.split("_")[1]

###################################################
# actual tests follow
#

# fits perfectly
fmline = "supercalifragilisticexpialidociousnessOFantidisestablishmentarianSesquipedalianists"

# TextArea family of tests
def RunTextAreaTests():
	MessageTA = GemRB.GetView ("MTA")

	tests = [ TA_SetEmpty, TA_SetNone, TA_SetSpaces, TA_SetSupercali, TA_SetSupercali2, TA_SetMonk ]
	tests += [ TA_AppendEmpty, TA_AppendSpace, TA_AppendNewline, TA_AppendNewlines, \
		TA_AppendNewlinesAtStart, TA_AppendSupercali, TA_AppendSupercali2, \
		TA_AppendRef, TA_AppendRef2, TA_AppendRef3 ]
	tests += [ TA_PrependEmpty, TA_PrependSpace, TA_PrependNewline, TA_PrependNewlines, \
		TA_PrependTabs, TA_PrependTabsTag, TA_PrependTabsIncompleteTag ]
	msg = "Testing TextAreas\n"
	successes = 0
	failures = 0
	for test in tests:
		results = test (MessageTA)
		if results[0] == True:
			successes += 1
		else:
			failures += 1
		msg += results[1]
		MessageTA.SetText("") # reset

	return (successes, failures, msg)

def TA_AppendEmpty(TA):
	return TA_AppendText (TA, Me(), "")

def TA_AppendSpace(TA):
	return TA_AppendText (TA, Me(), " ")

def TA_AppendNewline(TA):
	return TA_AppendText (TA, Me(), "\n")

def TA_AppendNewlines(TA):
	return TA_AppendText (TA, Me(), "\n\n\n")

def TA_AppendNewlinesAtStart(TA):
	TA.Append ("---")
	return TA_AppendText (TA, Me(), "\n\nTEST")

def TA_AppendSupercali(TA):
	return TA_AppendText (TA, Me(), fmline)

def TA_AppendSupercali2(TA):
	TA.SetText (fmline[:-10])
	return TA_AppendText (TA, Me(), fmline * 3)

str1 = GemRB.GetString (1)
def TA_AppendRef(TA):
	return TA_AppendText (TA, Me(), 1, str1)

def TA_AppendRef2(TA):
	TA.SetText ("lalala")
	return TA_AppendText (TA, Me(), 1, "lalala"+str1)

def TA_AppendRef3(TA):
	TA.Append (1)
	TA.Append (': ')
	return TA_AppendText (TA, Me(), 1, str1+": "+str1)

def TA_AppendText(TA, name, text, expected=-1):
	old = TA.QueryText ()
	if expected == -1:
		expected = old+text

	TA.Append (text)
	new = TA.QueryText ()

	return DisplayTestResult (name, new, expected)

def TA_SetEmpty(TA):
	return TA_SetText (TA, Me(), "")

def TA_SetNone(TA):
	return TA_SetText (TA, Me(), None, "")

def TA_SetSpaces(TA):
	return TA_SetText (TA, Me(), "  \t\t  ")

def TA_SetSupercali(TA):
	return TA_SetText (TA, Me(), fmline)

def TA_SetSupercali2(TA):
	return TA_SetText (TA, Me(), fmline*3)

str2 = GemRB.GetString (2)
def TA_SetMonk(TA):
	return TA_SetText (TA, Me(), 2, str2)

def TA_SetText(TA, name, text, expected=-1):
	TA.SetText (text)
	new = TA.QueryText ()
	if expected == -1:
		expected = text

	return DisplayTestResult (name, new, expected)

def TA_PrependEmpty(TA):
	return TA_PrependText (TA, Me(), "")

def TA_PrependSpace(TA):
	return TA_PrependText (TA, Me(), " ")

def TA_PrependNewline(TA):
	return TA_PrependText (TA, Me(), "\n")

def TA_PrependNewlines(TA):
	return TA_PrependText (TA, Me(), "\n\n\n")

def TA_PrependTabs(TA):
	return TA_PrependText (TA, Me(), "\t\t")

def TA_PrependTabsIncompleteTag(TA):
	return TA_PrependText (TA, Me(), "\t\t", "[color=0000ff]", "\t\t")

def TA_PrependTabsTag(TA):
	return TA_PrependText (TA, Me(), "\t\t", "[color=0000ff]asd[/color]", "\t\tasd")

def TA_PrependText(TA, name, text, old=-1, expected=-1):
	if old == -1:
		old = TA.QueryText ()
	if expected == -1:
		expected = text+old

	TA.SetText (text+old)
	new = TA.QueryText ()

	return DisplayTestResult (name, new, expected)

###################################################
# radial quick menu (GUIScripts/RadialMenu.py): the menu model for the demo's protagonist, pagination,
# and the window (open, rings, back, close, pause restored)

def RunRadialMenuTests():
	import RadialMenu
	results = []
	pc = 1
	ring = RadialMenu.TopRing (pc)
	print ("RadialMenu model:\n" + RadialMenu.DescribeRing (ring))
	labels = [e.label for e in ring.entries]
	results.append (DisplayTestResult ("Radial_TopLabels", labels, ["Attack", "Spells", "Abilities", "Items", "Modal", "Quick slots"]))
	spells = RadialMenu.UsableSpells (pc, False)
	results.append (DisplayTestResult ("Radial_SpellsEnabled", ring.entries[1].enabled, len(spells) > 0))
	innates = RadialMenu.UsableSpells (pc, True)
	results.append (DisplayTestResult ("Radial_AbilitiesEnabled", ring.entries[2].enabled, len(innates) > 0))
	# no action bar art in the demo: no modal / quick slot wedges
	results.append (DisplayTestResult ("Radial_NoActionRow", ring.entries[4].enabled or ring.entries[5].enabled, False))
	page = GemRB.GetRadialPage (9, 1)
	results.append (DisplayTestResult ("Radial_Page", (page["First"], page["Count"], page["More"], page["Pages"]), (7, 2, True, 2)))

	GemRB.GameSelectPC (pc, True, SELECT_REPLACE)
	wasPaused = GemRB.GamePause (3, 1)
	RadialMenu.OpenRadialMenu ()
	results.append (DisplayTestResult ("Radial_Open", (RadialMenu.IsOpen (), len(RadialMenu.Wedges)), (True, 6)))
	results.append (DisplayTestResult ("Radial_Paused", bool(GemRB.GamePause (3, 1)), True))
	# a disabled wedge does nothing; an enabled category opens its ring and B comes back
	for idx, entry in enumerate (ring.entries):
		if entry.kind == "ring":
			RadialMenu.RadialHighlight (idx)
			RadialMenu.RadialActivate ()
			results.append (DisplayTestResult ("Radial_Ring" + str(idx), len(RadialMenu.Stack), 2 if entry.enabled else 1))
			if len(RadialMenu.Stack) > 1:
				RadialMenu.RadialBack ()
	results.append (DisplayTestResult ("Radial_Back", (RadialMenu.IsOpen (), len(RadialMenu.Stack)), (True, 1)))
	RadialMenu.RadialPage (1) # single page: nothing happens
	results.append (DisplayTestResult ("Radial_SinglePage", len(RadialMenu.Wedges), 6))
	RadialMenu.RadialBack ()
	results.append (DisplayTestResult ("Radial_Closed", RadialMenu.IsOpen (), False))
	results.append (DisplayTestResult ("Radial_PauseRestored", bool(GemRB.GamePause (3, 1)), bool(wasPaused)))

	if GemRB.GetVar ("RadialMenuDemo"):
		# leave it open for a look (smoke test screenshots)
		RadialMenu.OpenRadialMenu ()
		RadialMenu.RadialHighlight (GemRB.GetVar ("RadialMenuDemo") - 1)

	msg = "Testing the radial menu\n"
	successes = sum (1 for r in results if r[0])
	failures = len(results) - successes
	for r in results:
		msg += r[1]
	print (msg)
	return (successes, failures, msg)

###################################################
# optional 5e rules (GUIScripts/Rules5e.py, fork/5e/README.md): off without the game's tables,
# and the decisions with switches faked on

def RunRules5eTests():
	import Rules5e
	results = []
	ABJURER = 0x40
	GENERALIST = 0x4000
	CHAOTIC = 0x20 # some alignment exclusion bit

	# the demo ships no 5erules.2da or 5eclass.2da
	results.append (DisplayTestResult ("5e_OffSwitches", [Rules5e.NoSpecialistSlot (), Rules5e.NoOppositionSchools (), \
		Rules5e.PreparedPriests (), Rules5e.SpontaneousScrolls (), Rules5e.Switch ("SAVES")], [False] * 4 + [0]))
	results.append (DisplayTestResult ("5e_OffBookType", Rules5e.BookType ("CLERIC", 1), 1))
	results.append (DisplayTestResult ("5e_OffKnown", Rules5e.KnownSpellsTable ("CLERIC"), None))
	results.append (DisplayTestResult ("5e_OffUsability", Rules5e.MageUsability (ABJURER, CHAOTIC), ABJURER | CHAOTIC))

	# fake the tables
	switches = { "NO_OPPOSITION": 1, "CLASS_BOOKTYPES": 1, "PREPARED_PRIESTS": 1 }
	classData = { ("CLERIC", "BOOKTYPE"): "3", ("MAGE", "BOOKTYPE"): "*" }
	oldSwitch, oldClassValue = Rules5e.Switch, Rules5e.ClassValue
	Rules5e.Switch = lambda name: switches.get (name, 0)
	Rules5e.ClassValue = lambda className, column: classData.get ((className, column), "*")
	try:
		results.append (DisplayTestResult ("5e_OnUsability", Rules5e.MageUsability (ABJURER, CHAOTIC), CHAOTIC))
		results.append (DisplayTestResult ("5e_OnGeneralist", Rules5e.MageUsability (GENERALIST, 0), GENERALIST))
		results.append (DisplayTestResult ("5e_OnBookType", Rules5e.BookType ("CLERIC", 1), 3))
		results.append (DisplayTestResult ("5e_OnBookTypeKept", Rules5e.BookType ("MAGE", 1), 1))
		results.append (DisplayTestResult ("5e_OnPrepared", Rules5e.PreparedPriests (), True))
		results.append (DisplayTestResult ("5e_OnSpecialistSlotKept", Rules5e.NoSpecialistSlot (), False))
	finally:
		Rules5e.Switch, Rules5e.ClassValue = oldSwitch, oldClassValue

	msg = "Testing the 5e rules\n"
	successes = sum (1 for r in results if r[0])
	failures = len(results) - successes
	for r in results:
		msg += r[1]
	print (msg)
	return (successes, failures, msg)

###################################################
# 5e per-class levels (GUIScripts/PerClass5e.py): the numbers of tests/core/Test_PerClass5e.cpp,
# which checks the engine's copy of the rules, and the picker and spell slot rules

def RunPerClass5eTests():
	import PerClass5e as P
	import Rules5e
	results = []
	def Check (name, actual, expected):
		results.append (DisplayTestResult ("pc5e_" + name, actual, expected))

	# the switches: off without the tables
	Check ("Off", [Rules5e.PerClassLevels (), Rules5e.CharacterLevelCap (), Rules5e.XPPerLevelAbove20 (), \
		Rules5e.Prerequisites ("FIGHTER"), Rules5e.CasterKind ("MAGE")], [False, 20, 0, [], "*"])
	oldSwitchValue, oldClassValue = Rules5e.SwitchValue, Rules5e.ClassValue
	Rules5e.SwitchValue = lambda name, default: { "PER_CLASS_LEVELS": 1, "CHARACTER_LEVEL_CAP": 0 }.get (name, default)
	Rules5e.ClassValue = lambda className, column: { ("PALADIN", "PREREQ"): "STR13+CHA13", ("RANGER", "CASTER"): "half" }.get ((className, column), "*")
	try:
		Check ("On", [Rules5e.PerClassLevels (), Rules5e.CharacterLevelCap (), Rules5e.Prerequisites ("PALADIN"), \
			Rules5e.CasterKind ("RANGER")], [True, 0, [[("STR", 13), ("CHA", 13)]], "HALF"])
	finally:
		Rules5e.SwitchValue, Rules5e.ClassValue = oldSwitchValue, oldClassValue

	MAGE, FIGHTER, CLERIC, THIEF, BARD, PALADIN, FIGHTER_MAGE, DRUID, RANGER, SORCERER, MONK = 1, 2, 3, 4, 5, 6, 7, 11, 12, 19, 20
	Check ("Parse", [P.ParsePrerequisites ("STR13|DEX13"), P.ParsePrerequisites ("dex13+WIS13"), P.ParsePrerequisites ("*"), \
		P.ParsePrerequisites ("FOO13|INT12")], [[[("STR", 13)], [("DEX", 13)]], [[("DEX", 13), ("WIS", 13)]], [], [[("INT", 12)]]])
	prereqs = { MAGE: [[("INT", 13)]], FIGHTER: [[("STR", 13)], [("DEX", 13)]], CLERIC: [[("WIS", 13)]], \
		PALADIN: [[("STR", 13), ("CHA", 13)]], MONK: [[("DEX", 13), ("WIS", 13)]] }
	scores = { "STR": 15, "DEX": 12, "CON": 10, "INT": 14, "WIS": 10, "CHA": 13 }
	Check ("Meets", [P.MeetsPrerequisites (prereqs[c], scores) for c in (MAGE, FIGHTER, CLERIC, PALADIN, MONK)] + \
		[P.MeetsPrerequisites ([], scores), P.MeetsPrerequisites (prereqs[FIGHTER], { "DEX": 13 })], [True, True, False, True, False, True, True])

	xp = [0, 1500, 4000, 9000, 18000, 35000, 60000, 110000, 175000, 275000, 425000, 650000, 950000, \
		1350000, 1850000, 2500000, 3250000, 4100000, 5000000, 6000000, 100000000, 101000000]
	f5 = { FIGHTER: 5 }
	fm53 = { FIGHTER: 5, MAGE: 3 }
	big = 99999999
	def C (levels, cls, money = big, table = xp, cap = 20):
		return P.CheckClassLevelUp (levels, cls, prereqs, scores, money, table, cap)
	Check ("Check", [C (f5, MAGE), C (f5, FIGHTER), C (f5, FIGHTER_MAGE), C ({}, FIGHTER), C (f5, CLERIC), \
		C ({ MONK: 2 }, MAGE), C ({ MONK: 2 }, MONK)], [P.OK, P.OK, P.NOT_A_CLASS, P.NOT_A_CLASS, P.PREREQUISITES, P.PREREQUISITES, P.OK])
	Check ("CheckXP", [C (f5, MAGE, 34999), C (f5, MAGE, 35000), C (fm53, MAGE, 174999), C (fm53, FIGHTER, 175000), \
		C (fm53, MAGE, 0, [])], [P.NOT_ENOUGH_XP, P.OK, P.NOT_ENOUGH_XP, P.OK, P.OK])
	f19m1 = { FIGHTER: 19, MAGE: 1 }
	f20m5 = { FIGHTER: 20, MAGE: 5 }
	Check ("CheckCaps", [C (f19m1, FIGHTER), C (f19m1, FIGHTER, cap = 0), C (f19m1, FIGHTER, 6999999, cap = 0), \
		C (f20m5, FIGHTER, cap = 0), C (f20m5, MAGE, cap = 0)], [P.CHARACTER_CAP, P.OK, P.NOT_ENOUGH_XP, P.CLASS_CAP, P.OK])
	Check ("Thresholds", [P.LevelUpXP (xp, n) for n in (1, 2, 9, 20, 21)] + [P.LevelUpXP (xp, 21, 0), P.LevelUpXP (xp, 40, 0), \
		P.LevelUpXP (xp, 22, 0, 500000)], [0, 1500, 175000, 6000000, -1, 7000000, 26000000, 7000000])
	Check ("CharacterLevel", [P.CharacterLevel (fm53), P.CharacterLevel ({}), P.CharacterLevel ({ MAGE: 0, THIEF: 2 })], [8, 0, 2])

	# the picker: the game's classes with their levels and whether they can be taken
	options = P.PickerOptions (fm53, [MAGE, FIGHTER, CLERIC, THIEF, FIGHTER_MAGE], prereqs, scores, 175000, xp)
	Check ("Picker", options, [(MAGE, 3, P.OK), (FIGHTER, 5, P.OK), (CLERIC, 0, P.PREREQUISITES), (THIEF, 0, P.OK)])
	Check ("PickerXP", [r for c, l, r in P.PickerOptions (fm53, [MAGE, THIEF], prereqs, scores, 0, xp)], [P.NOT_ENOUGH_XP] * 2)
	Check ("CanLevelUp", [P.CanLevelUp (fm53, prereqs, scores, 175000, xp), P.CanLevelUp (fm53, prereqs, scores, 174999, xp)], [True, False])

	# hit points: the class's average; a new class's first level from the level 2 row
	fighterHP = [(1, 10, 0)] + [(1, 6, 0)] * 19
	mageHP = [(6, 1, 0)] * 20
	Check ("HP", [P.ClassLevelHitPoints (fighterHP, 1), P.ClassLevelHitPoints (fighterHP, 6), P.ClassLevelHitPoints (mageHP, 1), \
		P.ClassLevelHitPoints (mageHP, 25), P.ClassLevelHitPoints ([], 2), P.ClassLevelHitPoints ([(0, 0, 0)] * 2, 2)], [6, 6, 4, 4, 0, 1])

	# spell slots: the combined caster level, full + half rounded up; pact magic apart
	kinds = { MAGE: "FULL", CLERIC: "FULL", DRUID: "FULL", BARD: "FULL", SORCERER: "FULL", PALADIN: "HALF", RANGER: "HALF", FIGHTER: "*" }
	Check ("CasterLevel", [P.CasterLevel ({ MAGE: 3, CLERIC: 3 }, kinds), P.CasterLevel ({ PALADIN: 5, MAGE: 2 }, kinds), \
		P.CasterLevel ({ RANGER: 1 }, kinds), P.CasterLevel ({ FIGHTER: 5, MAGE: 3 }, kinds), \
		P.CasterLevel ({ SORCERER: 4, 99: 3 }, dict(list (kinds.items ()) + [(99, "PACT")]))], [6, 5, 1, 3, 4])

	# the 5e full caster table (MXSPLWIZ), half casters (MXSPLPAL), by class level
	full = [[], [2], [3], [4, 2], [4, 3], [4, 3, 2], [4, 3, 3], [4, 3, 3, 1], [4, 3, 3, 2], [4, 3, 3, 3, 1], [4, 3, 3, 3, 2]]
	half = [[], [2], [2], [3], [3], [4, 2], [4, 2], [4, 3], [4, 3], [4, 3, 2]]
	books = { MAGE: "WIZARD", SORCERER: "WIZARD", BARD: "WIZARD", CLERIC: "PRIEST", DRUID: "PRIEST", PALADIN: "PRIEST", RANGER: "PRIEST", FIGHTER: None }
	def Own (cls, level):
		table = half if kinds[cls] == "HALF" else full
		return (table[min(level, len(table) - 1)] + [0] * 9)[:9]
	def Full (level):
		return (full[min(level, len(full) - 1)] + [0] * 9)[:9]
	def Slots (levels):
		slots = P.CombinedSlots (levels, kinds, books, Own, Full)
		return [slots["WIZARD"][:5], slots["PRIEST"][:5]]
	# one caster: its own table
	Check ("SlotsOne", Slots ({ FIGHTER: 5, MAGE: 3 }), [[4, 2, 0, 0, 0], [0] * 5])
	Check ("SlotsHalf", Slots ({ FIGHTER: 5, PALADIN: 5 }), [[0] * 5, [4, 2, 0, 0, 0]])
	# cleric 3 / wizard 3: a 6th-level caster's 4/3/3 shared (ties alternate); both cast up to 2nd
	# level, so the 3rd-level slots become 2nd-level ones
	Check ("SlotsClericWizard", Slots ({ CLERIC: 3, MAGE: 3 }), [[2, 3, 0, 0, 0], [2, 3, 0, 0, 0]])
	# two arcane classes share the wizard book: a 4th-level caster's 4/3, but neither casts
	# 2nd-level spells yet, so all are 1st-level slots
	Check ("SlotsSameBook", Slots ({ MAGE: 2, SORCERER: 2 }), [[7, 0, 0, 0, 0], [0] * 5])
	Check ("SlotsSameBook2", Slots ({ MAGE: 3, SORCERER: 3 }), [[4, 6, 0, 0, 0], [0] * 5])
	# paladin 4 / wizard 5: caster level 7 (4/3/3/1) split 2:5; the paladin casts 1st level, the
	# wizard up to 3rd
	Check ("SlotsPaladinWizard", Slots ({ PALADIN: 4, MAGE: 5 }), [[3, 2, 3, 0, 0], [3, 0, 0, 0, 0]])
	# the total is the 5e multiclass table's
	Check ("SlotsTotal", [sum (sum (b) for b in Slots (l)) for l in ({ CLERIC: 3, MAGE: 3 }, { PALADIN: 4, MAGE: 5 }, { CLERIC: 5, DRUID: 4, MAGE: 1 })], [10, 11, 15])
	Check ("SlotsNoCaster", Slots ({ FIGHTER: 5, THIEF: 3 }), [[0] * 5, [0] * 5])

	msg = "Testing 5e per-class levels\n"
	successes = sum (1 for r in results if r[0])
	failures = len(results) - successes
	for r in results:
		msg += r[1]
	print (msg)
	return (successes, failures, msg)

###################################################
# 5e multiclassing (GUIScripts/Multiclass5e.py): the numbers of tests/core/Test_Multiclass5e.cpp,
# which checks the engine's copy of the formulas

def RunMulticlass5eTests():
	import Multiclass5e as M
	import Rules5e
	results = []
	def Check (name, actual, expected):
		results.append (DisplayTestResult ("mc5e_" + name, actual, expected))

	# the switches: off without the tables, the percent defaults to 75
	Check ("Off", [Rules5e.MulticlassTogether (), Rules5e.DualClass5e (), Rules5e.MulticlassXPPercent ()], [False, False, 75])
	Levels = Rules5e.LevelRules ()
	Check ("OffLevelRules", [Levels.percent, Levels.cap, Levels.tripleCap, Levels.above20], [75, 20, 7, 0])
	Check ("OffXPTable", Rules5e.XPTable ("FIGHTER"), [])
	oldSwitchValue = Rules5e.SwitchValue
	Rules5e.SwitchValue = lambda name, default: { "MULTICLASS_TOGETHER": 1, "MULTICLASS_XP_PERCENT": 60, "CHARACTER_LEVEL_CAP": 0 }.get (name, default)
	try:
		Check ("OnSwitches", [Rules5e.MulticlassTogether (), Rules5e.DualClass5e (), Rules5e.MulticlassXPPercent ()], [True, False, 60])
		Levels = Rules5e.LevelRules ()
		Check ("OnLevelRules", [Levels.percent, Levels.cap, Levels.tripleCap, Levels.above20], [60, 0, 7, 0])
	finally:
		Rules5e.SwitchValue = oldSwitchValue

	# the BG5e mod's XPLEVEL.2DA row
	xp = [0, 1500, 4000, 9000, 18000, 35000, 60000, 110000, 175000, 275000, 425000, 650000, 950000, \
		1350000, 1850000, 2500000, 3250000, 4100000, 5000000, 6000000, 100000000, 101000000]
	R = M.LevelRules ()
	Check ("X", [R.CharacterLevelXP (xp, n) for n in (0, 1, 2, 20, 21, 60)], [0, 0, 1500, 6000000, 7000000, 46000000])
	Check ("XStep", [M.LevelRules (above20 = 500000).CharacterLevelXP (xp, 22), R.CharacterLevelXP ([0, 1500], 21)], [7000000, -1])
	Check ("Two", [R.MulticlassXP (xp, 2, L) for L in (1, 2, 3, 10, 11)], [0, 6750, 26250, 4500000, -1])
	Check ("TwoLevel", [R.MulticlassLevelForXP (xp, 2, x) for x in (0, 6749, 6750, 26250, 99999999)], [1, 1, 2, 3, 10])
	Check ("Three", [R.MulticlassXP (xp, 3, L) for L in (1, 2, 3, 6, 7, 8)], [0, 26250, 131250, 3075000, 5250000, -1])
	Check ("ThreeLevel", [R.MulticlassLevelForXP (xp, 3, x) for x in (26249, 26250, 99999999)], [1, 2, 7])
	Derived = M.LevelRules (tripleCap = 0)
	Check ("TripleDerived", [Derived.MaxClassLevelOf (3), Derived.MulticlassXP (xp, 3, 7)], [6, -1])
	Check ("Caps", [R.MaxClassLevelOf (1), R.MaxClassLevelOf (2), R.MaxClassLevelOf (3), R.CharacterLevelAllowed (20), \
		R.CharacterLevelAllowed (21), R.LevelUpXP (xp, 20), R.LevelUpXP (xp, 21), R.IgnoresXPCap ()], [20, 10, 7, True, False, 6000000, -1, False])
	U = M.LevelRules (cap = 0)
	Check ("Uncapped", [U.IgnoresXPCap (), U.MaxClassLevelOf (2), U.MaxClassLevelOf (3), U.MulticlassXP (xp, 3, 20), \
		U.MulticlassXP (xp, 3, 21), U.MulticlassXP (xp, 2, 11), U.MulticlassLevelForXP (xp, 2, 99999999), U.LevelUpXP (xp, 40), \
		U.DualClassXP (xp, 20, 20), U.DualClassXP (xp, 20, 21)], [True, 20, 20, 34500000, -1, 6000000, 20, 26000000, 26000000, -1])
	Check ("Percent", [M.LevelRules (100).MulticlassXP (xp, 2, 2), M.LevelRules (50).MulticlassXP (xp, 2, 2), \
		R.MulticlassXP ([0, 1001], 1, 2), R.MulticlassXP ([0, 2000000000], 1, 2)], [9000, 4500, 751, 1500000000])
	Check ("Dual", [R.DualClassXP (xp, 5, n) for n in (1, 2, 15, 16)], [35000, 60000, 6000000, -1])
	Check ("DualLevel", [R.DualClassLevelForXP (xp, 5, 1, 59999), R.DualClassLevelForXP (xp, 5, 1, 60000), \
		R.DualClassLevelForXP (xp, 5, 1, 99999999), R.DualClassLevelForXP (xp, 5, 3, 0)], [1, 2, 15, 3])
	Check ("ConLevels", [M.ConBonusLevels (6, 20), M.ConBonusLevels (24, 20), M.ConBonusLevels (12, 9), M.ConBonusLevels (-1, 9)], [6, 20, 9, 0])

	# hit point rows (sides, rolls, bonus), the mod's "value d1" tables
	def Table (first, later):
		return [(1, first, 0)] + [(1, later, 0)] * 19
	fighter, mage, thief = Table (10, 6), Table (6, 4), Table (8, 5)
	Check ("LevelHP", [M.LevelHitPoints ((1, 10, 0), True), M.LevelHitPoints ((10, 1, 0), True), M.LevelHitPoints ((10, 1, 0), False), \
		M.LevelHitPoints ((6, 1, 0), False), M.LevelHitPoints ((8, 1, 0), False), M.LevelHitPoints ((12, 1, 0), False), \
		M.LevelHitPoints ((4, 2, 1), False), M.LevelHitPoints ((0, 0, 3), False)], [10, 10, 6, 4, 5, 7, 7, 3])
	Check ("FMCreation", M.MulticlassHitPoints ([(fighter, 0, 1), (mage, 0, 1)]), 14)
	Check ("FMLevelUp", M.MulticlassHitPoints ([(fighter, 1, 2), (mage, 1, 2)]), 10)
	Check ("FMFrom33", M.MulticlassHitPoints ([(fighter, 0, 3), (mage, 0, 3)]), 34)
	Check ("MFCreation", M.MulticlassHitPoints ([(mage, 0, 1), (fighter, 0, 1)]), 12)
	Check ("FMTCreation", M.MulticlassHitPoints ([(fighter, 0, 1), (mage, 0, 1), (thief, 0, 1)]), 19)
	Check ("FMTLevelUp", M.MulticlassHitPoints ([(fighter, 1, 2), (mage, 1, 2), (thief, 1, 2)]), 15)
	Check ("DualHP", [M.MulticlassHitPoints ([(mage, 0, 1), (None, 5, 5)]), M.MulticlassHitPoints ([(mage, 1, 3), (None, 5, 5)])], [4, 8])
	Check ("MinHP", M.MulticlassHitPoints ([([(0, 0, 0)] * 3, 1, 3)]), 2)
	Check ("CharacterLevel", [M.CharacterLevel ([3, 3, 0]), M.CharacterLevel ([6, 6, 6]), M.CharacterLevel ([1, 5, -1])], [6, 18, 6])

	msg = "Testing 5e multiclassing\n"
	successes = sum (1 for r in results if r[0])
	failures = len(results) - successes
	for r in results:
		msg += r[1]
	print (msg)
	return (successes, failures, msg)

###################################################
# x family of tests
#
