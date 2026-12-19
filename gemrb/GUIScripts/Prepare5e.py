# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Prepare5e.py - free preparation (5e, the FREE_PREPARATION switch) in the spellbook and priest scroll windows
#
# A prepared caster's hotlist (the memorisation row) holds at most as many spells as it has slots of the level;
# the slots are a shared pool of the level that rests refill. Preparing and unpreparing cost nothing, need no
# rest and work any time (a Prepare5e command, checked on the server). Mouse: click a known spell to prepare or
# unprepare it, click a hotlist entry to unprepare it; a prepared known spell shows its place on the hotlist.
# Controller: the D-pad moves between the buttons, A presses them. No keyboard shortcuts: the digits and most
# letters are the game's own (party members, Toggle AI, Quick Save and Load...), which come first.

import GemRB
from GUIDefines import *

PreparedColor = {'r' : 255, 'g' : 215, 'b' : 64, 'a' : 255}

def Pool (pc, spelltype, level):
	"""(ready slots, slots, prepared spells) of a free-prepared book's level, or None."""
	return GemRB.GetSlotPool5e (pc, spelltype, level)

def Active (pc, spelltype):
	return Pool (pc, spelltype, 0) is not None

def LevelText (level, pool):
	"""The level label (two short lines: the level's tab shows which level it is)."""
	ready, total, prepared = pool
	return "Slots ready: %d/%d\nPrepared: %d/%d" % (ready, total, prepared, total)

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
			Button.SetTooltip (GemRB.GetString (spell['SpellName']) + "\nClick: unprepare")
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
	# the border isn't drawn on the EEs' image-less spell buttons: the hotlist place, at the corner
	Button.SetText (str (prepared.index (ref) + 1) if isPrepared else "")
	Button.SetFlags (IE_GUI_BUTTON_ALIGN_RIGHT | IE_GUI_BUTTON_ALIGN_BOTTOM, OP_OR)
	Button.OnPress (lambda btn: Toggle (pc, spelltype, level, ref, not isPrepared))
	spell = GemRB.GetSpell (ref)
	if isPrepared:
		hint = "Prepared. Click: unprepare"
	elif len (prepared) < pool[1]:
		hint = "Click: prepare"
	else:
		hint = "Hotlist full: unprepare a spell first"
	Button.SetTooltip (GemRB.GetString (spell['SpellName']) + "\n" + hint)

def FillHotlist (pc):
	"""A new character's hotlist (bg2 CharGenEnd.py): each level's free entries take the first spells of the book
	the character may prepare, so it casts at once. A session's server does the same (Spellbook::FillHotlist)."""
	import Rules5e
	for spelltype, levels in ((IE_SPELL_TYPE_WIZARD, 9), (IE_SPELL_TYPE_PRIEST, 7)):
		if not Active (pc, spelltype):
			continue
		for level in range (levels):
			pool = Pool (pc, spelltype, level)
			if not pool:
				continue
			prepared = Prepared (pc, spelltype, level)
			for i in range (GemRB.GetKnownSpellsCount (pc, spelltype, level)):
				if len (prepared) >= pool[1]:
					break
				ref = GemRB.GetKnownSpell (pc, spelltype, level, i)['SpellResRef']
				if ref in prepared or Rules5e.SpellRemoved (ref):
					continue
				if GemRB.Prepare5e (pc, spelltype, level, ref, 1):
					prepared.append (ref)
	return

def Toggle (pc, spelltype, level, ref, prepare):
	if GemRB.Prepare5e (pc, spelltype, level, ref, 1 if prepare else 0):
		GemRB.PlaySound ("GAM_24" if prepare else "GAM_44")
	else:
		GemRB.PlaySound ("GAM_47")
	return
