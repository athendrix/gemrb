# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# The optional 5e rules (fork/5e/README.md) as the GUI scripts need them. The engine keeps its
# own copy with the game (core/Rules5e.h); both read the same tables from the game's data, and
# without them every switch is off.

import GemRB
from GUIDefines import GTV_INT, GTV_STR
from ie_restype import RES_2DA

def Switch (name):
	"""The value of a 5erules.2da switch; 0 when the table or its row is missing."""

	return SwitchValue (name, 0)

# the switches a host chooses per game (rules-spec 7b, GameOptions5e.py): the game's own values
HostOptionNames = ("ONE_SLOTTED_SPELL", "OPPORTUNITY_ATTACKS", "TURN_BASED", "CHARACTER_LEVEL_CAP", \
	"XP_PER_LEVEL_ABOVE_20", "MULTICLASS_XP_PERCENT", "ABILITY_SCORES", "LEVELUP_HP", "TURN_TIMEOUT")

def SwitchValue (name, default):
	"""The value of a 5erules.2da switch, or default when the table or its row is missing.
	A host option is the running game's value (GemRB.GetGameOptions5e)."""

	if name in HostOptionNames:
		options = GemRB.GetGameOptions5e ()
		if options is not None and name in options:
			return options[name]
	table = GemRB.LoadTable ("5erules", True, True)
	if not table or table.GetRowIndex (name) is None:
		return default
	return table.GetValue (name, "VALUE", GTV_INT)

def ClassValue (className, column):
	"""A 5eclass.2da field of a class row (CLASS.IDS name); "*" when missing."""

	table = GemRB.LoadTable ("5eclass", True, True)
	if not table or not className or table.GetRowIndex (className) is None:
		return "*"
	return str(table.GetValue (className, column, GTV_STR))

def WizardSchoolLater ():
	"""A wizard's school is a level-up choice (a 5epicks.2da group of the MAGE class, the Arcane
	Tradition at 3): character creation offers no specialist kits (rules-spec decision 2026-12-18)."""

	table = GemRB.LoadTable ("5epicks", True, True)
	if not table:
		return False
	# (indices for both: GetValue takes two names or two numbers)
	column = table.GetColumnIndex ("CLASS")
	if column is None:
		return False
	for row in range (table.GetRowCount ()):
		if str(table.GetValue (row, column, GTV_STR)) == "MAGE":
			return True
	return False

def NoExceptionalStrength ():
	"""Every 18 of strength is the same (rules-spec 1.2): the roll's 18/xx is kept with the
	character, but neither shown nor used."""

	return GemRB.GetGameOptions5e () is not None

def AscendingArmorClass ():
	"""Attack bonus and armour class are shown as 5e counts them (rules-spec 2.4): 20 - THAC0 and
	20 - AC, higher is better. The engine keeps its own numbers."""

	return GemRB.GetGameOptions5e () is not None

def ShownArmorClass (ac):
	return 20 - ac if AscendingArmorClass () else ac

def ShownToHit (thac0):
	return "%+d" % (20 - thac0) if AscendingArmorClass () else thac0

def ShownArmorBonus (value):
	"""A change to the armour class: the engine's good ones are negative."""

	return -value if AscendingArmorClass () else value

def NoSpecialistSlot ():
	return Switch ("NO_SPECIALIST_SLOT") != 0

def NoOppositionSchools ():
	return Switch ("NO_OPPOSITION") != 0

def PreparedPriests ():
	return Switch ("PREPARED_PRIESTS") != 0

def SpontaneousScrolls ():
	return Switch ("SPONTANEOUS_SCROLLS") != 0

def PerClassLevels ():
	"""Single-classed characters choose the class of every level-up (PerClass5e.py)."""
	return Switch ("PER_CLASS_LEVELS") != 0

def CharacterLevelCap ():
	"""CHARACTER_LEVEL_CAP: the highest character level, 20 by default; 0 uncapped."""
	return max(0, SwitchValue ("CHARACTER_LEVEL_CAP", 20))

def XPPerLevelAbove20 ():
	"""XP_PER_LEVEL_ABOVE_20: the XP of each character level above 20; 0 for X(20) - X(19)."""
	return max(0, SwitchValue ("XP_PER_LEVEL_ABOVE_20", 0))
def MulticlassTogether ():
	"""Engine multiclasses level all their classes together (Multiclass5e.py)."""
	return Switch ("MULTICLASS_TOGETHER") != 0

def MulticlassXPPercent ():
	"""The share (percent) of a character level's XP a MULTICLASS_TOGETHER level-up costs."""
	value = SwitchValue ("MULTICLASS_XP_PERCENT", 75)
	return value if value > 0 else 75

def DualClass5e ():
	"""Dual-classing takes levels in a new class: no lockout, thresholds of the total level."""
	return Switch ("DUALCLASS_5E") != 0

def LevelRules ():
	"""The level switches as a Multiclass5e.LevelRules: XP thresholds and level caps of 5e
	multi- and dual-classes (MULTICLASS_XP_PERCENT, CHARACTER_LEVEL_CAP, MULTICLASS_TRIPLE_CAP,
	XP_PER_LEVEL_ABOVE_20)."""

	import Multiclass5e
	return Multiclass5e.LevelRules (MulticlassXPPercent (), CharacterLevelCap (), \
		max(0, SwitchValue ("MULTICLASS_TRIPLE_CAP", 7)), XPPerLevelAbove20 ())

def XPTable (className):
	"""X(n) for character levels n = 1, 2, ...: the XPLEVEL.2DA row of a class (CLASS.IDS name)."""

	table = GemRB.LoadTable ("xplevel", False, True)
	if not table or not className or table.GetRowIndex (className) is None:
		return []
	row = table.GetRowIndex (className)
	return [table.GetValue (row, col, GTV_INT) for col in range (table.GetColumnCount (row))]

def Prerequisites (className):
	"""The multiclassing prerequisites of a class (PREREQ of 5eclass.2da), as PerClass5e.ParsePrerequisites."""

	import PerClass5e
	return PerClass5e.ParsePrerequisites (ClassValue (className, "PREREQ"))

def CasterKind (className):
	"""CASTER of 5eclass.2da: FULL, HALF, PACT or * (not a caster), for the multiclass spell slots."""

	return ClassValue (className, "CASTER").upper ()

def BookType (className, tableBookType):
	"""BOOKTYPE of 5eclass.2da with CLASS_BOOKTYPES on, else the given one of clskills.2da."""

	if not Switch ("CLASS_BOOKTYPES"):
		return tableBookType
	value = ClassValue (className, "BOOKTYPE")
	if value.isdigit ():
		return int(value)
	return tableBookType

def KnownSpellsTable (className):
	"""The KNOWN table of 5eclass.2da (spells to choose per class and spell level), or None."""

	value = ClassValue (className, "KNOWN")
	if value == "*" or not GemRB.HasResource (value, RES_2DA):
		return None
	return value

# the kit values (KIT.IDS) of the eight specialist schools, abjurer to transmuter
SPECIALIST_KITS = 0x3FC0

def MageUsability (kit, alignmentUsability):
	"""The spell exclusion bits a wizard of this kit can't learn: without opposition schools only
	the alignment and generalist/wild bits count."""

	if NoOppositionSchools ():
		kit &= ~SPECIALIST_KITS
	return kit | alignmentUsability

# --- combat (rules-spec 7a): the GUI's buttons for the engine's 5e combat rules ---

def ActionEconomy ():
	"""Bonus actions and reactions (5erules.2da ACTION_ECONOMY)."""
	return Switch ("ACTION_ECONOMY") != 0

def OpportunityAttacks ():
	"""Opportunity attacks and Disengage (the game's OPPORTUNITY_ATTACKS host option)."""
	return ActionEconomy () and Switch ("OPPORTUNITY_ATTACKS") != 0

def Upcasting ():
	return Switch ("UPCASTING") != 0

def SpellRow (spell):
	"""The 5espells.2da row of a spell as a dict of its columns, or None."""
	table = GemRB.LoadTable ("5espells", True, True)
	if not table or not spell or table.GetRowIndex (spell.upper ()) is None:
		return None
	row = {}
	for column in ("ACTION", "TRIGGER", "HITAC", "CONC", "ATTACK", "UPDICE", "UPREPEAT"):
		if table.GetColumnIndex (column) is None:
			continue
		row[column] = str(table.GetValue (spell.upper (), column, GTV_STR))
	return row

def SpellsTable ():
	return GemRB.LoadTable ("5espells", True, True)

def SpellNumber (spell, column):
	"""A number column of a spell's 5espells.2da row (0 without one)."""
	table = SpellsTable ()
	if not table or not spell or table.GetColumnIndex (column) is None or table.GetRowIndex (spell.upper ()) is None:
		return 0
	value = str(table.GetValue (spell.upper (), column, GTV_STR))
	return int(value) if value.isdigit () else 0

def SpellRemoved (spell):
	"""A spell the 5e rules removed (REMOVED): the class lists leave it out, scrolls can't teach it."""
	return SpellNumber (spell, "REMOVED") != 0

def ListedAtNameLevel (spell):
	"""Whether the class lists offer a SPWI/SPPR spell at its name's level (not moved by LEVEL, nor REMOVED)."""
	if SpellRemoved (spell):
		return False
	level = SpellNumber (spell, "LEVEL")
	return not level or str(level) == spell[4:5]

def MovedTo (prefix, level):
	"""The spells of prefix (SPWI, SPPR) the class lists offer at level, moved there from another (LEVEL)."""
	table = SpellsTable ()
	if not table or table.GetColumnIndex ("LEVEL") is None:
		return []
	moved = []
	for row in range (table.GetRowCount ()):
		name = table.GetRowName (row).upper ()
		if len(name) != 7 or not name.startswith (prefix) or not name[4:].isdigit () or name[4] == str(level):
			continue
		if SpellNumber (name, "LEVEL") == level and not SpellRemoved (name):
			moved.append (name)
	return moved

def Upcastable (spell):
	"""Whether a spell grows when cast from a higher slot (UPDICE or UPREPEAT), with UPCASTING on."""
	if not Upcasting ():
		return False
	row = SpellRow (spell)
	if not row:
		return False
	# UPCAST: grows with its slot in another way (Dispel Magic: its slot level ends spells up to it)
	return any (row.get (col, "*") not in ("*", "", "0") for col in ("UPDICE", "UPREPEAT", "UPCAST"))

# --- class features (core/Features5e.h) ---

def KitValue (pc, column):
	"""A 5ekit.2da field of the character's kit (by its kitlist.2da row name); "*" when it has none."""
	table = GemRB.LoadTable ("5ekit", True, True)
	if not table:
		return "*"
	import GUICommon
	import CommonTables
	kitIndex = GUICommon.GetKitIndex (pc)
	if not kitIndex:
		return "*"
	name = CommonTables.KitList.GetValue (kitIndex, 0, GTV_STR)
	if not name or table.GetRowIndex (name.upper ()) is None or table.GetColumnIndex (column) is None:
		return "*"
	return str(table.GetValue (name.upper (), column, GTV_STR))

def KitSlotTable (pc):
	"""The character's kit's own wizard slot table (5ekit.2da MAGESPELL: the Warlock's Pact Magic), or None."""
	value = KitValue (pc, "MAGESPELL")
	if value in ("*", "") or not GemRB.HasResource (value, RES_2DA):
		return None
	return value

def KitKnownTable (slotTable):
	"""The known spells table of a kit slot table (5ekit.2da KNOWN), or None."""
	table = GemRB.LoadTable ("5ekit", True, True)
	if not table or not slotTable or table.GetColumnIndex ("MAGESPELL") is None or table.GetColumnIndex ("KNOWN") is None:
		return None
	for row in range (table.GetRowCount ()):
		if str(table.GetValue (row, table.GetColumnIndex ("MAGESPELL"), GTV_STR)).upper () == slotTable.upper ():
			known = str(table.GetValue (row, table.GetColumnIndex ("KNOWN"), GTV_STR))
			if known != "*" and GemRB.HasResource (known, RES_2DA):
				return known
	return None

def PoolNames ():
	"""The resource pools of 5epools.2da (Focus, Sorcery Points)."""
	table = GemRB.LoadTable ("5epools", True, True)
	if not table:
		return []
	return [table.GetRowName (i) for i in range (table.GetRowCount ())]

def PoolsText (pc):
	"""'FOCUS 3/5, ...' of the character's pools, or ''."""
	parts = []
	for name in PoolNames ():
		left, total = GemRB.GetPool5e (pc, name)
		if total > 0:
			parts.append ("%s %d/%d" % (name.capitalize (), left, total))
	return ", ".join (parts)
