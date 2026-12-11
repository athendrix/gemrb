# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# 5e per-class levels (5erules.2da PER_CLASS_LEVELS, rules-spec 7.4; fork/5e/README.md): a
# single-classed character chooses the class of every level-up, any class it has or a new one.
# Pure functions of their arguments, so the rules depend on game data only: PerClassLevelUp.py
# reads the tables and the character. The engine has the same rules in core/Rules5e.cpp
# (FifthEditionRules::CheckClassLevelUp, ...); keep them in step (tests/core/Test_PerClass5e.cpp
# and demo/Tests.py check the same numbers).

# the classes that take per-class levels (CLASS.IDS): mage, fighter, cleric, thief, bard, paladin,
# druid, ranger, sorcerer, monk, shaman; the others are multiclasses (barbarian is a fighter kit)
SINGLE_CLASSES = (1, 2, 3, 4, 5, 6, 11, 12, 19, 20, 21)

# the highest class level, and the last level of XPLEVEL.2DA
MAX_CLASS_LEVEL = 20

# CheckClassLevelUp results, as FifthEditionRules::ClassLevelUp (and GemRB.CheckClassLevel5e)
OK, SWITCH_OFF, NOT_A_CLASS, MULTI_OR_DUAL, PREREQUISITES, CLASS_CAP, CHARACTER_CAP, NOT_ENOUGH_XP = range (8)

ABILITIES = ("STR", "DEX", "CON", "INT", "WIS", "CHA")

def ParsePrerequisites (text):
	"""PREREQ of 5eclass.2da: alternatives separated by '|', each a '+' separated list of minimums
	such as STR13 ("STR13|DEX13", "DEX13+WIS13"). Returns a list of alternatives, each a list of
	(ability, score); empty for none ('*'). Unknown terms are skipped."""

	alternatives = []
	if not text or text == "*":
		return alternatives
	for alternative in text.split ("|"):
		minimums = []
		for term in alternative.split ("+"):
			ability, score = term[:3].upper (), term[3:]
			if ability in ABILITIES and score.isdigit ():
				minimums.append ((ability, int(score)))
		if minimums:
			alternatives.append (minimums)
	return alternatives

def MeetsPrerequisites (alternatives, scores):
	"""Whether the ability scores (a dict by ability name) meet any alternative; True without any."""

	if not alternatives:
		return True
	return any (all (scores.get (ability, 0) >= score for ability, score in minimums) for minimums in alternatives)

def CharacterLevel (levels):
	"""The character level: the sum of the class levels (a dict class ID -> level)."""

	return sum (level for level in levels.values () if level > 0)

def CharacterLevelXP (xpTable, level, above20 = 0):
	"""X(n): the XP of character level n from an XPLEVEL.2DA row (xpTable[n-1]) up to 20, then
	XP_PER_LEVEL_ABOVE_20 per level (0: X(20) - X(19)). 0 up to level 1; -1 for a short row."""

	if level <= 1:
		return 0
	if level <= MAX_CLASS_LEVEL:
		return xpTable[level - 1] if level <= len(xpTable) else -1
	if len(xpTable) < MAX_CLASS_LEVEL:
		return -1
	step = above20 if above20 > 0 else xpTable[MAX_CLASS_LEVEL - 1] - xpTable[MAX_CLASS_LEVEL - 2]
	return min(xpTable[MAX_CLASS_LEVEL - 1] + max(step, 0) * (level - MAX_CLASS_LEVEL), 2**31 - 1)

def LevelUpXP (xpTable, level, cap = 20, above20 = 0):
	"""The total XP of character level `level`; -1 above CHARACTER_LEVEL_CAP (0 uncapped)."""

	if cap > 0 and level > cap:
		return -1
	return CharacterLevelXP (xpTable, level, above20)

def CheckClassLevelUp (levels, classID, prerequisites, scores, xp, xpTable, cap = 20, above20 = 0):
	"""Whether a character with these class levels (dict class ID -> level) can take a level in
	classID: OK or the reason (the constants above). A new class needs the prerequisites of every
	class it has and of the new one (prerequisites: dict class ID -> ParsePrerequisites list).
	The XP check is skipped without an xpTable."""

	if classID not in SINGLE_CLASSES or not CharacterLevel (levels):
		return NOT_A_CLASS
	classLevel = levels.get (classID, 0)
	if classLevel == 0:
		for cls in [classID] + [c for c in sorted (levels) if levels[c] > 0]:
			if not MeetsPrerequisites (prerequisites.get (cls, []), scores):
				return PREREQUISITES
	if classLevel >= MAX_CLASS_LEVEL:
		return CLASS_CAP
	nextLevel = CharacterLevel (levels) + 1
	if cap > 0 and nextLevel > cap:
		return CHARACTER_CAP
	if xpTable:
		needed = CharacterLevelXP (xpTable, nextLevel, above20)
		if needed < 0 or xp < needed:
			return NOT_ENOUGH_XP
	return OK

def PickerOptions (levels, classes, prerequisites, scores, xp, xpTable, cap = 20, above20 = 0):
	"""The level-up class picker: (class ID, current level, CheckClassLevelUp result) for each of
	classes (the game's single classes, in the order to show them)."""

	return [(cls, levels.get (cls, 0), CheckClassLevelUp (levels, cls, prerequisites, scores, xp, xpTable, cap, above20)) \
		for cls in classes if cls in SINGLE_CLASSES]

def CanLevelUp (levels, prerequisites, scores, xp, xpTable, cap = 20, above20 = 0):
	"""Whether any class can take the next level (the record screen's level-up button)."""

	return any (CheckClassLevelUp (levels, cls, prerequisites, scores, xp, xpTable, cap, above20) == OK \
		for cls in SINGLE_CLASSES)

def LevelHitPoints (die, maximum = False):
	"""A hit point table row (sides, rolls, bonus) without rolling: the maximum or the 5e average."""

	sides, rolls, bonus = die
	if rolls <= 0 or sides <= 0:
		return bonus
	if maximum:
		return rolls * sides + bonus
	return rolls * (sides // 2 + 1) + bonus

def ClassLevelHitPoints (table, classLevel):
	"""The hit points of reaching classLevel at a level-up (FifthEditionRules::ClassLevelHitPoints):
	the average of the row of that level; a new class's first level uses the level 2 row."""

	if not table or classLevel <= 0:
		return 0
	row = min(max(classLevel - 1, 1), len(table) - 1)
	return max(1, LevelHitPoints (table[row]))

###################################################
# spell slots: the 5e multiclass spellcaster rule

def CasterLevel (levels, casterKinds):
	"""The combined caster level: the levels of full casters plus half of the half casters'
	(rounded up, 2024). casterKinds: dict class ID -> "FULL", "HALF", "PACT" or "*" (5eclass.2da
	CASTER); pact magic (warlock-style) stays separate and does not count."""

	level = 0
	for cls, classLevel in levels.items ():
		kind = casterKinds.get (cls, "*")
		if classLevel <= 0:
			continue
		if kind == "FULL":
			level += classLevel
		elif kind == "HALF":
			level += (classLevel + 1) // 2
	return level

def CombinedSlots (levels, casterKinds, books, ownSlots, fullSlots):
	"""The spell slots per book ({"WIZARD": [9 levels], "PRIEST": [7 levels]}) of a per-class
	character.

	levels: class ID -> level; casterKinds: as CasterLevel; books: class ID -> "WIZARD", "PRIEST"
	or None; ownSlots (cls, level): the class's own slot table row (counts by spell level from 1);
	fullSlots (casterLevel): the full caster slot table row (MXSPLWIZ), the 5e multiclass table.

	With one casting class (FULL or HALF) every book keeps its class's own table, as before. With
	two or more, the slots of the combined caster level are shared between the books: every book
	casts up to the highest spell level its own classes reach (their own tables at their own
	levels); the slots of each spell level are split between the books by their caster levels
	(largest remainder; a tie goes to the book with fewer slots so far, then WIZARD), and slots
	above a book's highest level go to its highest level (5e casts lower spells from them)."""

	sizes = { "WIZARD": 9, "PRIEST": 7 }
	result = { book: [0] * size for book, size in sizes.items () }
	casters = [cls for cls in sorted (levels) if levels[cls] > 0 and casterKinds.get (cls, "*") in ("FULL", "HALF") and books.get (cls) in sizes]

	if len(casters) <= 1:
		# one caster (or none): its own table; other books (a pact book, say) as their own too
		for cls in sorted (levels):
			book = books.get (cls)
			if levels[cls] <= 0 or book not in sizes:
				continue
			own = ownSlots (cls, levels[cls])
			for i in range (min(len(own), sizes[book])):
				result[book][i] = max(result[book][i], own[i])
		return result

	# the highest spell level each book can cast and its share of the caster level
	maxLevel = { book: 0 for book in sizes }
	weight = { book: 0 for book in sizes }
	for cls in casters:
		book = books[cls]
		own = ownSlots (cls, levels[cls])
		for i in range (min(len(own), sizes[book])):
			if own[i] > 0:
				maxLevel[book] = max(maxLevel[book], i + 1)
		weight[book] += CasterLevel ({ cls: levels[cls] }, casterKinds)
	usable = [book for book in ("WIZARD", "PRIEST") if maxLevel[book] > 0 and weight[book] > 0]
	if not usable:
		return result

	slots = fullSlots (CasterLevel (levels, casterKinds))
	totalWeight = sum (weight[book] for book in usable)
	for spellLevel in range (1, len(slots) + 1):
		count = slots[spellLevel - 1]
		if count <= 0:
			continue
		shares = { book: count * weight[book] // totalWeight for book in usable }
		remainders = { book: count * weight[book] % totalWeight for book in usable }
		left = count - sum (shares.values ())
		order = sorted (usable, key = lambda book: (-remainders[book], sum (result[book]), book != "WIZARD"))
		for book in order[:left]:
			shares[book] += 1
		for book in usable:
			target = min(spellLevel, maxLevel[book])
			result[book][target - 1] += shares[book]
	return result
