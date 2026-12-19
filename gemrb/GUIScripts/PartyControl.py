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
#
# Permissions (fork/CLIENT.md 10b): the host also decides what each player's seat may do: spend the party's gold in
# stores, move the party to another area, start conversations, look at other players' character sheets, pause, level
# up and change its own characters, and move the items of other players' characters. The Permissions button of the
# party control opens a table of the seats and their switches (GemRB.SetSeatPermissions, a command the server checks;
# the switch shows the change once it applied). The server refuses what a seat may not do; looking at sheets is the
# client's own filter (CanViewSheet). Other players open the same table read-only (their own row) with the
# Party_Control key.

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

	perms = win.CreateButton (98, WIDTH // 2 - SEAT_W - 6, 6 + (size + 1) * ROW_H, SEAT_W, ROW_H - 4)
	perms.SetFlags (IE_GUI_BUTTON_NORMAL, OP_SET)
	perms.SetFont (_Font ())
	perms.SetText ("Permissions")
	perms.SetBackground ({"r": 60, "g": 45, "b": 25, "a": 230})
	perms.SetTooltip ("What each player may do")
	perms.OnPress (lambda b = None: OpenPermissionsWindow ())

	done = win.CreateButton (99, WIDTH // 2 + 6, 6 + (size + 1) * ROW_H, SEAT_W, ROW_H - 4)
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
	"""keymap.2da entry (Party_Control): open for the selected member, or close if open. Other players than the
	host see their own permissions."""
	if Window or PermWindow:
		ClosePartyControlWindow ()
		ClosePermissionsWindow ()
	elif IsHost ():
		OpenPartyControlWindow (GemRB.GameGetSelectedPCSingle ())
	elif Session ():
		OpenPermissionsWindow ()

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
	"""The portraits changed (EF_PORTRAIT: an assignment applied, a seat left, permissions): show it."""
	if Window:
		_Update ()
	if PermWindow:
		_UpdatePermissions ()

# --- permissions (fork/CLIENT.md 10b) ---------------------------------------------------------------------------

PERM_WINDOW_ID = 0x5050 # "PP"
# GemRB.GetSeatPermissions bits: (bit, column title, what it allows)
Permissions = [
	(1, "Gold", "Spend the party's gold in stores (buy, identify, cures, drinks, rooms, donations)"),
	(2, "Travel", "Move the party to another area (area exits, the world map)"),
	(4, "Talk", "Start conversations"),
	(8, "Sheets", "Look at other players' characters' sheets (record, inventory, spellbooks)"),
	(16, "Pause", "Pause and unpause the game"),
	(32, "Level", "Level up and change their own characters"),
	(64, "Items", "Move the items of other players' characters"),
]
PERM_VIEW_SHEETS = 8
NAME_W = 110
PERM_W = 64

PermWindow = None
PermPending = {} # (seat, bit) -> the value asked for, until the server applied it

def _PermSeats ():
	"""The rows: the host sees every player's seat in the session, a player its own."""
	session = Session ()
	if not session:
		return []
	if session["Host"]:
		return [seat for seat in session["Seats"] if seat != 0]
	return [session["Seat"]]

def SeatMay (seat, bit):
	return bool (GemRB.GetSeatPermissions (seat) & bit)

def CanViewSheet (pc):
	"""Whether this seat may look at party member pc's sheet: always in single player, for the host and for its
	own characters; others' only with the Sheets permission. The client's own filter: the server sends every
	party member's details to every seat (fork/CLIENT.md 10b)."""
	session = Session ()
	if not session or session["Host"] or not pc:
		return True
	try:
		if GemRB.GetPlayerSeat (pc) == session["Seat"]:
			return True
		return SeatMay (session["Seat"], PERM_VIEW_SHEETS)
	except Exception:
		return True

def SheetRefused (pc):
	"""Tells the player why another player's character sheet does not open."""
	try:
		messages = GemRB.GetView ("MsgSys", 0)
		if messages:
			messages.Append ("[color=ffff00]The host has not allowed you to look at %s's sheet.[/color]\n" % GemRB.GetPlayerName (pc, 0))
	except Exception:
		pass

def OwnCharacter ():
	"""This seat's first party member (a party ID), or 0."""
	session = Session ()
	for pc in range (1, GemRB.GetPartySize () + 1):
		if not session or GemRB.GetPlayerSeat (pc) == session["Seat"]:
			return pc
	return 0

def _TogglePermission (seat, bit):
	if not IsHost () or seat == 0:
		return
	bits = GemRB.GetSeatPermissions (seat)
	for (s, b), value in PermPending.items ():
		if s == seat:
			bits = (bits | b) if value else (bits & ~b)
	value = not (bits & bit)
	bits = (bits | bit) if value else (bits & ~bit)
	GemRB.SetSeatPermissions (seat, bits)
	PermPending[(seat, bit)] = value
	_UpdatePermissions ()

def _UpdatePermissions ():
	if not PermWindow:
		return
	for row, seat in enumerate (_PermSeats ()):
		for column, (bit, title, text) in enumerate (Permissions):
			btn = PermWindow.GetControl (200 + row * 10 + column)
			if not btn:
				continue
			on = SeatMay (seat, bit)
			pending = PermPending.get ((seat, bit))
			if pending is not None and pending == on:
				del PermPending[(seat, bit)]
				pending = None
			shown = on if pending is None else pending
			btn.SetText (("On" if shown else "Off") + ("..." if pending is not None else ""))
			if shown:
				btn.SetBackground ({"r": 60, "g": 140, "b": 60, "a": 200})
			else:
				btn.SetBackground ({"r": 120, "g": 40, "b": 30, "a": 200})

def OpenPermissionsWindow ():
	"""The seats and their permissions: switches for the host, the seat's own row read-only for a player."""
	global PermWindow
	ClosePermissionsWindow ()
	seats = _PermSeats ()
	host = IsHost ()
	if not seats and not host:
		return False
	rows = max (len (seats), 1)
	width = NAME_W + PERM_W * len (Permissions) + 28
	height = (rows + 3) * ROW_H + 20
	x = max ((GemRB.GetSystemVariable (SV_WIDTH) - width) // 2, 0)
	y = max ((GemRB.GetSystemVariable (SV_HEIGHT) - height) // 2, 0)

	win = GemRB.CreateView (PERM_WINDOW_ID, 255, {"x": x, "y": y, "w": width, "h": height})
	win.SetFlags (WF_BORDERLESS | WF_DESTROY_ON_CLOSE | WF_ALPHA_CHANNEL, OP_OR)
	win.SetBackground ({"r": 20, "g": 16, "b": 10, "a": 235})
	win.AddAlias ("PERMISSIONS")
	win.OnClose (_PermClosed)
	PermWindow = win

	title = "Player permissions" if host else "Your permissions (the host decides)"
	win.CreateLabel (1, 10, 6, width - 20, ROW_H - 6, _Font (), title, IE_FONT_ALIGN_CENTER | IE_FONT_ALIGN_MIDDLE | IE_FONT_SINGLE_LINE)
	for column, (bit, name, text) in enumerate (Permissions):
		label = win.CreateLabel (2 + column, 14 + NAME_W + column * PERM_W, 6 + ROW_H, PERM_W - 4, ROW_H - 4, _Font (), name, IE_FONT_ALIGN_CENTER | IE_FONT_ALIGN_MIDDLE | IE_FONT_SINGLE_LINE)
	first = None
	if not seats:
		win.CreateLabel (20, 14, 6 + 2 * ROW_H, width - 28, ROW_H - 4, _Font (), "No other player has joined.", IE_FONT_ALIGN_LEFT | IE_FONT_ALIGN_MIDDLE | IE_FONT_SINGLE_LINE)
	for row, seat in enumerate (seats):
		top = 6 + (row + 2) * ROW_H
		win.CreateLabel (20 + row, 14, top, NAME_W - 4, ROW_H - 4, _Font (), SeatName (seat), IE_FONT_ALIGN_LEFT | IE_FONT_ALIGN_MIDDLE | IE_FONT_SINGLE_LINE)
		for column, (bit, name, text) in enumerate (Permissions):
			btn = win.CreateButton (200 + row * 10 + column, 14 + NAME_W + column * PERM_W, top, PERM_W - 4, ROW_H - 4)
			btn.SetFlags (IE_GUI_BUTTON_NORMAL, OP_SET)
			btn.SetFont (_Font ())
			btn.SetBorder (0, SeatColor (seat), 0, 0)
			if host:
				btn.OnPress (lambda b = None, s = seat, p = bit: _TogglePermission (s, p))
				btn.SetTooltip ("%s: %s (click to switch)" % (SeatName (seat), text))
			else:
				btn.SetTooltip ("%s: %s" % (SeatName (seat), text))
			if first is None:
				first = btn

	done = win.CreateButton (99, (width - SEAT_W) // 2, 6 + (rows + 2) * ROW_H, SEAT_W, ROW_H - 4)
	done.SetFlags (IE_GUI_BUTTON_NORMAL, OP_SET)
	done.SetFont (_Font ())
	done.SetText ("Done")
	done.SetBackground ({"r": 60, "g": 45, "b": 25, "a": 230})
	done.OnPress (ClosePermissionsWindow)
	done.MakeEscape ()

	_UpdatePermissions ()
	win.ShowModal (MODAL_SHADOW_GRAY)
	win.Focus ()
	(first or done).Focus ()
	return True

def ClosePermissionsWindow (btn = None):
	global PermWindow
	if PermWindow:
		win = PermWindow
		PermWindow = None
		win.Close ()

def _PermClosed (win = None):
	global PermWindow
	PermWindow = None
