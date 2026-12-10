# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# 5e multiclassing (5erules.2da MULTICLASS_TOGETHER, MULTICLASS_XP_PERCENT, DUALCLASS_5E;
# fork/5e/README.md). Pure functions of their arguments, so the rules depend on game data only:
# the callers (LUCommon, DualClass) read the tables and switches. The engine has the same
# formulas in core/Rules5e.cpp (FifthEditionRules::MulticlassXP, ...); keep them in step.

# the highest character level (the sum of the class levels)
MAX_CHARACTER_LEVEL = 20

def CharacterLevelXP (xpTable, level):
	"""X(n): the XP of character level n, from an XPLEVEL.2DA row (xpTable[n-1]).
	0 up to level 1; -1 when the row has no such level."""

	if level <= 1:
		return 0
	if level > len(xpTable):
		return -1
	return xpTable[level - 1]

def MulticlassXP (xpTable, classCount, classLevel, percent):
	"""The total XP an engine multiclass needs for every class to be at classLevel:
	ceil(percent / 100 * X(classCount * classLevel)), 0 for the first level, -1 above
	MAX_CHARACTER_LEVEL or the table."""

	classCount = max(1, classCount)
	if classLevel <= 1:
		return 0
	characterLevel = classCount * classLevel
	if characterLevel > MAX_CHARACTER_LEVEL:
		return -1
	full = CharacterLevelXP (xpTable, characterLevel)
	if full < 0:
		return -1
	return (full * percent + 99) // 100

def MulticlassLevelForXP (xpTable, classCount, xp, percent):
	"""The class level every class of a multiclass reaches with this much XP (at least 1)."""

	level = 1
	while True:
		needed = MulticlassXP (xpTable, classCount, level + 1, percent)
		if needed < 0 or xp < needed:
			return level
		level += 1

def DualClassXP (xpTable, oldLevel, newLevel):
	"""The total XP for level newLevel of the new class after dual-classing at oldLevel:
	X(oldLevel + newLevel), -1 above MAX_CHARACTER_LEVEL or the table."""

	if oldLevel + newLevel > MAX_CHARACTER_LEVEL:
		return -1
	return CharacterLevelXP (xpTable, oldLevel + newLevel)

def DualClassLevelForXP (xpTable, oldLevel, currentLevel, xp):
	"""The new class level this much XP gives, never less than currentLevel."""

	level = currentLevel
	while True:
		needed = DualClassXP (xpTable, oldLevel, level + 1)
		if needed < 0 or xp < needed:
			return level
		level += 1

def LevelHitPoints (die, maximum):
	"""The hit points of a hit point table row (sides, rolls, bonus) without rolling: the maximum,
	or the 5e average (die / 2 + 1 per die)."""

	sides, rolls, bonus = die
	if rolls <= 0 or sides <= 0:
		return bonus
	if maximum:
		return rolls * sides + bonus
	return rolls * (sides // 2 + 1) + bonus

def MulticlassHitPoints (gains):
	"""Hit points (without constitution) for class levels gained: gains holds one (table, fromLevel,
	toLevel) per class, the first class first; table is the list of hit point table rows (row 0 is
	class level 1) or None for a class that gains nothing (the old class of a dual-class).
	Every level gives its average, except the very first character level (every class from 0):
	the first class's maximum. Other classes' first levels use their level 2 row (the average)."""

	firstCharacterLevel = all (gain[1] <= 0 for gain in gains)
	hp = 0
	for i, (table, fromLevel, toLevel) in enumerate (gains):
		if not table:
			continue
		for level in range (max(0, fromLevel), toLevel):
			maximum = firstCharacterLevel and i == 0 and level == 0
			row = 0 if maximum else min(max(level, 1), len(table) - 1)
			hp += max(1, LevelHitPoints (table[row], maximum))
	return hp

def CharacterLevel (levels):
	"""The character level of a 5e multi- or dual-class: the sum of its class levels."""

	return sum (level for level in levels if level > 0)
