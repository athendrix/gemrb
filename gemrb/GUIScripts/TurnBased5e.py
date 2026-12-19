# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# TurnBased5e.py - the 5e turn-based mode's initiative strip (rules-spec 7a.6, fork/5e/README.md
# "Turn-based mode")
#
# With the host's TURN_BASED option on, a fight is played in turns (core/TurnBased5e.h). While one
# is on, a strip at the top of the screen shows the round, the initiative order (the current
# creature highlighted, party members in blue, hostiles in red) and the current creature's
# movement left, action, bonus action and reaction. The player whose seat commands the current
# party member ends its turn with the End Turn button, the End_Turn key of keymap.2da, Ctrl+E,
# the radial menu or the controller (LT + right stick click); other seats see whose turn they wait
# for. Up to 12 creatures are shown (the order goes on in the game's feedback).
#
# The host switches the mode on or off with the Turn_Based key (GemRB.SetTurnBased5e, the
# host-only SwitchTurnBased5e command): switched off during a fight, it ends when the current turn
# does.
#
# The strip only reads the game (GemRB.GetTurnBased5e); ending a turn is a command
# (GemRB.EndTurn5e), checked again where it applies.

import GemRB
from GUIDefines import *

WINDOW_ID = 0x5442 # "TB", clear of every game's CHU window ids (as PartyControl's)
PollInterval = 200
SLOT_W = 92
ROW_H = 22
MAX_SLOTS = 12
END_W = 90
MIN_STATUS_W = 760

Window = None
Shown = None # what the strip shows, to redraw only on a change

ColorParty = {"r": 40, "g": 90, "b": 160, "a": 200}
ColorHostile = {"r": 150, "g": 35, "b": 30, "a": 200}
ColorOther = {"r": 70, "g": 70, "b": 60, "a": 200}
ColorCurrent = {"r": 255, "g": 220, "b": 60, "a": 255}

def Start ():
	"""Starts watching for turn-based fights, once per run (a timer cannot be removed from its callback)."""
	if GemRB.GetVar ("TurnBased5ePolling"):
		return
	GemRB.SetVar ("TurnBased5ePolling", 1)
	GemRB.SetTimer (Poll, PollInterval, -1)

def State ():
	try:
		return GemRB.GetTurnBased5e ()
	except Exception:
		return None

def MySeat ():
	seats = GemRB.GetSessionSeats ()
	return 0 if seats is None else seats["Seat"]

def IsHost ():
	seats = GemRB.GetSessionSeats ()
	return seats is None or bool (seats["Host"])

def MyTurn (state):
	"""Whether this machine's seat plays the current turn."""
	return bool (state and state["PlayerTurn"] and not state["Suspended"] and state["Seat"] == MySeat ())

def CurrentName (state):
	for c in state["Order"]:
		if c["Current"]:
			return c["Name"]
	return ""

def SeatName (seat):
	return "the host" if seat == 0 else "player %d" % (seat + 1)

def StatusText (state):
	"""The strip's first line."""
	name = CurrentName (state)
	text = "Round %d: %s" % (state["Round"], name)
	if state["Suspended"]:
		return text + " (on hold)"
	if state["PlayerTurn"]:
		tokens = ["Move %d/%d ft" % (state["Movement"], state["Speed"])]
		tokens.append ("Action " + ("used" if state["ActionUsed"] else "ready"))
		tokens.append ("Bonus " + ("used" if state["BonusUsed"] else "ready"))
		tokens.append ("Reaction " + ("used" if state["ReactionUsed"] else "ready"))
		if state["TimeLeft"] >= 0:
			tokens.append ("%d s left" % state["TimeLeft"])
		text += "  |  " + ", ".join (tokens)
		if not MyTurn (state):
			text += "  |  waiting for " + SeatName (state["Seat"])
	return text

def Poll ():
	global Shown
	state = State ()
	if not state:
		Close ()
		return
	key = repr (state)
	if Window and key == Shown:
		return
	Shown = key
	Show (state)

def Show (state):
	global Window
	order = state["Order"][:MAX_SLOTS]
	width = GemRB.GetSystemVariable (SV_WIDTH)
	# wide enough for the status line ("Round 2: <name> | Move 30/30 ft, Action ready, Bonus ready, Reaction
	# ready | waiting for player 2") with any number of combatants
	stripW = min (max (len (order) * SLOT_W, MIN_STATUS_W) + END_W + 12, width)
	if not Window or Window.GetFrame ()["w"] != stripW:
		Close ()
		x = max ((width - stripW) // 2, 0)
		win = GemRB.CreateView (WINDOW_ID, 255, {"x": x, "y": 0, "w": stripW, "h": 2 * ROW_H + 8}) # 255: a window
		win.SetFlags (WF_BORDERLESS | WF_DESTROY_ON_CLOSE | WF_ALPHA_CHANNEL, OP_OR)
		win.SetBackground ({"r": 20, "g": 16, "b": 10, "a": 200})
		win.AddAlias ("TURNBASED5E")
		win.OnClose (_Closed)
		Window = win
		win.CreateLabel (1, 6, 2, stripW - END_W - 18, ROW_H, "NORMAL", "", IE_FONT_ALIGN_LEFT | IE_FONT_ALIGN_MIDDLE | IE_FONT_SINGLE_LINE)
		end = win.CreateButton (2, stripW - END_W - 6, 4, END_W, 2 * ROW_H)
		end.SetFlags (IE_GUI_BUTTON_NORMAL, OP_SET)
		end.SetFont ("NORMAL")
		end.SetText ("End Turn")
		end.SetBorder (0, ColorCurrent, 0, 0)
		end.SetTooltip ("End this character's turn (Ctrl+E)")
		end.OnPress (EndTurnPressed)
		end.SetHotKey ("e", GEM_MOD_CTRL, True)
		for i in range (MAX_SLOTS):
			slot = win.CreateButton (10 + i, 6 + i * SLOT_W, ROW_H + 4, SLOT_W - 4, ROW_H)
			slot.SetFlags (IE_GUI_BUTTON_NORMAL, OP_SET)
			slot.SetFont ("NORMAL")
		# the game's keys go on working while the strip has the focus (as the container window's)
		import GUICommon
		win.SetEventProxy (GUICommon.GameControl)
		win.Focus ()

	Window.GetControl (1).SetText (StatusText (state))
	end = Window.GetControl (2)
	end.SetState (IE_GUI_BUTTON_ENABLED if MyTurn (state) else IE_GUI_BUTTON_DISABLED)
	for i in range (MAX_SLOTS):
		slot = Window.GetControl (10 + i)
		if i >= len (order):
			slot.SetVisible (False)
			continue
		c = order[i]
		slot.SetVisible (True)
		slot.SetText ("%s (%d)" % (c["Name"], c["Initiative"]))
		color = ColorParty if c["Party"] else (ColorHostile if c["Hostile"] else ColorOther)
		slot.SetBackground (color)
		slot.SetBorder (0, ColorCurrent if c["Current"] else color, 0, 0)
		slot.SetTooltip ("%s: initiative %d%s" % (c["Name"], c["Initiative"], ", acting" if c["Current"] else ""))

def EndTurnPressed (btn = None):
	"""keymap.2da End_Turn (and the strip's button, the radial menu, the controller): ends this seat's turn."""
	state = State ()
	if not MyTurn (state):
		return False
	return GemRB.EndTurn5e ()

def CanEndTurn ():
	return MyTurn (State ())

def TogglePressed (btn = None):
	"""keymap.2da Turn_Based: the host switches the mode (from the end of the current turn in a fight)."""
	options = GemRB.GetGameOptions5e ()
	if options is None or "TURN_BASED" not in options or not IsHost ():
		return
	GemRB.SetTurnBased5e (0 if options["TURN_BASED"] else 1)

def Close ():
	global Window, Shown
	Shown = None
	if Window:
		win = Window
		Window = None
		win.Close ()

def _Closed (win = None):
	global Window
	Window = None
