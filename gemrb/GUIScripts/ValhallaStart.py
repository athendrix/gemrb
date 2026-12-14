# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# ValhallaStart.py - a Valhalla session client's start screen (fork/VALHALLA.md, "A new game")
#
# A session without a save to join starts here instead of the game's Start.py. The server says
# what the session does in its Session events (GemRB.GetSessionInfo):
#   lobby (1)      - the host continues the newest save, loads another one, or starts a new
#                    Shadows of Amn or Throne of Bhaal game; the other seats wait for the host
#   chargen (2)    - every seat creates its character with the game's own character generation
#                    (CharGen.py on a scratch game of this client; CharGenEnd.py sends it to the
#                    server, which checks it and makes it); the host starts the game once its
#                    protagonist exists, the others may finish later
#   playing (0)    - the game runs: a seat without a party member creates one (it joins next to
#                    the protagonist while there is room) or joins to play what the host gives it
# The server's game (a Join on the save channel) waits while this screen or character creation
# is up (GemRB.SessionHold); releasing it loads the game through ValhallaJoin.py.

import GemRB
from GUIDefines import *

StartWindow = None
StatusLabel = None
LoadIndex = 0
LastSerial = -1
Requested = False

PollInterval = 250

def Token (Name):
	return GemRB.GetToken (Name) or ""

def HasTOB ():
	from ie_restype import RES_WMP
	return GemRB.HasResource ("worldm25", RES_WMP)

def OnLoad ():
	global StartWindow, StatusLabel, Requested

	GemRB.SessionHold (1)
	Requested = False
	StartWindow = GemRB.LoadWindow (0, "START")
	StartWindow.AddAlias ("VALHALLASTART")
	Frame = StartWindow.GetFrame ()
	StatusLabel = StartWindow.CreateLabel (0x0fff0001, 0, Frame["h"] - 90, Frame["w"], 40, "REALMS", "", IE_FONT_ALIGN_CENTER | IE_FONT_ALIGN_MIDDLE)
	for i in range (6):
		Button = StartWindow.GetControl (i)
		if Button:
			Button.SetText ("")
			Button.SetState (IE_GUI_BUTTON_DISABLED)
	Title = StartWindow.GetControl (6)
	Logo = StartWindow.GetControl (7)
	if Logo and Title:
		Title.SetSprites ("title", 0, 0, 0, 0, 0)
		Logo.SetSprites ("biglogo", 0, 0, 0, 0, 0)
	StartWindow.Focus ()
	Refresh ()
	StartPolling ()

# one timer for the session's screens, for good (a timer cannot set another from its callback):
# it calls whichever of them waits for the server, as loaded now
def StartPolling ():
	if GemRB.GetVar ("ValhallaPolling"):
		return
	GemRB.SetVar ("ValhallaPolling", 1)
	GemRB.SetTimer (Poll, PollInterval, -1)

def Poll ():
	import sys
	Start = sys.modules.get ("ValhallaStart")
	if Start and Start.StartWindow:
		try:
			Start.Refresh ()
		except Exception:
			# the window went with the screen (the game loaded)
			Start.StartWindow = None
	Abilities = sys.modules.get ("GUICG4")
	if Abilities and getattr (Abilities, "SessionRollWaiting", None) is not None:
		Abilities.SessionRollArrived ()

def SetButton (Index, Text, Callback):
	Button = StartWindow.GetControl (Index)
	if not Button:
		return
	Button.SetText (Text)
	if Callback:
		Button.SetState (IE_GUI_BUTTON_ENABLED)
		Button.OnPress (Callback)
	else:
		Button.SetState (IE_GUI_BUTTON_DISABLED)
		Button.OnPress (lambda: None)

def ClearButtons ():
	for i in range (6):
		SetButton (i, "", None)

def SetStatus (Text, Info = None):
	if Info and Info["Rejection"]:
		Text = Text + "\n(" + Info["Rejection"] + ")"
	StatusLabel.SetText (Text)

def Refresh ():
	global LastSerial

	Info = GemRB.GetSessionInfo ()
	if Info is None:
		ClearButtons ()
		SetStatus ("Waiting for the session's server...")
		return
	Phase = Info["Phase"]
	ClearButtons ()
	SetButton (3, 13731 if GemRB.GameType == "bg2ee" else 15417, Quit)
	if Phase == 1:
		Lobby (Info)
	elif Phase == 2:
		CharacterCreation (Info)
	else:
		Playing (Info)
	LastSerial = Info["Serial"]

def Lobby (Info):
	global LoadIndex
	Saves = Info["Saves"]
	if not Info["Host"]:
		SetStatus ("Waiting for the host to choose a game", Info)
		return
	if Requested:
		SetStatus ("Waiting for the server...", Info)
		return
	if Saves:
		SetButton (0, "Continue", lambda: Continue (Saves[0]))
		LoadIndex = LoadIndex % len (Saves)
		SetButton (1, "Load: " + Saves[LoadIndex], lambda: Continue (Saves[LoadIndex]))
		if len (Saves) > 1:
			SetButton (4, "Next save", NextSave)
	SetButton (2, "New Shadows of Amn game", lambda: NewGame (0))
	if HasTOB ():
		SetButton (5, "New Throne of Bhaal game", lambda: NewGame (1))
	SetStatus ("You are the host: continue a save or start a new game", Info)

def NextSave ():
	global LoadIndex
	LoadIndex = LoadIndex + 1
	Refresh ()

def Continue (Folder):
	global Requested
	Requested = True
	GemRB.SessionContinue (Folder)
	# the save comes back on the save channel: this screen lets it load
	GemRB.SessionHold (0)
	Refresh ()

def NewGame (ToB):
	global Requested
	Requested = True
	GemRB.SessionNewGame (ToB)
	Refresh ()

def PartyText (Info):
	return "Party: %d of %d" % (Info["PartySize"], Info["PartyMax"])

def CharacterCreation (Info):
	global Requested
	Requested = False
	Mine = Info["HasCharacter"]
	Pending = Info["Pending"] & (1 << Info["Seat"]) if 0 <= Info["Seat"] < 16 else 0
	Room = Info["PartySize"] + bin (Info["Pending"]).count ("1") < Info["PartyMax"]
	if Info["Host"]:
		if Room:
			SetButton (0, "Create a character", CreateCharacter)
		if Info["PartySize"] > 0:
			SetButton (1, "Start the game", StartGame)
			SetStatus (PartyText (Info) + ": start the game when you are ready", Info)
		else:
			SetStatus ("Create your character, the protagonist", Info)
		return
	if not Mine and Room:
		SetButton (0, "Create a character", CreateCharacter)
		SetStatus (PartyText (Info) + ": create your character", Info)
	elif Pending:
		SetStatus ("Your character joins once the host has made the protagonist", Info)
	elif Mine:
		SetStatus (PartyText (Info) + ": waiting for the host to start the game", Info)
	else:
		SetStatus ("The party is full: waiting for the host to start the game", Info)

def StartGame ():
	GemRB.SessionStartGame ()
	GemRB.SessionHold (0)

def Playing (Info):
	Mine = Info["HasCharacter"]
	Room = Info["PartySize"] < Info["PartyMax"]
	if Mine or not Room:
		# nothing to do here: play
		Join ()
		return
	SetButton (0, "Create a character", CreateCharacter)
	SetButton (1, "Join the game", Join)
	SetStatus (PartyText (Info) + ": create a character, or join and play who the host gives you", Info)

def Join ():
	global StartWindow
	if StartWindow:
		StartWindow.Close ()
		StartWindow = None
	SetStatusNone ()
	# the server's game loads now, or as soon as it arrives (ValhallaJoin.py)
	GemRB.SessionHold (0)

def SetStatusNone ():
	global StatusLabel
	StatusLabel = None

def CreateCharacter ():
	global StartWindow
	Info = GemRB.GetSessionInfo ()
	if Info is None:
		return
	# Start.py and Start2.NewSingle for the session's campaign, on a scratch game of this client
	if HasTOB ():
		if Info["Campaign"] == 2:
			GemRB.SetMasterScript ("BALDUR25", "WORLDM25")
			GemRB.SetVar ("oldgame", 0)
			GemRB.SetVar ("PlayMode", 2)
		else:
			GemRB.SetMasterScript ("BALDUR", "WORLDMAP")
			GemRB.SetVar ("oldgame", 1)
			GemRB.SetVar ("PlayMode", 0)
	GemRB.SetToken ("SaveDir", "save")
	GemRB.SetVar ("Slot", 1)
	GemRB.SetVar ("ValhallaCharGen", 1)
	if StartWindow:
		StartWindow.Close ()
		StartWindow = None
	SetStatusNone ()
	GemRB.LoadGame (None)
	GemRB.SetNextScript ("CharGen")

def Quit ():
	GemRB.Quit ()

# CharGenEnd.py in a session: the character goes to the server; back to this screen
def SubmitCharacter (Slot, ClassName):
	try:
		GemRB.SessionSubmitCharacter (Slot, ClassName)
	except RuntimeError as e:
		GemRB.Log (LOG_ERROR, "ValhallaStart", "the character could not be sent: %s" % e)
	BackFromCharGen ()

def BackFromCharGen ():
	GemRB.SetVar ("ValhallaCharGen", 0)
	GemRB.SetVar ("ImportedChar", 0)
	GemRB.SetToken ("ValhallaImport", "")
	# the scratch game goes; this screen comes back
	GemRB.QuitGame ()
	GemRB.SetNextScript ("ValhallaStart")

def InSessionCharGen ():
	return GemRB.GetSessionInfo () is not None and GemRB.GetVar ("ValhallaCharGen") == 1
