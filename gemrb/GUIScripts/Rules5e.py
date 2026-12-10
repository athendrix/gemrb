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

	table = GemRB.LoadTable ("5erules", True, True)
	if not table or table.GetRowIndex (name) is None:
		return 0
	return table.GetValue (name, "VALUE", GTV_INT)

def ClassValue (className, column):
	"""A 5eclass.2da field of a class row (CLASS.IDS name); "*" when missing."""

	table = GemRB.LoadTable ("5eclass", True, True)
	if not table or not className or table.GetRowIndex (className) is None:
		return "*"
	return str(table.GetValue (className, column, GTV_STR))

def NoSpecialistSlot ():
	return Switch ("NO_SPECIALIST_SLOT") != 0

def NoOppositionSchools ():
	return Switch ("NO_OPPOSITION") != 0

def PreparedPriests ():
	return Switch ("PREPARED_PRIESTS") != 0

def SpontaneousScrolls ():
	return Switch ("SPONTANEOUS_SCROLLS") != 0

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
