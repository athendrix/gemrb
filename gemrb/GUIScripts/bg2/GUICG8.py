# SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

#character generation, race (GUICG2)
import GemRB
import CommonTables
import GameCheck
from ie_stats import IE_RACE
from GUIDefines import *

import CharGenCommon

RaceWindow = 0
TextAreaControl = 0
DoneButton = 0
MyChar = 0

def OnLoad():
	global RaceWindow, TextAreaControl, DoneButton, MyChar
	
	RaceWindow = GemRB.LoadWindow(8, "GUICG")
	CharGenCommon.PositionCharGenWin(RaceWindow)

	MyChar = GemRB.GetVar ("Slot")
	RaceCount = CommonTables.Races.GetRowCount()

	# the window has buttons 2-8 for the seven races and Back as 10. The playable races are the first
	# seven rows (the EEs' later rows, VAMPIRE and TIEFLING, are not) and the 5e mod's species of
	# 5erace.2da (the Goliath), which get new buttons sharing the column
	Rows = list (range (min (RaceCount, 7)))
	Species = GemRB.LoadTable ("5erace", True, True) if GameCheck.IsBG2OrEE () else None
	if Species:
		for Row in range (7, RaceCount):
			if Species.GetRowIndex (CommonTables.Races.GetRowName (Row)) is not None:
				Rows.append (Row)
	Buttons = []
	for i in range(2, 9):
		Button = RaceWindow.GetControl(i)
		if not Button:
			break
		Buttons.append (Button)
	if len (Buttons) >= 2 and len (Rows) > len (Buttons):
		First = Buttons[0].GetFrame ()
		Last = Buttons[-1].GetFrame ()
		Gap = max (Last["y"] - Buttons[-2].GetFrame ()["y"] - Last["h"], 2)
		Total = len (Rows)
		# the same column, shared by every race: shorter buttons
		Span = Last["y"] + Last["h"] - First["y"]
		Height = max ((Span - (Total - 1) * Gap) // Total, 16)
		y = First["y"]
		for k in range (Total):
			if k < len (Buttons):
				Button = Buttons[k]
			else:
				Button = RaceWindow.CreateButton (100 + k, Last["x"], y, Last["w"], Height)
				Button.SetSprites ("guichlng", 0, 0, 1, 2, 3)
				Button.SetFlags (IE_GUI_BUTTON_PICTURE, OP_OR)
				Button.SetFlags (IE_GUI_BUTTON_NO_IMAGE, OP_NAND)
				Buttons.append (Button)
			Button.SetFrame ({"x": Last["x"], "y": y, "w": Last["w"], "h": Height})
			y += Height + Gap
	Rows = Rows[:len (Buttons)]
	for Button in Buttons:
		Button.SetFlags(IE_GUI_BUTTON_RADIOBUTTON,OP_OR)

	GemRB.SetVar ("Race", None)
	for i, Row in enumerate (Rows):
		Button = Buttons[i]
		RaceName = CommonTables.Races.GetRowName (Row)
		Button.SetText (CommonTables.Races.GetValue (RaceName, "NAME"))
		Button.SetState(IE_GUI_BUTTON_ENABLED)
		Button.OnPress (RacePress)
		Button.SetVarAssoc("Race", Row)

	BackButton = RaceWindow.GetControl(10)
	BackButton.SetText(15416)
	BackButton.MakeEscape()
	DoneButton = RaceWindow.GetControl(0)
	DoneButton.SetText(11973)
	DoneButton.MakeDefault()
	DoneButton.SetDisabled(True)

	TextAreaControl = RaceWindow.GetControl(12)
	TextAreaControl.SetText(17237)

	DoneButton.OnPress (NextPress)
	BackButton.OnPress (BackPress)
	RaceWindow.Focus()
	return

def RacePress():
	Race = GemRB.GetVar("Race")
	RaceName = CommonTables.Races.GetRowName (Race)
	TextAreaControl.SetText (CommonTables.Races.GetValue (RaceName, "DESCSTR"))
	DoneButton.SetDisabled(False)
	return

def BackPress():
	if RaceWindow:
		RaceWindow.Close ()
	GemRB.SetNextScript("CharGen2")
	GemRB.SetVar("Race",0)  #scrapping the race value
	return

def NextPress():
	if RaceWindow:
		RaceWindow.Close ()

	Race = GemRB.GetVar ("Race")
	RaceName = CommonTables.Races.GetRowName (Race)
	GemRB.SetPlayerStat (MyChar, IE_RACE, CommonTables.Races.GetValue (RaceName, "ID"))

	GemRB.SetNextScript("CharGen3") #class
	return
