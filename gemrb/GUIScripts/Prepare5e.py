# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Prepare5e.py - free preparation (5e, the FREE_PREPARATION switch) in the spellbook and priest scroll windows
#
# A prepared caster's hotlist (the memorisation row) holds at most as many spells as it has slots of the level;
# the slots are a shared pool of the level that rests refill. Preparing and unpreparing cost nothing, need no
# rest and work any time (a Prepare5e command, checked on the server). Mouse: click a known spell to prepare or
# unprepare it, click a hotlist entry to unprepare it. Keyboard: the letters a-x toggle the known spells in
# their order, 1-9, 0, - and = unprepare the hotlist entries. Controller: the D-pad moves between the buttons,
# A presses them.

import GemRB
from GUIDefines import *

KnownKeys = "abcdefghijklmnopqrstuvwx"
HotlistKeys = "1234567890-="
PreparedColor = {'r' : 255, 'g' : 215, 'b' : 64, 'a' : 255}

def Pool (pc, spelltype, level):
	"""(ready slots, slots, prepared spells) of a free-prepared book's level, or None."""
	return GemRB.GetSlotPool5e (pc, spelltype, level)

def Active (pc, spelltype):
	return Pool (pc, spelltype, 0) is not None

def LevelText (level, pool):
	ready, total, prepared = pool
	return "Level %d: %d/%d slots ready, %d/%d prepared" % (level + 1, ready, total, prepared, total)

def SetupKeys (Window, firstHotlist, firstKnown, knownCount):
	"""The keyboard shortcuts of the hotlist and known spell buttons (window hotkeys)."""
	for i in range (len (HotlistKeys)):
		Button = Window.GetControl (firstHotlist + i)
		if Button:
			Button.SetHotKey (HotlistKeys[i], 0, False)
	for i in range (min (knownCount, len (KnownKeys))):
		Button = Window.GetControl (firstKnown + i)
		if Button:
			Button.SetHotKey (KnownKeys[i], 0, False)
			Button.SetBorder (1, PreparedColor, 0, 0)

def Prepared (pc, spelltype, level):
	return [GemRB.GetMemorizedSpell (pc, spelltype, level, i)['SpellResRef'] for i in range (GemRB.GetMemorizedSpellsCount (pc, spelltype, level, False))]

def UpdateHotlist (Window, pc, spelltype, level, firstHotlist, infoCallback, bindParams):
	"""The memorisation row as the hotlist: prepared spells, then free entries up to the slot count."""
	pool = Pool (pc, spelltype, level)
	prepared = Prepared (pc, spelltype, level)
	for i in range (12):
		Button = Window.GetControl (firstHotlist + i)
		Button.SetFlags (IE_GUI_VIEW_INVISIBLE | IE_GUI_VIEW_DISABLED, OP_NAND)
		Button.EnableBorder (0, 0)
		if i < len (prepared):
			Ref = prepared[i]
			Button.SetSpellIcon (Ref, 0)
			Button.SetFlags (IE_GUI_BUTTON_PICTURE, OP_OR)
			spell = GemRB.GetSpell (Ref)
			Button.OnPress (lambda btn, ref=Ref: Toggle (pc, spelltype, level, ref, False))
			Button.OnRightPress (bindParams (infoCallback, spell))
			key = " [%s]" % HotlistKeys[i] if i < len (HotlistKeys) else ""
			Button.SetTooltip (GemRB.GetString (spell['SpellName']) + key + "\nClick: unprepare")
		else:
			Button.SetSpellIcon ("", 0)
			Button.SetFlags (IE_GUI_BUTTON_NORMAL if i < pool[1] else IE_GUI_BUTTON_NO_IMAGE, OP_SET)
			Button.OnPress (None)
			Button.OnRightPress (None)
			Button.SetTooltip ("Free hotlist entry" if i < pool[1] else "")
	return pool

def MarkKnown (Button, pc, spelltype, level, ref, index, prepared, pool):
	"""A known spell button: click toggles its preparation, a gold frame marks the prepared ones."""
	isPrepared = ref in prepared
	Button.SetBorder (1, PreparedColor, 1 if isPrepared else 0, 0)
	Button.OnPress (lambda btn: Toggle (pc, spelltype, level, ref, not isPrepared))
	spell = GemRB.GetSpell (ref)
	key = " [%s]" % KnownKeys[index] if index < len (KnownKeys) else ""
	if isPrepared:
		hint = "Prepared. Click: unprepare"
	elif len (prepared) < pool[1]:
		hint = "Click: prepare"
	else:
		hint = "Hotlist full: unprepare a spell first"
	Button.SetTooltip (GemRB.GetString (spell['SpellName']) + key + "\n" + hint)

def Toggle (pc, spelltype, level, ref, prepare):
	if GemRB.Prepare5e (pc, spelltype, level, ref, 1 if prepare else 0):
		GemRB.PlaySound ("GAM_24" if prepare else "GAM_44")
	else:
		GemRB.PlaySound ("GAM_47")
	return
