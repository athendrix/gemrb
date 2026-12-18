# SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

#character generation, import (GUICG24)
import GemRB
import CharGenCommon

#import from a character sheet
ImportWindow = 0
TextAreaControl = 0
OwnFile = "Your own file (.chr)..."

def OnLoad():
	global ImportWindow, TextAreaControl

	ImportWindow = GemRB.LoadWindow(20, "GUICG")
	CharGenCommon.PositionCharGenWin(ImportWindow)

	TextAreaControl = ImportWindow.GetControl(4)
	TextAreaControl.SetText(10963)

	TextAreaControl = ImportWindow.GetControl(2)
	import ValhallaStart
	if ValhallaStart.InSessionCharGen ():
		# a session: a file of the player's own (Valhalla's file prompt), sent to the server with
		# the character, or one of the game's characters folder, which the server reads too
		TextAreaControl.SetOptions ([OwnFile] + list (GemRB.SessionCharacterFiles ()))
	else:
		TextAreaControl.ListResources(CHR_EXPORTS)
 
	DoneButton = ImportWindow.GetControl(0)
	DoneButton.SetText(2610)
	DoneButton.SetDisabled(True)
	DoneButton.MakeDefault()

	CancelButton = ImportWindow.GetControl(1)
	CancelButton.SetText(15416)
	CancelButton.MakeEscape()

	DoneButton.OnPress (DonePress)
	CancelButton.OnPress (CancelPress)
	TextAreaControl.OnSelect (SelectPress)
	ImportWindow.Focus()
	return

def SelectPress():
	global Conversion, ConversionWaiting
	Conversion = None
	ConversionWaiting = None
	DoneButton = ImportWindow.GetControl(0)
	DoneButton.SetText (2610)
	DoneButton.SetDisabled(False)
	return

# ValhallaStart's timer: the server's answer to SessionConvertImport
def ConversionArrived ():
	global ConversionWaiting, Conversion

	if ConversionWaiting is None or not ImportWindow or not Conversion:
		return
	Info = GemRB.GetSessionInfo ()
	if Info is None or Info["ConversionSerial"] <= ConversionWaiting:
		return
	ConversionWaiting = None
	Text = ImportWindow.GetControl (4)
	Done = ImportWindow.GetControl (0)
	if Info["ConversionKind"] == 1: # a pre-generated character of this game: as it is
		FileName, Slot = Conversion
		Conversion = None
		SessionImport (FileName, Slot, -1)
		return
	if Info["ConversionKind"] != 0 or Info["ConversionFile"].lower () != Conversion[0].lower ():
		Conversion = None
		Text.SetText ("The host cannot take this character: " + Info["ConversionText"])
		Done.SetDisabled (True)
		return
	# the preview: accept (Done) or cancel
	Text.SetText (Info["ConversionText"] + "\nAccept to make this character, or Cancel.")
	Done.SetText ("Accept")
	Done.SetDisabled (False)

def DonePress():
	FileName = TextAreaControl.QueryText()
	Slot = GemRB.GetVar("Slot")
	import ValhallaStart
	if ValhallaStart.InSessionCharGen ():
		if Conversion and ConversionWaiting is None:
			# the preview was on show: accepted
			SessionImport (Conversion[0], Conversion[1], 1)
			return
		if FileName == OwnFile:
			PickOwnFile (Slot)
			return
		SessionImport (FileName, Slot)
		return
	# a 5e game (fork/5e/README.md "Pre-generated characters"): a pre-generated character whose record
	# matches the game's ability score method and rules
	Why = GemRB.CheckImport5e (FileName)
	if Why:
		ImportWindow.GetControl (4).SetText (Why)
		return
	GemRB.CreatePlayer(FileName, Slot| 0x8000, 1, 11) # 11 = force bg2
	GemRB.SetToken ("CHARNAME", GemRB.GetPlayerName (Slot))
	if ImportWindow:
		ImportWindow.Close ()
	# the medium portrait isn't available, so we copy the original hack
	SmallPortrait = GemRB.GetPlayerPortrait (Slot, 1)["ResRef"]
	MediumPortrait = SmallPortrait[0:-1] + "M"
	GemRB.SetToken ("SmallPortrait", SmallPortrait)
	GemRB.SetToken ("LargePortrait", MediumPortrait)
	GemRB.SetNextScript("CharGen7")
	GemRB.SetVar ("ImportedChar", 1)
	return
	
def CancelPress():
	global Conversion, ConversionWaiting
	if Conversion:
		# back from the preview to the list
		Conversion = None
		ConversionWaiting = None
		ImportWindow.GetControl (0).SetText (2610)
		ImportWindow.GetControl (4).SetText (10963)
		return
	if ImportWindow:
		ImportWindow.Close ()
	GemRB.SetNextScript("CharGen")
	return 

# a session (fork/VALHALLA.md, "A new game"): the file gives the sex, race, class, kit, alignment
# and abilities of a new character at the campaign's start (its experience, items and gold stay
# behind); the player then chooses its skills, proficiencies and spells as for a new character,
# and the server checks the result against its own copy of the file
#
# a 5e game converts a character made elsewhere (docs/import-conversion.md in the mod): the server
# makes it (SessionConvertImport) and this window shows what changed; the player accepts or cancels
ConversionWaiting = None # the ConversionSerial the answer will exceed
Conversion = None # (FileName, Slot) of a preview on show

def SessionImport (FileName, Slot, Converted = 0):
	global ConversionWaiting, Conversion

	if not Converted and GemRB.LoadTable ("5erules", True, True):
		Text = ImportWindow.GetControl (4)
		try:
			ConversionWaiting = GemRB.SessionConvertImport (FileName)
		except RuntimeError as e:
			Text.SetText (str (e))
			return
		Conversion = (FileName, Slot)
		Text.SetText ("Checking the character with the host...")
		ImportWindow.GetControl (0).SetDisabled (True)
		import ValhallaStart
		ValhallaStart.StartPolling ()
		return
	Info = GemRB.GetSessionInfo ()
	ToB = 1 if Info and Info["Campaign"] == 2 else 0
	try:
		Found = GemRB.SessionImportCharacter (Slot, FileName, ToB, 1 if Converted > 0 else 0)
	except RuntimeError as e:
		ImportWindow.GetControl (4).SetText (str (e))
		return
	GemRB.SetToken ("ValhallaImport", FileName)
	GemRB.SetToken ("CHARNAME", Found["Name"])
	GemRB.SetToken ("SmallPortrait", Found["SmallPortrait"])
	GemRB.SetToken ("LargePortrait", Found["LargePortrait"])
	GemRB.SetVar ("ImportedChar", 1)
	GemRB.SetVar ("ImportPortraitChosen", 0) # CharGenCommon.NextPress: no portrait yet, choose one
	if ImportWindow:
		ImportWindow.Close ()
	# where chargen goes after the abilities (GUICG4.NextPress)
	GemRB.SetNextScript ("CharGen6")

# Valhalla asks the player for a character file of their own; the import goes on with its name
def PickOwnFile (Slot):
	import ValhallaStart
	Text = ImportWindow.GetControl (4)
	def Picked (Answer):
		if not ImportWindow:
			return
		if Answer["State"] == "picked":
			SessionImport (Answer["Character"], Slot)
		elif Answer["State"] == "failed":
			Text.SetText (ValhallaStart.PickNote (Answer, "The file"))
		else:
			Text.SetText (10963)
	if ValhallaStart.PickFile ("character", Picked):
		Text.SetText (ValhallaStart.PickingText ("your character file (.chr)"))
	else:
		Text.SetText ("This game cannot open files of your own. The host can add characters to the game's characters folder.")

