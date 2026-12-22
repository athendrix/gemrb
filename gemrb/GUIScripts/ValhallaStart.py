# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# ValhallaStart.py - a Valhalla session client's start screen (fork/VALHALLA.md, "A new game")
#
# A session without a save to join starts here instead of the game's Start.py. The server says
# what the session does in its Session events (GemRB.GetSessionInfo):
#   lobby (1)      - the host continues the newest save, loads another one, or starts a new
#                    game of one of the install's campaigns (Shadows of Amn, Throne of Bhaal; on
#                    EET also Baldur's Gate and Siege of Dragonspear; BG:EE: Baldur's Gate and,
#                    with the DLC merged, Siege of Dragonspear); the other seats wait for the host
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
from ie_restype import RES_2DA

StartWindow = None
StatusLabel = None
LoadIndex = 0
LastSerial = -1
Requested = False
Starting = None # the rejections seen when the host pressed Start the game
Choosing = False # the host's lobby shows the campaigns (more than two: a page of their own)

# the session's campaigns: GemRB.SessionNewGame's number, the Session event's (Info["Campaign"]),
# campaign.2da's row and the title
SoA, ToB, BG1, SoD = 0, 1, 2, 3
CampaignRows = { SoA: "SOA", ToB: "TOB", BG1: "BG1", SoD: "SOD" }
CampaignTitles = { SoA: "Shadows of Amn", ToB: "Throne of Bhaal", BG1: "Baldur's Gate", SoD: "Siege of Dragonspear" }

PollInterval = 250

def Token (Name):
	return GemRB.GetToken (Name) or ""

def HasTOB ():
	from ie_restype import RES_WMP
	return GemRB.HasResource ("worldm25", RES_WMP)

def CampaignRowNames ():
	return [str (Name).upper () for Name in GemRB.GetCampaigns ()]

def Campaigns ():
	"""The new games this install offers, in story order (the server checks them again)."""
	Rows = CampaignRowNames ()
	if GemRB.GameType in ("bgee", "bg1"):
		# Baldur's Gate itself; Siege of Dragonspear once its DLC is merged
		return [BG1] + ([SoD] if "SOD" in Rows else [])
	Found = []
	if "BG1" in Rows:
		Found.append (BG1)
	if "SOD" in Rows:
		Found.append (SoD)
	Found.append (SoA)
	if HasTOB ():
		Found.append (ToB)
	return Found

def OnLoad ():
	global StartWindow, StatusLabel, Requested, Starting

	if GemRB.GameType == "demo":
		# GemRB's demo has one game, which its server starts at once, and none of this screen's
		# buttons in its START window: its own start screen, whose New demo makes the same game here
		GemRB.SessionHold (0)
		GemRB.SetNextScript ("Start")
		return
	GemRB.SessionHold (1)
	Requested = False
	Starting = None
	StartWindow = GemRB.LoadWindow (0, "START")
	StartWindow.AddAlias ("VALHALLASTART")
	Frame = StartWindow.GetFrame ()
	# what to do next, under the buttons: the screen's one instruction (fork/VALHALLA.md, "A new game")
	StatusLabel = StartWindow.CreateLabel (0x0fff0001, 40, Frame["h"] - 120, Frame["w"] - 80, 70, "REALMS", "", IE_FONT_ALIGN_CENTER | IE_FONT_ALIGN_MIDDLE)
	ClearButtons ()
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
		if GemRB.GetView ("VALHALLASTART") is None:
			# the window went with the screen (the game loaded): its controls are gone, and
			# touching them would log a GUIScript error before the exception below
			Start.StartWindow = None
			Start.StatusLabel = None
		else:
			try:
				Start.Refresh ()
			except Exception:
				Start.StartWindow = None
	PollPick ()
	Abilities = sys.modules.get ("GUICG4")
	if Abilities and getattr (Abilities, "SessionRollWaiting", None) is not None:
		Abilities.SessionRollArrived ()
	Import = sys.modules.get ("ImportFile")
	if Import and getattr (Import, "ConversionWaiting", None) is not None:
		Import.ConversionArrived ()
	try:
		LevelUpHint ()
	except Exception as e:
		global HintError
		if str (e) != HintError: # no game GUI yet; anything else is logged once
			HintError = str (e)
			GemRB.Log (LOG_DEBUG, "ValhallaStart", "level-up hint: %r" % e)

# a session's characters start at level 1 with the campaign's experience: say how to level up in
# the game's message window, for each character that can, again every half minute until it has
# (the window is small and combat messages scroll it)
LevelUpHinted = {}
HintError = None
HintEvery = 120 # polls

def LevelUpHint ():
	Seats = GemRB.GetSessionSeats ()
	if Seats is None or not GemRB.GetPartySize ():
		return
	Messages = GemRB.GetView ("MsgSys", 0)
	if not Messages:
		return
	import LUCommon
	for Slot in range (1, GemRB.GetPartySize () + 1):
		Name = GemRB.GetPlayerName (Slot, 0)
		# only this seat's characters: another seat's player levels theirs up
		if GemRB.GetPlayerSeat (Slot) != Seats["Seat"] or not LUCommon.CanLevelUp (Slot):
			LevelUpHinted.pop (Name, None)
			continue
		Polls = LevelUpHinted.get (Name, 0)
		LevelUpHinted[Name] = Polls + 1
		if Polls % HintEvery:
			continue
		Messages.Append ("[color=ffff00]%s can level up: open the character record and press LEVEL UP, once for each new level.[/color]\n" % Name)

def SetButton (Index, Text, Callback):
	Button = StartWindow.GetControl (Index)
	if not Button:
		return
	# a slot without a choice is hidden, not shown as a dead button
	Button.SetVisible (bool (Text))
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
	if Info and Info["UploadLeft"]:
		# a portrait or voice set only this machine has goes to the server first (SessionOfferPortrait)
		Done = 100 - 100 * Info["UploadLeft"] // max (1, Info["UploadTotal"])
		Text = "Sending your character's portrait and voice set to the server: %d%%.\nYour character is made when they have arrived." % Done
	if Token ("ValhallaSubmitError"):
		Text = Text + "\n(Your character could not be sent: " + Token ("ValhallaSubmitError") + ")"
	elif Info and Info["Rejection"]:
		Text = Text + "\n(The server said: " + Info["Rejection"] + ")"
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
	global LoadIndex, Choosing
	Saves = Info["Saves"]
	if not Info["Host"]:
		SetStatus ("Waiting for the host to choose a game...\nYou create your character as soon as the host starts a new one.", Info)
		PregenerateButton ((0,))
		return
	if Requested:
		SetStatus ("Waiting for the server...", Info)
		return
	Offered = Campaigns ()
	Names = " or ".join (CampaignTitles[C].upper () for C in Offered)
	if len (Offered) > 2 and Choosing:
		# a page of the campaigns (an EET install has four)
		for Index, C in zip ((0, 1, 2, 4), Offered):
			SetButton (Index, CampaignTitles[C], NewGamePress (C))
		SetButton (5, "Back", StopChoosing)
		SetStatus ("You are the host. Next: press %s for a new game.\nEveryone creates their own character, then you start the game." % Names, Info)
		return
	Choosing = False
	if len (Offered) > 2:
		SetButton (0, "New game", ChooseCampaign)
		Names = "NEW GAME"
	else:
		for Index, C in enumerate (Offered):
			SetButton (Index, CampaignTitles[C], NewGamePress (C))
	if Saves:
		SetButton (2, "Continue: " + Saves[0], lambda: Continue (Saves[0]))
		if len (Saves) > 1:
			LoadIndex = max (1, LoadIndex % len (Saves))
			SetButton (4, "Load: " + Saves[LoadIndex], lambda: Continue (Saves[LoadIndex]))
			if len (Saves) > 2:
				SetButton (5, "Next save", NextSave)
		SetStatus ("You are the host. Next: press %s for a new game, or continue the saved one.\nIn a new game everyone creates their own character." % Names, Info)
	else:
		SetStatus ("You are the host. Next: press %s to start a new game.\nEveryone creates their own character, then you start the game." % Names, Info)
	PregenerateButton ((1, 5, 4) if len (Offered) <= 2 else (1, 2, 4, 5))

# Pre-generate character (fork/5e/README.md "Pre-generated characters"): a level 1 character made
# on this machine alone, under 5e options chosen for it (never the session's), saved with the
# record of how it was made; it is one of this player's own files from then on, which an import
# in the session's character creation sends to the server, which checks it
def PregenerateButton (Slots):
	if not GemRB.HasResource ("5eback", RES_2DA):
		return
	for Index in Slots:
		Button = StartWindow.GetControl (Index)
		if Button and not Button.IsVisible ():
			SetButton (Index, "Pre-generate character", Pregenerate)
			return

def Pregenerate ():
	global StartWindow
	import GameOptions5e
	if StartWindow:
		StartWindow.Close ()
		StartWindow = None
	SetStatusNone ()
	def Begin (values):
		GemRB.SetVar ("Pregenerate5e", 1)
		GemRB.SetVar ("ValhallaPregen", 1)
		GameOptions5e.SetPending (values)
		GemRB.SetVar ("PlayMode", None) # CharGenEnd: export instead of play
		GemRB.SetVar ("ValhallaCharGen", 0)
		GemRB.SetVar ("Slot", 1)
		GemRB.LoadGame (None)
		GemRB.SetNextScript ("CharGen")
	def Back ():
		GemRB.SetNextScript ("ValhallaStart")
	GameOptions5e.Open (Begin, Back)

def BackFromPregenerate ():
	GemRB.SetVar ("Pregenerate5e", 0)
	GemRB.SetVar ("ValhallaPregen", 0)
	GemRB.SetToken ("Background5e", "")
	GemRB.QuitGame ()
	GemRB.SetNextScript ("ValhallaStart")

def NewGamePress (Campaign):
	# a closure without default arguments: GemRB passes a callback as many arguments as it takes
	return lambda: NewGame (Campaign)

def ChooseCampaign ():
	global Choosing
	Choosing = True
	Refresh ()

def StopChoosing ():
	global Choosing
	Choosing = False
	Refresh ()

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

def NewGame (Campaign):
	global Choosing
	Choosing = False
	# a 5e game: the host chooses its options first (GameOptions5e.py), sent with the command
	import GameOptions5e
	if GameOptions5e.Available ():
		GameOptions5e.Open (lambda values: StartNewGame (Campaign, GameOptions5e.Encode (values)))
		return
	StartNewGame (Campaign, "")

def StartNewGame (Campaign, Options):
	global Requested
	Requested = True
	if Options:
		GemRB.SessionNewGame (Campaign, Options)
	else:
		GemRB.SessionNewGame (Campaign)
	Refresh ()

def PartyText (Info):
	Text = "Party: %d of %d" % (Info["PartySize"], Info["PartyMax"])
	Converted = bin (Info.get ("Converted", 0)).count ("1")
	if Converted:
		# characters made elsewhere, converted to this game's rules (docs/import-conversion.md)
		Text += " (%d converted from elsewhere)" % Converted
	return Text

def Waiting (Info):
	"""How many characters of other seats wait for the protagonist (they join with it)."""
	return bin (Info["Pending"] & ~(1 << Info["Seat"])).count ("1") if 0 <= Info["Seat"] < 16 else bin (Info["Pending"]).count ("1")

def CharacterCreation (Info):
	global Requested, Starting
	Requested = False
	Mine = Info["HasCharacter"]
	Pending = Info["Pending"] & (1 << Info["Seat"]) if 0 <= Info["Seat"] < 16 else 0
	Room = Info["PartySize"] + bin (Info["Pending"]).count ("1") < Info["PartyMax"]
	if Info["Host"]:
		if Starting is not None and Info["Rejections"] == Starting:
			SetStatus ("Starting the game...", Info)
			return
		Starting = None
		if Info["PartySize"] > 0:
			# the next step first: the party can grow after the start too
			SetButton (0, "Start the game", StartGame)
			if Room:
				SetButton (1, "Create another character", CreateCharacter)
			Text = "%s. Your character is ready.\nNext: press START THE GAME. Other players can create their characters now or after the start." % PartyText (Info)
			if Waiting (Info):
				Text = "%s. Your character is ready.\nNext: press START THE GAME (other players' characters join with it)." % PartyText (Info)
			SetStatus (Text, Info)
		else:
			SetButton (0, "Create your character", CreateCharacter)
			SetStatus ("A new game: you are the host.\nNext: press CREATE YOUR CHARACTER. It leads the party (the protagonist); then you start the game.", Info)
		return
	if not Mine and Room:
		SetButton (0, "Create your character", CreateCharacter)
		SetStatus ("%s. The host has started a new game.\nNext: press CREATE YOUR CHARACTER." % PartyText (Info), Info)
	elif Pending:
		SetStatus ("Your character is made. It joins the party with the host's character.\nWaiting for the host...", Info)
	elif Mine:
		SetStatus ("%s. Your character is in the party.\nWaiting for the host to start the game..." % PartyText (Info), Info)
	else:
		SetStatus ("The party is full (%d of %d).\nWaiting for the host to start the game; the host can give you a party member then." % (Info["PartySize"], Info["PartyMax"]), Info)

def StartGame ():
	global Starting
	Info = GemRB.GetSessionInfo ()
	# the press is undone if the server refuses it (a CommandRejected counts)
	Starting = Info["Rejections"] if Info else 0
	GemRB.SessionStartGame ()
	GemRB.SessionHold (0)
	Refresh ()

def Playing (Info):
	Mine = Info["HasCharacter"]
	Room = Info["PartySize"] < Info["PartyMax"]
	if Mine or not Room:
		# nothing to do here: play
		Join ()
		return
	SetButton (0, "Create your character", CreateCharacter)
	SetButton (1, "Join the game", Join)
	SetStatus ("%s. The game has started.\nNext: CREATE YOUR CHARACTER to join with it, or JOIN THE GAME to play a party member the host gives you." % PartyText (Info), Info)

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
	# the campaign's own tables for character creation (EET's BG1: BGCLATXT, BGRACTXT...): the
	# Session event's campaign (1 SoA, 2 ToB, 3 Baldur's Gate, 4 Siege of Dragonspear)
	Row = CampaignRows.get (Info["Campaign"] - 1, "")
	if Row in CampaignRowNames ():
		GemRB.SelectCampaign (Row)
	elif CampaignRowNames ():
		GemRB.SelectCampaign ("")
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
	GemRB.SetToken ("ValhallaSubmitError", "")
	try:
		GemRB.SessionSubmitCharacter (Slot, ClassName)
	except RuntimeError as e:
		GemRB.SetToken ("ValhallaSubmitError", str (e))
		GemRB.Log (LOG_ERROR, "ValhallaStart", "the character could not be sent: %s" % e)
	BackFromCharGen ()

def BackFromCharGen ():
	GemRB.SetVar ("ValhallaCharGen", 0)
	GemRB.SetVar ("ImportedChar", 0)
	GemRB.SetToken ("ValhallaImport", "")
	GemRB.SetToken ("ValhallaConverted", "")
	# the scratch game goes; this screen comes back
	GemRB.QuitGame ()
	GemRB.SetNextScript ("ValhallaStart")

def InSessionCharGen ():
	return GemRB.GetSessionInfo () is not None and GemRB.GetVar ("ValhallaCharGen") == 1

# a file of the player's own (Valhalla asks them for it with its file prompt): a character exported
# from another game, a picture for the portraits, a voice set as a .zip. The answer comes to
# Callback (GemRB.SessionPickedFile's dict) from the poll; False where the host has no such files
# (then the game's own characters, portraits and voice sets are all there is)
PickCallback = None

def PickFile (Kind, Callback):
	global PickCallback
	if not GemRB.SessionRequestFile (Kind):
		return False
	PickCallback = Callback
	return True

def PollPick ():
	global PickCallback
	if not PickCallback:
		return
	Answer = GemRB.SessionPickedFile ()
	if Answer is None:
		return # the player is still choosing
	Callback = PickCallback
	PickCallback = None
	Callback (Answer)

def PickNote (Answer, What):
	"""The line to show a player after a pick: empty when it worked or they cancelled."""
	if Answer["State"] == "failed":
		Name = Answer["FileName"]
		return "%s%s cannot be used: %s." % (What, (" " + Name) if Name else "", Answer["Why"])
	return ""

def PickingText (What):
	return "Choose %s in the window that opened (or cancel it)." % What

