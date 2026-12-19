# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# RadialMenu.py - the radial quick menu of controller mode (fork/CONTROLLER.md)
#
# Opened by holding the pad's radial_menu button (ctlbind.2da), or with the Radial_Menu row of keymap.2da.
# The top ring holds Attack, Spells, Abilities, Items, Modal and Quick slots; categories open further rings
# (spells by level, paginated past 8 wedges). Every entry runs the same ActionsWindow function the action
# bar button runs, so casting, item use and modal actions go through the engine's usual paths (and the
# normal targeting with the cursor follows); the menu itself changes no game state.
#
# Pad input is turned into calls of the functions below by core/Input/ControllerMode (RadialEvent); the
# stick geometry (wedge 0 straight up, indices growing clockwise) and the pagination live in
# core/Input/RadialMenu.cpp, reached through GemRB.GetRadialPage. The mouse can click wedges directly,
# right-click or the centre goes back, and the number keys pick wedges.
#
# Pausing: with RadialMenuPause=1 (GemRB.cfg, the default) the game is paused while the menu is open and the
# previous pause state comes back on close.

import math

import GemRB
import GameCheck
from GUIDefines import *
from ie_action import *
from ie_modal import *
from ie_restype import RES_2DA
from ie_spells import SP_IDENTIFY, SP_SILENCE, SP_SURGE
from ie_stats import IE_CASTING

WINDOW_ID = 0x5241 # "RA", hopefully clear of every game's CHU window ids
WEDGES = 8 # wedges per ring, including a "more" wedge on long rings
RADIUS = 96 # px from the centre to the centre of a wedge button
BUTTON = 56 # px, wedge button size (the action bar buttons are ~52)
CENTRE_W = 140
CENTRE_H = 56

ModalActions = (ACT_STEALTH, ACT_SEARCH, ACT_THIEVING, ACT_TURN, ACT_BARDSONG, ACT_DANCE, ACT_TAMING,
	ACT_WILDERNESS, ACT_SHAPE, ACT_TALK, ACT_DEFEND, ACT_STOP)
QuickActions = (ACT_WEAPON1, ACT_WEAPON2, ACT_WEAPON3, ACT_WEAPON4, ACT_QSPELL1, ACT_QSPELL2, ACT_QSPELL3,
	ACT_QSLOT1, ACT_QSLOT2, ACT_QSLOT3, ACT_QSLOT4, ACT_QSLOT5) + tuple(range(ACT_IWDQSPELL, ACT_IWDQSPELL + 10)) \
	+ tuple(range(ACT_IWDQITEM, ACT_IWDQITEM + 10)) + tuple(range(ACT_IWDQSPEC, ACT_IWDQSPEC + 10)) \
	+ tuple(range(ACT_IWDQSONG, ACT_IWDQSONG + 10))

###################################################
# the menu model: rings of entries, built from what the action bar would offer

class Entry:
	"""One wedge.

	kind: "action" (an ACT_* action bar button: Action), "spell" (Spell dict from Spellbook), "item"
	(equipment ability dict from GemRB.GetEquipmentInfo), "ring" (opens Ring, a function returning a Ring).
	Run is what activating it does (None for rings)."""

	def __init__ (self, kind, label, run = None, ring = None, enabled = True, action = -1, barIndex = 0, data = None, text = ""):
		self.kind = kind
		self.label = label
		self.run = run
		self.ring = ring
		self.enabled = enabled
		self.action = action
		self.barIndex = barIndex
		self.data = data
		self.text = text

	def __repr__ (self):
		return "Entry(%s, %r%s)" %(self.kind, self.label, "" if self.enabled else ", disabled")

class Ring:
	def __init__ (self, title, entries, pc):
		self.title = title
		self.entries = entries
		self.pc = pc
		self.page = 0

	def Page (self):
		"""The entries on the current page and whether a "more" wedge follows."""
		p = GemRB.GetRadialPage (len(self.entries), self.page, WEDGES)
		self.page = p["Page"]
		return self.entries[p["First"]:p["First"] + p["Count"]], p["More"], p["Pages"]

def HasActionIcons ():
	"""The action bar art (guibtact.2da and its BAMs) exists: true for the IE games, false for the demo."""
	return GemRB.HasResource ("guibtact", RES_2DA, 1)

def _ActionsWindow ():
	try:
		import ActionsWindow
		return ActionsWindow
	except Exception as e: # games without an action bar (the demo)
		GemRB.Log (LOG_MESSAGE, "RadialMenu", "No action bar functions: " + str(e))
		return None

_ActionNames = None
def _LoadActionNames ():
	global _ActionNames
	if _ActionNames is None:
		_ActionNames = {}
		if HasActionIcons ():
			table = GemRB.LoadTable ("guibtact")
			for row in range(table.GetRowCount ()):
				_ActionNames[row] = (table.GetRowName (row), table.GetValue (row, 4))
	return _ActionNames

def ActionFunctionName (action):
	"""Name of the ActionsWindow function the action bar binds to button action ACT_* (guibtact.2da row)."""
	names = _LoadActionNames ()
	return "Action%sPressed" % names[action][0] if action in names else None

def ActionLabel (action):
	names = _LoadActionNames ()
	if action not in names:
		return str(action)
	name, tooltip = names[action]
	if isinstance (tooltip, int) and tooltip > 0:
		text = GemRB.GetString (tooltip)
		if text:
			return text
	return name

def _ActionRun (action):
	name = ActionFunctionName (action)
	aw = _ActionsWindow ()
	fn = getattr (aw, name, None) if (aw and name) else None
	return fn

def _SpellTypes (innate):
	"""Book types (shift values) of castable spells or of innates, and the matching action level."""
	if GameCheck.IsIWD2 ():
		if innate:
			return [IE_IWD2_SPELL_INNATE, IE_IWD2_SPELL_SHAPE], UAW_INNATES
		return list(range(IE_IWD2_SPELL_INNATE)), UAW_SPELLS_DIRECT
	if innate:
		return [IE_SPELL_TYPE_INNATE], UAW_INNATES
	return [IE_SPELL_TYPE_PRIEST, IE_SPELL_TYPE_WIZARD], UAW_SPELLS

def UsableSpells (pc, innate):
	"""Usable (memorised, not depleted) spells or innates, sorted like the action bar sorts them."""
	try:
		import Spellbook
	except Exception:
		return []
	types, level = _SpellTypes (innate)
	spells = []
	for t in types:
		spells += Spellbook.GetUsableMemorizedSpells (pc, t)
	try:
		spells = Spellbook.SortUsableSpells (spells)
	except Exception: # no spldisp.2da
		spells.sort (key = lambda s: (s['SpellLevel'], s['SpellResRef']))
	return spells

def _SpellEnabled (pc, spell, actionLevel):
	# the same checks as Spellbook.SetupSpellIcons: special spells and fx_disable_spellcasting
	special = GemRB.CheckSpecialSpell (pc, spell['SpellResRef'])
	special = (special & SP_IDENTIFY) or ((special & SP_SURGE) and actionLevel == UAW_ALLMAGE)
	spellSections = [1, 4, 2, 1, 8, 1]
	spellType = spell['SpellType']
	spellType = 1 if spellType > 4 else spellSections[spellType]
	disabledCasting = GemRB.GetPlayerStat (pc, IE_CASTING, 0)
	disabled = disabledCasting & spellType
	if disabledCasting == 16:
		disabled = not (spell["HeaderFlags"] & 0x4000)
	return not (special or disabled)

def CastSpell (spellIndex, typeMask, actionLevel):
	"""What clicking a spell icon on the action bar does (ActionsWindow.SpellPressed after SetupSpellIcons)."""
	aw = _ActionsWindow ()
	if not aw:
		return
	aw.SetActionLevel (actionLevel)
	GemRB.SetVar ("Type", typeMask)
	GemRB.SetVar ("QSpell", None)
	GemRB.SetVar ("TopIndex", 0)
	GemRB.SetVar ("Spell", spellIndex)
	aw.SpellPressed ()

def UseEquipment (index):
	"""What clicking an icon of the Use Item row does (ActionsWindow.EquipmentPressed)."""
	aw = _ActionsWindow ()
	if not aw:
		return
	aw.SetActionLevel (UAW_EQUIPMENT)
	GemRB.SetVar ("Equipment", index)
	aw.EquipmentPressed ()

def SpellEntries (pc, spells, innate):
	types, actionLevel = _SpellTypes (innate)
	typeMask = 0
	for t in types:
		typeMask |= 1 << t
	entries = []
	for spell in spells:
		run = lambda idx = spell['SpellIndex']: CastSpell (idx, typeMask, actionLevel)
		count = str(spell['MemoCount']) if spell.get ('MemoCount', 0) > 0 else ""
		entries.append (Entry ("spell", GemRB.GetString (spell['SpellName']), run = run,
			enabled = _SpellEnabled (pc, spell, actionLevel), data = spell, text = count))
	return entries

def SpellLevelRing (pc, title, spells):
	return Ring (title, SpellEntries (pc, spells, False), pc)

def SpellsRing (pc):
	"""Castable spells grouped by level; a single level goes straight to its spells."""
	spells = UsableSpells (pc, False)
	levels = sorted (set (s['SpellLevel'] for s in spells))
	if len(levels) == 1:
		return SpellLevelRing (pc, "Level %d" % levels[0], spells)
	entries = []
	for level in levels:
		ofLevel = [s for s in spells if s['SpellLevel'] == level]
		ring = lambda lvl = level, sp = ofLevel: SpellLevelRing (pc, "Level %d" % lvl, sp)
		entries.append (Entry ("ring", "Level %d" % level, ring = ring, data = ofLevel, text = str(len(ofLevel))))
	return Ring ("Spells", entries, pc)

def AbilitiesRing (pc):
	return Ring ("Abilities", SpellEntries (pc, UsableSpells (pc, True), True), pc)

def ItemsRing (pc):
	entries = []
	for idx, info in enumerate (GemRB.GetEquipmentInfo (pc)):
		label = GemRB.GetString (info["Tooltip"]) if info["Tooltip"] != -1 else info["ItemResRef"]
		charges = info["Charges"]
		text = str(charges) if charges and charges != 0xffff else ""
		entries.append (Entry ("item", label, run = lambda i = idx: UseEquipment (i), enabled = info["Usable"],
			data = info, text = text))
	return Ring ("Items", entries, pc)

def ActionRowEntries (pc, wanted):
	"""The buttons of the character's action bar row (GetPlayerActionRow) that are in wanted."""
	if not HasActionIcons ():
		return []
	row = GemRB.GetPlayerActionRow (pc)
	entries = []
	for i, action in enumerate (row):
		if action not in wanted:
			continue
		run = _ActionRun (action)
		if not run:
			continue
		entries.append (Entry ("action", ActionLabel (action), run = run, action = action, barIndex = i))
	return entries

def ModalRing (pc):
	return Ring ("Modal", ActionRowEntries (pc, ModalActions), pc)

def QuickSlotsRing (pc):
	return Ring ("Quick slots", ActionRowEntries (pc, QuickActions), pc)

def _GroupAction (name):
	aw = _ActionsWindow ()
	return getattr (aw, name, None) if aw else None

def TopRing (pc):
	"""The first ring for the selected character pc (or the group when several are selected)."""
	attack = _GroupAction ("ActionAttackPressed")
	if GemRB.GetSelectedSize () > 1:
		# what the group action bar offers (ActionsWindow.GroupControls)
		entries = [Entry ("action", "Attack", run = attack, enabled = attack is not None, action = ACT_ATTACK)]
		stop = _GroupAction ("ActionStopPressed")
		entries.append (Entry ("action", "Stop", run = stop, enabled = stop is not None, action = ACT_STOP))
		if GameCheck.IsBG2OrEE ():
			talk = _GroupAction ("ActionTalkPressed")
			entries.append (Entry ("action", "Talk", run = talk, enabled = talk is not None, action = ACT_TALK))
		else:
			defend = _GroupAction ("ActionDefendPressed")
			entries.append (Entry ("action", "Guard", run = defend, enabled = defend is not None, action = ACT_DEFEND))
		return Ring ("Group", entries, pc)

	spells = UsableSpells (pc, False)
	innates = UsableSpells (pc, True)
	items = GemRB.GetEquipmentInfo (pc)
	modal = ActionRowEntries (pc, ModalActions)
	quick = ActionRowEntries (pc, QuickActions)
	entries = [
		Entry ("action", "Attack", run = attack, enabled = attack is not None, action = ACT_ATTACK),
		Entry ("ring", "Spells", ring = lambda: SpellsRing (pc), enabled = len(spells) > 0, action = ACT_CAST),
		Entry ("ring", "Abilities", ring = lambda: AbilitiesRing (pc), enabled = len(innates) > 0, action = ACT_INNATE),
		Entry ("ring", "Items", ring = lambda: ItemsRing (pc), enabled = any (i["Usable"] for i in items), action = ACT_USE),
		Entry ("ring", "Modal", ring = lambda: ModalRing (pc), enabled = len(modal) > 0, action = ACT_STEALTH),
		Entry ("ring", "Quick slots", ring = lambda: QuickSlotsRing (pc), enabled = len(quick) > 0, action = ACT_QSPELL1),
	]
	# 5e combat (Rules5e): Disengage and the reaction settings fill the ring's last two wedges
	import Rules5e
	if Rules5e.OpportunityAttacks ():
		import Reactions5e
		entries.append (Entry ("action", "Disengage", run = lambda: Reactions5e.Disengage (pc), action = ACT_DEFEND))
	if Rules5e.ActionEconomy ():
		import Reactions5e
		entries.append (Entry ("action", "Reactions", run = lambda: Reactions5e.OpenSettings (pc), action = ACT_DEFEND))
	# the turn-based mode: this seat's turn ends here too (in the last wedge: the ring keeps one page)
	import TurnBased5e
	if TurnBased5e.CanEndTurn ():
		if len (entries) >= 8:
			entries.pop ()
		entries.append (Entry ("action", "End Turn", run = TurnBased5e.EndTurnPressed, action = ACT_STOP))
	return Ring (GemRB.GetPlayerName (pc, 0) or "", entries, pc)

def DescribeRing (ring, depth = 1):
	"""A text dump of a ring and its sub-rings, for tests and debugging (no window needed)."""
	out = "%s%s: %s\n" %("  " * (depth - 1), ring.title, ring.entries)
	if depth < 3:
		for entry in ring.entries:
			if entry.kind == "ring" and entry.enabled and entry.ring:
				out += DescribeRing (entry.ring (), depth + 1)
	return out

###################################################
# the window

Window = None
Stack = [] # rings, the current one last
Highlighted = -1
Wedges = [] # (entry or "more", button) for the current page
PausedByMenu = False

def IsOpen ():
	return Window is not None

def _CanOpen ():
	"""In a game, with someone selected, outside dialogue."""
	try:
		if GemRB.GetGUIFlags () & GS_DIALOG:
			return False
		return GemRB.GetSelectedSize () > 0
	except Exception: # no game
		return False

def OpenRadialMenu ():
	"""Opens the top ring for the selected character, centred on it (or on the screen)."""
	global Window, Stack, Highlighted

	if Window:
		return
	if not _CanOpen ():
		GemRB.SetRadialMenu (0)
		return
	pc = GemRB.GameGetFirstSelectedActor ()

	size = 2 * RADIUS + BUTTON + 8
	anchor = GemRB.GetRadialMenuAnchor ()
	width = GemRB.GetSystemVariable (SV_WIDTH)
	height = GemRB.GetSystemVariable (SV_HEIGHT)
	x = min (max (anchor["x"] - size // 2, 0), max (width - size, 0))
	y = min (max (anchor["y"] - size // 2, 0), max (height - size, 0))

	win = GemRB.CreateView (WINDOW_ID, 255, {"x": x, "y": y, "w": size, "h": size}) # 255: IE_GUI_INVALID = a window
	win.SetFlags (WF_BORDERLESS | WF_DESTROY_ON_CLOSE | WF_ALPHA_CHANNEL, OP_OR)
	win.AddAlias ("RADIALWIN")
	win.OnClose (_WindowClosed)
	Window = win
	Stack = [TopRing (pc)]
	Highlighted = -1
	_Pause ()
	_ShowRing ()
	win.ShowModal (MODAL_SHADOW_NONE)
	win.Focus ()

def ToggleRadialMenu ():
	"""keymap.2da entry (Radial_Menu): open, or close if open."""
	if Window:
		CloseRadialMenu ()
	else:
		OpenRadialMenu ()

def CloseRadialMenu ():
	global Window
	if Window:
		win = Window
		Window = None
		win.Close ()
	_Closed ()

def _WindowClosed (win = None):
	global Window
	Window = None
	_Closed ()

def _Closed ():
	global Stack, Wedges, Highlighted
	Stack = []
	Wedges = []
	Highlighted = -1
	GemRB.SetRadialMenu (0)
	_Unpause ()

def _Pause ():
	global PausedByMenu
	option = GemRB.GetVar ("RadialMenuPause")
	if option is not None and not option:
		PausedByMenu = False
		return
	PausedByMenu = not GemRB.GamePause (3, 1)
	if PausedByMenu:
		GemRB.GamePause (1, 1) # quiet, no "Game paused" feedback

def _Unpause ():
	global PausedByMenu
	if PausedByMenu and GemRB.GamePause (3, 1):
		GemRB.GamePause (0, 1)
	PausedByMenu = False

def _ButtonFont ():
	return "NUMBER2" if GameCheck.IsBG2EE () else "NUMBER"

def _SetupButton (btn, entry, index):
	"""Icon, count and state for a wedge; returns whether it can be activated."""
	icons = HasActionIcons ()
	btn.SetFlags (IE_GUI_BUTTON_PICTURE | IE_GUI_BUTTON_ALIGN_BOTTOM | IE_GUI_BUTTON_ALIGN_RIGHT, OP_SET)
	enabled = True if entry == "more" else entry.enabled
	if not icons:
		# the demo has no action bar art: text wedges
		btn.SetFlags (IE_GUI_BUTTON_NORMAL, OP_SET)
		btn.SetFont ("NORMAL")
		btn.SetText ("More" if entry == "more" else entry.label)
		btn.SetBackground ({"r": 60, "g": 45, "b": 25, "a": 230} if enabled else {"r": 25, "g": 25, "b": 25, "a": 160})
		return enabled

	btn.SetFont (_ButtonFont ())
	btn.SetBorder (1, {"r": 50, "g": 30, "b": 10, "a": 120}, 0, 1) # the action bar's disabled overlay
	if entry == "more":
		btn.SetActionIcon (globals (), ACT_RIGHT, 0)
		btn.SetHotKey (None)
		return True
	if entry.kind == "action" and entry.ring is None and entry.barIndex >= 0 and entry.action in QuickActions + ModalActions:
		aw = _ActionsWindow ()
		if aw and GemRB.GetSelectedSize () == 1:
			pcStats = GemRB.GetPCStats (entry_pc ())
			invInfo = GemRB.GetInventoryInfo (entry_pc ())
			aw.fistDrawn = True
			state = aw.SetupActionBarButton (btn, entry_pc (), entry.action, entry.barIndex, pcStats, invInfo)
			btn.SetHotKey (None) # SetActionIcon registered the bar's F-key; keep it on the bar
			enabled = enabled and state not in (IE_GUI_BUTTON_DISABLED, IE_GUI_BUTTON_LOCKED, IE_GUI_BUTTON_FAKEDISABLED)
			return enabled
	if entry.kind in ("action", "ring"):
		btn.SetActionIcon (globals (), entry.action, 0)
		btn.SetHotKey (None)
		if entry.action == ACT_QSPELL1:
			btn.SetBAM ("stonspel", 0, 0)
	elif entry.kind == "spell":
		btn.SetSprites ("guibtbut", 0, 0, 1, 2, 3)
		btn.SetSpellIcon (entry.data['SpellResRef'], 1)
	elif entry.kind == "item":
		btn.SetSprites ("guibtbut", 0, 0, 1, 2, 3)
		btn.SetItemIcon (entry.data["ItemResRef"], entry.data["Header"] + 6)
	btn.SetText (entry.text)
	btn.SetState (IE_GUI_BUTTON_UNPRESSED if enabled else IE_GUI_BUTTON_DISABLED)
	btn.EnableBorder (1, not enabled)
	return enabled

def entry_pc ():
	return Stack[-1].pc if Stack else GemRB.GameGetFirstSelectedActor ()

def _ShowRing ():
	global Wedges, Highlighted
	if not Window:
		return
	ring = Stack[-1]
	entries, more, pages = ring.Page ()
	shown = list(entries) + (["more"] if more else [])

	for i in range (WEDGES + 1):
		if Window.GetControl (i):
			Window.DeleteControl (i)

	size = Window.GetFrame ()["w"]
	centre = size // 2
	Wedges = []
	count = len(shown)
	for i, entry in enumerate (shown):
		# same convention as core/Input/RadialMenu.cpp: wedge 0 up, clockwise
		rad = 2 * math.pi * i / count
		bx = int (round (centre + math.sin (rad) * RADIUS - BUTTON / 2))
		by = int (round (centre - math.cos (rad) * RADIUS - BUTTON / 2))
		btn = Window.CreateButton (i, bx, by, BUTTON, BUTTON)
		usable = _SetupButton (btn, entry, i)
		btn.SetBorder (2, {"r": 255, "g": 220, "b": 60, "a": 255}, 0, 0)
		btn.OnPress (lambda b = None, idx = i: _Click (idx))
		btn.OnRightPress (lambda: RadialBack ())
		btn.OnMouseEnter (lambda b = None, idx = i: RadialHighlight (idx, True))
		if i < 9:
			btn.SetHotKey (chr (ord ('1') + i))
		label = "More" if entry == "more" else entry.label
		btn.SetTooltip (label)
		Wedges.append ((entry, btn, usable))

	centreBtn = Window.CreateButton (WEDGES, centre - CENTRE_W // 2, centre - CENTRE_H // 2, CENTRE_W, CENTRE_H)
	centreBtn.SetFlags (IE_GUI_BUTTON_NORMAL, OP_SET)
	centreBtn.SetFont ("NORMAL")
	centreBtn.SetBackground ({"r": 0, "g": 0, "b": 0, "a": 170})
	centreBtn.OnPress (lambda: RadialBack ())
	Highlighted = -1
	GemRB.SetRadialMenu (count)
	_UpdateCentre ()

def _UpdateCentre ():
	if not Window or not Stack:
		return
	ring = Stack[-1]
	_, _, pages = ring.Page ()
	title = ring.title
	if pages > 1:
		title += " (%d/%d)" %(ring.page + 1, pages)
	text = title
	if 0 <= Highlighted < len(Wedges):
		entry = Wedges[Highlighted][0]
		text += "\n" + ("More..." if entry == "more" else entry.label)
	centreBtn = Window.GetControl (WEDGES)
	if centreBtn:
		centreBtn.SetText (text)

def RadialHighlight (index, fromPointer = False):
	"""Highlights wedge index (pad stick/D-pad, or the mouse hovering it)."""
	global Highlighted
	if not Window:
		return
	if index < 0 or index >= len(Wedges):
		index = -1
	Highlighted = index
	for i, (entry, btn, usable) in enumerate (Wedges):
		btn.EnableBorder (2, i == index)
	if fromPointer:
		GemRB.SetRadialMenuSelection (index)
	_UpdateCentre ()

def _Click (index):
	RadialHighlight (index, True)
	RadialActivate ()

def RadialActivate ():
	"""A / click: open the highlighted ring, or run the highlighted entry and close the menu."""
	if not Window or not (0 <= Highlighted < len(Wedges)):
		return
	entry, btn, usable = Wedges[Highlighted]
	if entry == "more":
		RadialPage (1)
		return
	if not usable:
		return
	if entry.ring:
		Stack.append (entry.ring ())
		_ShowRing ()
		return
	run = entry.run
	CloseRadialMenu () # first, so the action's targeting sees the unpaused game and no modal window
	if run:
		run ()

def RadialButtonReleased (index):
	"""The pad's menu button was released: pick what the stick points at. Nothing highlighted: the menu
	stays open (tap to open, then A / B)."""
	if not Window:
		return
	if index >= 0 and index != Highlighted:
		RadialHighlight (index)
	if Highlighted < 0:
		return
	RadialActivate ()

def RadialBack ():
	"""B / right-click / the centre: previous ring, or close at the top."""
	if not Window:
		return
	if len(Stack) > 1:
		Stack.pop ()
		_ShowRing ()
	else:
		CloseRadialMenu ()

def RadialPage (delta):
	"""LB / RB, or the "more" wedge: turn the page of a long ring."""
	if not Window or not Stack:
		return
	ring = Stack[-1]
	_, more, pages = ring.Page ()
	if pages <= 1:
		return
	ring.page += delta
	_ShowRing ()
