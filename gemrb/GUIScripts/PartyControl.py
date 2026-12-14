# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Party control (fork/CLIENT.md 10a): in a session with several players the host (seat 0)
# commands every party member it has not handed to another seat. This window lets the host
# give each party member to a seat in the session, or take it back; the change is a command
# (GemRB.AssignPlayerSeat), so the portraits show it once the server applied it. Mouse: click a
# member's seat to give it to the next seat, right-click for the previous one. Controller mode:
# the D-pad moves between the buttons, A clicks, B goes back a seat, Escape (LT+B) closes.
# Opened from a portrait's right-click by the host, or the Party_Control row of keymap.2da.

import GemRB
import GameCheck
from GUIDefines import *

WINDOW_ID = 0x5043 # "PC", clear of every game's CHU window ids (as RadialMenu's)
ROW_H = 30
WIDTH = 360
SEAT_W = 120

Window = None

# a colour per seat, also on the portraits
SeatColors = [
	{"r": 255, "g": 255, "b": 255, "a": 255}, # host
	{"r": 90, "g": 200, "b": 255, "a": 255},
	{"r": 255, "g": 140, "b": 60, "a": 255},
	{"r": 120, "g": 255, "b": 120, "a": 255},
	{"r": 255, "g": 110, "b": 220, "a": 255},
	{"r": 255, "g": 240, "b": 90, "a": 255},
]

def SeatColor (seat):
	return SeatColors[seat % len(SeatColors)]

def SeatName (seat):
	if seat == 0:
		return "Host (1)"
	return "Player %d" % (seat + 1)

def Session ():
	"""The session's seats (GemRB.GetSessionSeats), or None in single player."""
	return GemRB.GetSessionSeats ()

def IsHost ():
	session = Session ()
	return bool (session and session["Host"])

def Shared ():
	"""True in a session where another player joined or a member is someone else's."""
	session = Session ()
	if not session:
		return False
	if len (session["Seats"]) > 1:
		return True
	return any (GemRB.GetPlayerSeat (i) != 0 for i in range (1, GemRB.GetPartySize () + 1))

def SeatBadge (pc):
	"""The portrait's seat mark: (text, colour): the seat's number (1 the host) once the party
	is shared, else None (single player, or the host alone)."""
	if not Shared ():
		return None
	seat = GemRB.GetPlayerSeat (pc)
	return (str (seat + 1), SeatColor (seat))

def _Font ():
	return "NORMAL"

def _Choices ():
	session = Session ()
	if not session:
		return [0]
	return session["Seats"] if 0 in session["Seats"] else [0] + session["Seats"]

def _Cycle (pc, step):
	choices = _Choices ()
	seat = GemRB.GetPlayerSeat (pc)
	index = choices.index (seat) if seat in choices else 0
	target = choices[(index + step) % len (choices)]
	if target != seat:
		GemRB.AssignPlayerSeat (pc, target)
	_Update (pc, target)

def _Update (pc = None, pending = None):
	"""Shows each member's seat (pending: the one just asked for, until the server applies it)."""
	if not Window:
		return
	for i in range (1, GemRB.GetPartySize () + 1):
		btn = Window.GetControl (100 + i)
		if not btn:
			continue
		seat = pending if (i == pc and pending is not None) else GemRB.GetPlayerSeat (i)
		btn.SetText (SeatName (seat))
		btn.SetBackground (dict (SeatColor (seat), a = 90))

def OpenPartyControlWindow (pc = 0):
	"""Opens the party control for the host; pc (a party ID) gets the focus. Others: nothing."""
	global Window
	if Window:
		ClosePartyControlWindow ()
	if not IsHost ():
		return False
	size = GemRB.GetPartySize ()
	if size < 1:
		return False
	height = (size + 2) * ROW_H + 20
	width = GemRB.GetSystemVariable (SV_WIDTH)
	screenH = GemRB.GetSystemVariable (SV_HEIGHT)
	x = max ((width - WIDTH) // 2, 0)
	y = max ((screenH - height) // 2, 0)

	win = GemRB.CreateView (WINDOW_ID, 255, {"x": x, "y": y, "w": WIDTH, "h": height}) # 255: a window
	win.SetFlags (WF_BORDERLESS | WF_DESTROY_ON_CLOSE | WF_ALPHA_CHANNEL, OP_OR)
	win.SetBackground ({"r": 20, "g": 16, "b": 10, "a": 225})
	win.AddAlias ("PARTYCONTROL")
	win.OnClose (_Closed)
	Window = win

	title = win.CreateLabel (1, 10, 6, WIDTH - 20, ROW_H - 6, _Font (), "Party control", IE_FONT_ALIGN_CENTER | IE_FONT_ALIGN_MIDDLE | IE_FONT_SINGLE_LINE)
	first = None
	for i in range (1, size + 1):
		top = 6 + i * ROW_H
		name = GemRB.GetPlayerName (i, 1)
		label = win.CreateLabel (10 + i, 14, top, WIDTH - SEAT_W - 34, ROW_H - 4, _Font (), name, IE_FONT_ALIGN_LEFT | IE_FONT_ALIGN_MIDDLE | IE_FONT_SINGLE_LINE)
		btn = win.CreateButton (100 + i, WIDTH - SEAT_W - 14, top, SEAT_W, ROW_H - 4)
		btn.SetFlags (IE_GUI_BUTTON_NORMAL, OP_SET)
		btn.SetFont (_Font ())
		btn.SetBorder (0, {"r": 255, "g": 220, "b": 60, "a": 255}, 0, 0)
		btn.OnPress (lambda b = None, who = i: _Cycle (who, 1))
		btn.OnRightPress (lambda b = None, who = i: _Cycle (who, -1))
		btn.SetTooltip ("Who commands %s: click for the next player, right-click for the previous" % name)
		if i <= 9:
			btn.SetHotKey (chr (ord ('0') + i))
		if first is None or i == pc:
			first = btn

	done = win.CreateButton (99, (WIDTH - SEAT_W) // 2, 6 + (size + 1) * ROW_H, SEAT_W, ROW_H - 4)
	done.SetFlags (IE_GUI_BUTTON_NORMAL, OP_SET)
	done.SetFont (_Font ())
	done.SetText ("Done")
	done.SetBackground ({"r": 60, "g": 45, "b": 25, "a": 230})
	done.OnPress (ClosePartyControlWindow)
	done.MakeEscape ()

	_Update ()
	win.ShowModal (MODAL_SHADOW_GRAY)
	win.Focus ()
	if first:
		first.Focus ()
	return True

def TogglePartyControl ():
	"""keymap.2da entry (Party_Control): open for the selected member, or close if open."""
	if Window:
		ClosePartyControlWindow ()
	else:
		OpenPartyControlWindow (GemRB.GameGetSelectedPCSingle ())

def ClosePartyControlWindow (btn = None):
	global Window
	if Window:
		win = Window
		Window = None
		win.Close ()

def _Closed (win = None):
	global Window
	Window = None

def UpdatePartyControlWindow ():
	"""The portraits changed (EF_PORTRAIT: an assignment applied, a seat left): show it."""
	if Window:
		_Update ()
