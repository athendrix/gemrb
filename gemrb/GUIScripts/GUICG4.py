# SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

#character generation, ability (GUICG4)
import GemRB
try:
	import CharGenCommon # only bgs have it
except ImportError:
	pass
import GUICommon
import GUICommonWindows
import CommonTables
import GameCheck
from ie_stats import *
from GUIDefines import *
from ie_restype import RES_2DA

AbilityWindow = 0
TextAreaControl = 0
DoneButton = 0
Minimum = 0
Maximum = 0
Add = 0
KitIndex = 0
HasStrExtra = 0
MyChar = 0
# rules-spec 1.4: the 5e host option ABILITY_SCORES (GameOptions5e.py): 0 rolled, 1 point buy, 2 the standard array
Method5e = 0
Rules5eLoaded = False
PointBuyCosts = { 8: 0, 9: 1, 10: 2, 11: 3, 12: 4, 13: 5, 14: 7, 15: 9 }
PointBuyPoints = 27
StandardArray = (15, 14, 13, 12, 10, 8)

Abracead = GemRB.LoadTable ("ABRACEAD")
Abclsmod = GemRB.LoadTable ("ABCLSMOD", True)
Abclasrq = GemRB.LoadTable ("ABCLASRQ")
Abracerq = GemRB.LoadTable ("ABRACERQ")

def CalcLimits(Abidx):
	global Minimum, Maximum, Add

	Minimum = 3
	Maximum = 18

	RaceName = GUICommon.GetRaceRowName (MyChar)
	Race = Abracerq.GetRowIndex (RaceName)
	tmp = Abracerq.GetValue (Race, Abidx * 2, GTV_INT)
	if tmp > Minimum:
		Minimum = tmp

	tmp = Abracerq.GetValue (Race, Abidx * 2 + 1, GTV_INT)
	if tmp > Maximum:
		Maximum = tmp

	tmp = Abclasrq.GetValue (KitIndex, Abidx)
	if tmp > Minimum:
		Minimum = tmp

	Race = Abracead.GetRowIndex (RaceName)
	Add = Abracead.GetValue (Race, Abidx, GTV_INT)
	Minimum += Add
	Maximum += Add

	if Abclsmod:
		tmp = Abclsmod.GetValue (KitIndex, Abidx)
		Maximum += tmp
		Add += tmp

	if Minimum < 1:
		Minimum = 1
	if Maximum > 25:
		Maximum = 25

	return

# add a counter to the title label
def UpdatePointsLabel (points):
	points = str(points)
	sumLabel = AbilityWindow.GetControl (0x10000000)
	sumLabel.SetText (GemRB.GetString (11976) + ": " + points)
	sumLabel2 = AbilityWindow.GetControl (0x10000000 + 40)
	if sumLabel2:
		sumLabel2.SetText (points)

# TODO: now we don't handle extra strength in steps — shouldn't it be the case (0/33/66/99/100)?
# in pst we go to great lengths to make it work
def SetAbilityScoreLabel (index, score, strExtra, mod = 0):
	label = AbilityWindow.GetControl (0x10000003 + index)
	if index == 0 and HasStrExtra == 1 and not Rules5eLoaded and score == 18 - mod and (True if mod == 1 else strExtra > 0):
		# display 2 digits of exceptional strength, with 00 for 100
		label.SetText ("18/%02d" % (strExtra % 100))
	else:
		label.SetText (str(score + mod))

	# reusing logic here since both +, -, rolling and recalling needs it
	if Method5e == 1:
		# point buy: any spend up to the 27 points
		Done = GemRB.GetVar ("Ability -1") >= 0
	else:
		Done = GemRB.GetVar ("Ability -1") == 0
	if Done:
		DoneButton.SetState (IE_GUI_BUTTON_ENABLED)
	else:
		DoneButton.SetState (IE_GUI_BUTTON_DISABLED)

def RollPress():
	global Minimum, Maximum, Add, HasStrExtra
	global AllPoints18

	GemRB.SetVar ("Ability", 0)
	GemRB.SetVar ("Ability -1", 0) # holds the points available to distribute
	SumLabel = AbilityWindow.GetControl (0x10000002)
	SumLabel.SetText ("0")

	if Method5e:
		ResetPress ()
		return

	if SessionRoll ():
		return

	if Rules5eLoaded:
		# the game's roll (the simulation's dice), logged for a pre-generated character's record
		AllPoints18 = 0
		Scores, e, total = GemRB.RollAbilities5e (GUICommon.GetRaceRowName (MyChar), GUICommon.GetClassRowName (MyChar), GUICommon.GetKitIndex (MyChar))
		if not HasStrExtra:
			e = 0
		GemRB.SetVar ("StrExtra", e)
		for i in range(6):
			GemRB.SetVar ("Ability " + str(i), Scores[i])
			SetAbilityScoreLabel (i, Scores[i], e)
		UpdatePointsLabel (total)
		return

	if HasStrExtra:
		if AllPoints18:
			e = 100
		else:
			e = GemRB.Roll (1, 100, 0)
	else:
		e = 0
	GemRB.SetVar ("StrExtra", e)

	dice = 3
	size = 6

	total = 0
	totMax = 108 # ensure the loop will complete
	# roll stats until total points are 75 or above
	while total < 75 and totMax >= 75:
		total = 0
		totMax = 0

		for i in range(6):
			CalcLimits (i)

			totMax += Maximum

			v = 0
			if AllPoints18:
				v = 18
			elif Maximum <= Minimum:
				# this is what the code used to do in this degenerate situation
				v = Maximum
			else:
				# roll until the result falls in the allowed range
				while v < Minimum or v > Maximum:
					v = GemRB.Roll (dice, size, Add)

			GemRB.SetVar ("Ability " + str(i), v)
			total += v
			SetAbilityScoreLabel (i, v, e)

	UpdatePointsLabel (total)

	AllPoints18 = 0
	return

# a session client (fork/VALHALLA.md, "A new game"): its server rolls, from the simulation's
# random numbers, and checks the character against the rolls it made (no 18s cheat)
SessionRollWaiting = None

def SessionRoll():
	global SessionRollWaiting, AllPoints18

	try:
		import ValhallaStart
		if not ValhallaStart.InSessionCharGen ():
			return False
	except ImportError:
		return False
	AllPoints18 = 0
	RaceName = GUICommon.GetRaceRowName (MyChar)
	ClassName = GUICommon.GetClassRowName (MyChar)
	SessionRollWaiting = GemRB.SessionRollAbilities (RaceName, ClassName, GUICommon.GetKitIndex (MyChar))
	DoneButton.SetState (IE_GUI_BUTTON_DISABLED)
	for i in range(6):
		AbilityWindow.GetControl (0x10000003 + i).SetText ("-")
	# ValhallaStart's timer calls SessionRollArrived until the roll is here
	ValhallaStart.StartPolling ()
	return True

def SessionRollArrived():
	global SessionRollWaiting

	if SessionRollWaiting is None or not AbilityWindow:
		return
	Info = GemRB.GetSessionInfo ()
	if Info is None or Info["RollSerial"] <= SessionRollWaiting:
		return
	SessionRollWaiting = None
	e = Info["RollStrExtra"] if HasStrExtra else 0
	GemRB.SetVar ("StrExtra", e)
	for i in range(6):
		GemRB.SetVar ("Ability " + str(i), Info["Roll"][i])
		SetAbilityScoreLabel (i, Info["Roll"][i], e)
	UpdatePointsLabel (Info["RollTotal"])

# point buy and the standard array (rules-spec 1.4)
def PointBuyLeft ():
	Spent = 0
	for i in range(6):
		Spent += PointBuyCosts.get (GemRB.GetVar ("Ability " + str(i)), 99)
	return PointBuyPoints - Spent

def ResetPress ():
	GemRB.SetVar ("StrExtra", 0)
	for i in range(6):
		CalcLimits (i)
		if Method5e == 1:
			v = max (8, Minimum)
		else:
			v = StandardArray[i]
		GemRB.SetVar ("Ability " + str(i), v)
	ShowMethod5e ()

def ShowMethod5e ():
	if Method5e == 1:
		Left = PointBuyLeft ()
		GemRB.SetVar ("Ability -1", Left)
		AbilityWindow.GetControl (0x10000002).SetText (str(Left))
		UpdatePointsLabel ("%d of %d points left" % (Left, PointBuyPoints))
	else:
		GemRB.SetVar ("Ability -1", 0)
		AbilityWindow.GetControl (0x10000002).SetText ("0")
		UpdatePointsLabel ("15, 14, 13, 12, 10, 8")
	for i in range(6):
		SetAbilityScoreLabel (i, GemRB.GetVar ("Ability " + str(i)), 0)

def Step5e (Abidx, Up):
	"""+ or - under point buy (8-15, 27 points) or the standard array (swap with the next value)."""
	Ability = GemRB.GetVar ("Ability " + str(Abidx))
	CalcLimits (Abidx)
	if Method5e == 1:
		New = Ability + (1 if Up else -1)
		if New < max (8, Minimum) or New > min (15, Maximum):
			return
		if Up and PointBuyCosts[New] - PointBuyCosts[Ability] > PointBuyLeft ():
			return
		GemRB.SetVar ("Ability " + str(Abidx), New)
	else:
		Values = sorted (StandardArray)
		if Ability not in Values:
			return
		At = Values.index (Ability) + (1 if Up else -1)
		if At < 0 or At >= len (Values):
			return
		New = Values[At]
		for j in range(6):
			if j != Abidx and GemRB.GetVar ("Ability " + str(j)) == New:
				CalcLimits (j)
				if Ability < Minimum or Ability > Maximum:
					return
				CalcLimits (Abidx)
				if New < Minimum or New > Maximum:
					return
				GemRB.SetVar ("Ability " + str(j), Ability)
				GemRB.SetVar ("Ability " + str(Abidx), New)
				break
	ShowMethod5e ()

def GiveAll18():
	global AllPoints18

	if Rules5eLoaded:
		return # the game rolls (and records) a 5e character's scores
	AllPoints18 = 1
	RollPress()

def OnLoad():
	global AbilityWindow, TextAreaControl, DoneButton
	global HasStrExtra
	global KitIndex, MyChar
	global AllPoints18, Method5e, Rules5eLoaded

	AllPoints18 = 0
	import GameOptions5e
	GameOptions5e.ApplyPending () # if CharGen came before the new game
	Rules5eLoaded = GemRB.GetGameOptions5e () is not None
	Method5e = 0
	if Rules5eLoaded:
		import Rules5e
		Method5e = Rules5e.SwitchValue ("ABILITY_SCORES", 0)
		if Method5e not in (0, 1, 2):
			Method5e = 0

	MyChar = GemRB.GetVar ("Slot")
	ClassName = GUICommon.GetClassRowName (MyChar)
	KitName = GUICommon.GetKitRowName (MyChar)

	#if the class uses the warrior table for saves, then it may have the extra strength
	HasStrExtra = CommonTables.Classes.GetValue (ClassName, "STREXTRA", GTV_INT)

	KitIndex = Abclasrq.GetRowIndex (KitName)
	if KitIndex == None:
		KitIndex = 9999999 # for broken mods / installs; both tables have 0 defaults which work fine

	AbilityWindow = GemRB.LoadWindow (4, "GUICG")
	if GameCheck.IsBG2 ():
		CharGenCommon.PositionCharGenWin (AbilityWindow)

	Button = AbilityWindow.CreateButton (2000, 0, 0, 0, 0)
	Button.OnPress (GiveAll18)
	Button.SetHotKey ("8", GEM_MOD_CTRL, True)

	RerollButton = AbilityWindow.GetControl (2)
	RerollButton.SetText (11982)
	StoreButton = AbilityWindow.GetControl (37)
	StoreButton.SetText (17373)
	RecallButton = AbilityWindow.GetControl (38)
	RecallButton.SetText (17374)
	RecallButton.SetState (IE_GUI_BUTTON_DISABLED)

	BackButton = AbilityWindow.GetControl (36)
	BackButton.SetText (15416)
	BackButton.MakeEscape()
	DoneButton = AbilityWindow.GetControl (0)
	DoneButton.SetText (11973)
	DoneButton.MakeDefault()

	if Method5e:
		RerollButton.SetText ("Reset")
		StoreButton.SetState (IE_GUI_BUTTON_DISABLED)

	RollPress()
	for i in range(6):
		Button = AbilityWindow.GetControl (i + 30)
		Button.OnPress (JustPress)
		if GameCheck.IsBG2 ():
			Button.OnMouseLeave (EmptyPress)
		Button.SetValue (i)
		# delete the labels and use the buttons instead
		if GameCheck.IsBG2 ():
			AbilityWindow.DeleteControl (i + 0x10000009)
			Button.SetText (CommonTables.Ability.GetValue (i, 0, GTV_REF))
			Button.SetFlags (IE_GUI_BUTTON_ALIGN_RIGHT, OP_OR)
			Button.SetState (IE_GUI_BUTTON_LOCKED)

		Button = AbilityWindow.GetControl (i * 2 + 16)
		Button.OnPress (PlusPress)
		Button.SetValue (i)
		Button.SetActionInterval (200)

		Button = AbilityWindow.GetControl (i * 2 + 17)
		Button.OnPress (MinusPress)
		Button.SetValue (i)
		Button.SetActionInterval (200)

	TextAreaControl = AbilityWindow.GetControl (29)
	TextAreaControl.SetText (17247)

	StoreButton.OnPress (StorePress)
	RecallButton.OnPress (RecallPress)
	RerollButton.OnPress (RollPress)
	DoneButton.OnPress (NextPress)
	if GameCheck.IsBG1 ():
		BackButton.OnPress (lambda: CharGenCommon.back(AbilityWindow))
		AbilityWindow.ShowModal (MODAL_SHADOW_GRAY)
	elif GameCheck.IsIWD1 ():
		BackButton.OnPress (AbilityWindow.Close)
		AbilityWindow.ShowModal (MODAL_SHADOW_NONE)
	else:
		BackButton.OnPress (BackPress)
		AbilityWindow.Focus ()
	return

def MinusPress(Button):
	Abidx = Button.Value
	Ability = GemRB.GetVar ("Ability " + str(Abidx))
	CalcLimits (Abidx)
	GemRB.SetToken ("MINIMUM", str(Minimum))
	GemRB.SetToken ("MAXIMUM", str(Maximum))
	TextAreaControl.SetText (CommonTables.Ability.GetValue (Abidx, 1, GTV_REF))
	if Method5e:
		Step5e (Abidx, False)
		return
	if Ability <= Minimum:
		return
	GemRB.SetVar ("Ability " + str(Abidx), Ability - 1)
	PointsLeft = GemRB.GetVar ("Ability -1") + 1
	GemRB.SetVar ("Ability -1", PointsLeft)
	SumLabel = AbilityWindow.GetControl (0x10000002)
	SumLabel.SetText (str(PointsLeft))
	SetAbilityScoreLabel (Abidx, Ability, GemRB.GetVar ("StrExtra"), -1)
	return

def JustPress(Button):
	Abidx = Button.Value
	CalcLimits (Abidx)
	GemRB.SetToken ("MINIMUM", str(Minimum))
	GemRB.SetToken ("MAXIMUM", str(Maximum))
	TextAreaControl.SetText (CommonTables.Ability.GetValue (Abidx, 1, GTV_REF))
	return

def PlusPress(Button):
	Abidx = Button.Value
	Ability = GemRB.GetVar ("Ability " + str(Abidx))
	CalcLimits (Abidx)
	GemRB.SetToken ("MINIMUM", str(Minimum))
	GemRB.SetToken ("MAXIMUM", str(Maximum))
	TextAreaControl.SetText (CommonTables.Ability.GetValue (Abidx, 1, GTV_REF))
	if Method5e:
		Step5e (Abidx, True)
		return
	PointsLeft = GemRB.GetVar ("Ability -1") - 1
	if PointsLeft == -1:
		return
	if Ability >= Maximum:
		return
	GemRB.SetVar ("Ability " + str(Abidx), Ability + 1)
	GemRB.SetVar ("Ability -1", PointsLeft)
	SumLabel = AbilityWindow.GetControl (0x10000002)
	SumLabel.SetText (str(PointsLeft))
	SetAbilityScoreLabel (Abidx, Ability, GemRB.GetVar ("StrExtra"), 1)
	return

def EmptyPress():
	TextAreaControl = AbilityWindow.GetControl (29)
	TextAreaControl.SetText (17247)
	return

def StorePress():
	GemRB.SetVar ("StoredStrExtra", GemRB.GetVar ("StrExtra"))
	for i in range(-1, 6):
		GemRB.SetVar ("Stored " + str(i), GemRB.GetVar ("Ability " + str(i)))
	# enable recall
	AbilityWindow.GetControl (38).SetState (IE_GUI_BUTTON_ENABLED)
	return

def RecallPress():
	e = GemRB.GetVar ("StoredStrExtra")
	GemRB.SetVar ("StrExtra", e)
	Total = 0
	for i in range(-1, 6):
		v = GemRB.GetVar ("Stored " + str(i))
		Total += v
		GemRB.SetVar ("Ability " + str(i), v)
		SetAbilityScoreLabel (i, v, e)

	UpdatePointsLabel (Total)
	return

def BackPress():
	if AbilityWindow:
		AbilityWindow.Close ()
	GemRB.SetNextScript ("CharGen5")
	return

def NextPress():
	if AbilityWindow:
		AbilityWindow.Close ()

	AbilityCount = CommonTables.Ability.GetRowCount ()
	for i in range (AbilityCount):
		StatID = CommonTables.Ability.GetValue (i, 3, GTV_INT)
		StatValue = GemRB.GetVar ("Ability " + str(i))
		GemRB.SetPlayerStat (MyChar, StatID, StatValue)

	GemRB.SetPlayerStat (MyChar, IE_STREXTRA, GemRB.GetVar ("StrExtra"))

	# 5e: the background (rules-spec 1.4a) adds its increases to these scores, then goes on
	GemRB.SetToken ("Background5e", "")
	import Background5e
	if Background5e.Open (MyChar, lambda: GoOn ()):
		return
	GoOn ()

def GoOn():
	if GameCheck.IsBG1 ():
		CharGenCommon.next()
	elif GameCheck.IsIWD1 ():
		import CharGen
		AbilitiesButton = CharGen.CharGenWindow.GetControl (4)
		AbilitiesButton.SetState (IE_GUI_BUTTON_DISABLED)
		SkillsButton = CharGen.CharGenWindow.GetControl (5)
		SkillsButton.SetState (IE_GUI_BUTTON_ENABLED)
		SkillsButton.MakeDefault()

		CharGen.CharGenState = 5
		CharGen.SkillsState = 0
		CharGen.SetCharacterDescription()
	else:
		GemRB.SetNextScript ("CharGen6")
	return
