# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# 5e levels and multiclassing (5erules.2da MULTICLASS_TOGETHER, MULTICLASS_XP_PERCENT,
# DUALCLASS_5E, CHARACTER_LEVEL_CAP, MULTICLASS_TRIPLE_CAP, XP_PER_LEVEL_ABOVE_20;
# fork/5e/README.md). Pure functions of their arguments, so the rules depend on game data only:
# Rules5e.py reads the switches and tables. The engine has the same formulas in
# core/Rules5e.cpp (FifthEditionRules::MulticlassXP, ...); keep them in step.

# the highest class level, and the last level of XPLEVEL.2DA (later ones are made unreachable)
MAX_CLASS_LEVEL = 20

class LevelRules:
	"""The level switches (FifthEditionRules in core/Rules5e.h; Rules5e.LevelRules () reads them):
	percent MULTICLASS_XP_PERCENT, cap CHARACTER_LEVEL_CAP (0 uncapped), tripleCap
	MULTICLASS_TRIPLE_CAP (0 derived from cap), above20 XP_PER_LEVEL_ABOVE_20 (0 for X(20) - X(19))."""

	def __init__ (self, percent = 75, cap = 20, tripleCap = 7, above20 = 0):
		self.percent = percent
		self.cap = cap
		self.tripleCap = tripleCap
		self.above20 = above20

	def CharacterLevelXP (self, xpTable, level):
		"""X(n): the XP of character level n, from an XPLEVEL.2DA row (xpTable[n-1]) up to 20,
		then a fixed step per level. 0 up to level 1; -1 when the row is too short."""

		if level <= 1:
			return 0
		if level <= MAX_CLASS_LEVEL:
			return xpTable[level - 1] if level <= len(xpTable) else -1
		if len(xpTable) < MAX_CLASS_LEVEL:
			return -1
		step = self.above20 if self.above20 > 0 else xpTable[MAX_CLASS_LEVEL - 1] - xpTable[MAX_CLASS_LEVEL - 2]
		return min(xpTable[MAX_CLASS_LEVEL - 1] + max(step, 0) * (level - MAX_CLASS_LEVEL), 2**31 - 1)

	def CharacterLevelAllowed (self, level):
		return self.cap <= 0 or level <= self.cap

	def MaxClassLevelOf (self, classCount):
		"""The highest level of each class: cap / classCount (10/10), tripleCap for three (7/7/7)."""

		classCount = max(1, classCount)
		if self.cap <= 0:
			return MAX_CLASS_LEVEL
		if classCount == 3 and self.tripleCap > 0:
			return min(self.tripleCap, MAX_CLASS_LEVEL)
		return min(self.cap // classCount, MAX_CLASS_LEVEL)

	def LevelUpXP (self, xpTable, level):
		"""The total XP of a character level reached by single level-ups; -1 above the cap."""

		if not self.CharacterLevelAllowed (level):
			return -1
		return self.CharacterLevelXP (xpTable, level)

	def MulticlassXP (self, xpTable, classCount, classLevel):
		"""The total XP an engine multiclass needs for every class to be at classLevel:
		ceil(percent / 100 * X(classCount * classLevel)), 0 for the first level, -1 above the caps."""

		classCount = max(1, classCount)
		if classLevel <= 1:
			return 0
		if classLevel > self.MaxClassLevelOf (classCount):
			return -1
		full = self.CharacterLevelXP (xpTable, classCount * classLevel)
		if full < 0:
			return -1
		return min((full * self.percent + 99) // 100, 2**31 - 1)

	def MulticlassLevelForXP (self, xpTable, classCount, xp):
		"""The class level every class of a multiclass reaches with this much XP (at least 1)."""

		level = 1
		while True:
			needed = self.MulticlassXP (xpTable, classCount, level + 1)
			if needed < 0 or xp < needed:
				return level
			level += 1

	def DualClassXP (self, xpTable, oldLevel, newLevel):
		"""The total XP for level newLevel of the new class after dual-classing at oldLevel:
		X(oldLevel + newLevel), -1 above the caps."""

		if newLevel > MAX_CLASS_LEVEL:
			return -1
		return self.LevelUpXP (xpTable, oldLevel + newLevel)

	def DualClassLevelForXP (self, xpTable, oldLevel, currentLevel, xp):
		"""The new class level this much XP gives, never less than currentLevel."""

		level = currentLevel
		while True:
			needed = self.DualClassXP (xpTable, oldLevel, level + 1)
			if needed < 0 or xp < needed:
				return level
			level += 1

	def IgnoresXPCap (self):
		return self.cap <= 0

def LevelHitPoints (die, maximum):
	"""The hit points of a hit point table row (sides, rolls, bonus) without rolling: the maximum,
	or the 5e average (die / 2 + 1 per die)."""

	sides, rolls, bonus = die
	if rolls <= 0 or sides <= 0:
		return bonus
	if maximum:
		return rolls * sides + bonus
	return rolls * (sides // 2 + 1) + bonus

def MulticlassHitPoints (gains, roll=None):
	"""Hit points (without constitution) for class levels gained: gains holds one (table, fromLevel,
	toLevel) per class, the first class first; table is the list of hit point table rows (row 0 is
	class level 1) or None for a class that gains nothing (the old class of a dual-class).
	Every level gives its average, except the very first character level (every class from 0):
	the first class's maximum. Other classes' first levels use their level 2 row (the average).
	roll (dice, sides, bonus), when given (LEVELUP_HP rolled), rolls the later levels instead."""

	firstCharacterLevel = all (gain[1] <= 0 for gain in gains)
	hp = 0
	for i, (table, fromLevel, toLevel) in enumerate (gains):
		if not table:
			continue
		for level in range (max(0, fromLevel), toLevel):
			maximum = firstCharacterLevel and i == 0 and level == 0
			row = 0 if maximum else min(max(level, 1), len(table) - 1)
			sides, rolls, bonus = table[row]
			if roll and not maximum and rolls > 0 and sides > 0:
				hp += max(1, roll (rolls, sides, bonus))
			else:
				hp += max(1, LevelHitPoints (table[row], maximum))
	return hp

def ConBonusLevels (classLevel, cap):
	"""The levels of one class with a constitution hit point bonus (Actor::RefreshHP adds it)."""

	return min(max(classLevel, 0), max(cap, 0))

def CharacterLevel (levels):
	"""The character level of a 5e multi- or dual-class: the sum of its class levels."""

	return sum (level for level in levels if level > 0)
