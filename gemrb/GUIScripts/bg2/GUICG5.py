# SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

#character generation, name (GUICG5)
import GemRB
from GUIDefines import *
from ie_stats import IE_SEX

NameWindow = 0
NameField = 0
DoneButton = 0

def OnLoad():
	global NameWindow, NameField, DoneButton
	
	NameWindow = GemRB.LoadWindow(5, "GUICG")

	BackButton = NameWindow.GetControl(3)
	BackButton.SetText(15416)
	BackButton.OnPress (NameWindow.Close)

	DoneButton = NameWindow.GetControl(0)
	DoneButton.SetText(11973)
	DoneButton.MakeDefault()
	DoneButton.SetDisabled(True)

	NameField = NameWindow.GetControl(2)
	NameField.SetText (GemRB.GetToken ("CHARNAME"))
	EditChange ()

	DoneButton.OnPress (NextPress)
	NameField.OnChange (EditChange)

	# a name for players without a keyboard handy (a pad, a touch screen) or ideas: the frame
	# under Done is free in every bg2 GUICG.CHU
	Back = BackButton.GetFrame ()
	Done = DoneButton.GetFrame ()
	Step = Done["y"] - Back["y"]
	RandomButton = NameWindow.CreateButton (99, Done["x"] + Done["w"] // 8, Done["y"] + Step + Step // 6, Done["w"] * 3 // 4, Done["h"])
	RandomButton.SetText ("Random name")
	RandomButton.SetFlags (IE_GUI_BUTTON_CAPS, OP_OR)
	RandomButton.OnPress (RandomPress)

	NameWindow.ShowModal (MODAL_SHADOW_GRAY)
	NameField.Focus()
	return

# names that suit the Sword Coast, for RandomPress
MaleNames = ("Aldric", "Bran", "Corwin", "Darian", "Edric", "Faren", "Garrick", "Halvar", "Ivor", "Jarek",
	"Kael", "Lorcan", "Merrik", "Nolan", "Orin", "Perrin", "Quentin", "Roderic", "Soren", "Torvald",
	"Ulric", "Varis", "Wendel", "Yorick", "Zander")
FemaleNames = ("Alira", "Brienne", "Cerys", "Delia", "Elowen", "Fiora", "Gwyn", "Helsa", "Isolde", "Jessa",
	"Kerra", "Liane", "Maren", "Neve", "Oriel", "Perla", "Rhosyn", "Selene", "Tamsin", "Una",
	"Vela", "Wren", "Ysolde", "Zara", "Ilse")

def RandomName (Sex):
	import random
	Names = FemaleNames if Sex == 2 else MaleNames
	Current = NameField.QueryText () if NameField else ""
	Choices = [Name for Name in Names if Name != Current]
	return random.choice (Choices)

def RandomPress ():
	Slot = GemRB.GetVar ("Slot") or 1
	try:
		Sex = GemRB.GetPlayerStat (Slot, IE_SEX)
	except Exception:
		Sex = 1
	NameField.SetText (RandomName (Sex))
	EditChange ()
	NameField.Focus ()

def NextPress():
	Name = NameField.QueryText()
	#check length?
	#seems like a good idea to store it here for the time being
	GemRB.SetToken("CHARNAME",Name) 
	if NameWindow:
		NameWindow.Close ()
	GemRB.SetNextScript("CharGen9")
	return

def EditChange():
	Name = NameField.QueryText()
	if len(Name)==0:
		DoneButton.SetDisabled(True)
	else:
		DoneButton.SetDisabled(False)
	return
