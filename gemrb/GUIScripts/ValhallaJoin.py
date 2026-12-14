# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# ValhallaJoin.py - a Valhalla session client's start script for a game started from a save
#
# The session's server loads the savegame its configuration names (ValhallaLoadSave,
# fork/VALHALLA.md), or the one it plays after a new game from its start menu (ValhallaStart.py,
# "A new game": the server makes the characters and saves the game's start). The client loads the same
# save locally, so the areas, the GUI and the party it draws are the server's, and then mirrors
# the server's game (ValhallaPlay::GameEntered). The client module sets the tokens:
#   ValhallaSave         - the save's folder name, e.g. 000000001-Quick-Save
#   ValhallaMasterScript - SCRIPT,WORLDMAP[,WORLDMAP2] as the start screen would pick them
#   ValhallaSaveDir      - the folder of saves under SavePath (BG2: save)

import GemRB
import LoadScreen
from GUIDefines import LOG_ERROR

def Token (Name):
	return GemRB.GetToken (Name) or ""

def FolderName (Game):
	return "%09d-%s" % (Game.GetSaveID (), Game.GetName ())

def OnLoad ():
	Wanted = Token ("ValhallaSave")
	Master = [Part.strip () for Part in Token ("ValhallaMasterScript").split (",") if Part.strip ()]
	SaveDir = Token ("ValhallaSaveDir")

	if SaveDir:
		GemRB.SetToken ("SaveDir", SaveDir)
	if Master:
		GemRB.SetMasterScript (*Master[:3])
		# the expansion's scripts end in 25 (BALDUR25); the original campaign is the "old game"
		OldGame = 0 if Master[0].upper ().endswith ("25") else 1
		GemRB.SetVar ("oldgame", OldGame)
		# as bg2's Start2.LoadSingle: the expansion's saves are play mode 2
		GemRB.SetVar ("PlayMode", 0 if OldGame else 2)

	Found = None
	for Game in GemRB.GetSaveGames ():
		if FolderName (Game).lower () == Wanted.lower () or Game.GetName ().lower () == Wanted.lower ():
			Found = Game
			break
	if Found is None:
		# an error, so the client module's log (errors only) shows it
		GemRB.Log (LOG_ERROR, "ValhallaJoin", "no savegame %s among the ROM's saves or the server's; showing the start screen" % Wanted)
		GemRB.SetNextScript ("Start")
		return

	# here only (1): not a request to the server, which already loaded it
	GemRB.LoadGame (Found, 0, 1)
	LoadScreen.StartLoadScreen ()
	# it will close windows, including the loadscreen
	GemRB.EnterGame ()
	GemRB.HardEndPL ()
