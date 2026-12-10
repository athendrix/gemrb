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
	groups = [ RunTextAreaTests, RunRadialMenuTests, RunRules5eTests ]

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
# x family of tests
#
