# SPDX-FileCopyrightText: 2009 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# LUCommon.py - common functions related to leveling up

import GemRB
import GameCheck
import GUICommon
import CommonTables
import Multiclass5e
import Rules5e
from GUIDefines import *
from ie_stats import *
from ie_feats import *

def GetNextLevelExp (Level, Class):
	"""Returns the amount of XP required to gain the next level."""
	Row = CommonTables.NextLevel.GetRowIndex (Class)
	if Row == None:
		return 0
	if Level < CommonTables.NextLevel.GetColumnCount (Row):
		return CommonTables.NextLevel.GetValue (Row, Level, GTV_INT)

	# we could display the current level's max, but likely nobody cares
	# if you change it, check that all callers can handle it
	return 0

def Multiclass5eClasses (actor):
	"""The class IDs (in level stat order) of an engine multiclass that levels its classes together
	(5erules.2da MULTICLASS_TOGETHER), else None."""

	if not Rules5e.MulticlassTogether () or GameCheck.IsIWD2 () or GUICommon.IsNamelessOne (actor):
		return None
	Multi = GUICommon.IsMultiClassed (actor, 1)
	if Multi[0] < 2:
		return None
	return list(Multi[1:Multi[0] + 1])

def DualClass5eLevels (actor):
	"""(old class name, old class level, new class level) of a dual-class under the 5e rules
	(5erules.2da DUALCLASS_5E), else None."""

	if not Rules5e.DualClass5e () or GameCheck.IsIWD2 () or not GUICommon.IsDualClassed (actor):
		return None
	Dual = GUICommon.IsDualClassedDetailed (actor)
	if GUICommon.IsDualSwap (actor):
		OldStat, NewStat = IE_LEVEL, IE_LEVEL2
	else:
		OldStat, NewStat = IE_LEVEL2, IE_LEVEL
	return Dual[1], GemRB.GetPlayerStat (actor, OldStat), GemRB.GetPlayerStat (actor, NewStat)

def NextLevelExp5e (actor, LevelDiff = None):
	"""The XP the next level-up of a 5e multi- or dual-class needs (0 at the level cap), counting
	LevelDiff levels as already taken; None for other characters."""

	LevelDiff = LevelDiff or [0, 0, 0]
	Classes = Multiclass5eClasses (actor)
	if Classes:
		Levels = [GemRB.GetPlayerStat (actor, stat) for stat in (IE_LEVEL, IE_LEVEL2, IE_LEVEL3)]
		Level = min(Levels[i] + LevelDiff[i] for i in range(len(Classes)))
		Table = Rules5e.XPTable (GUICommon.GetClassRowName (Classes[0], "class"))
		return max(0, Rules5e.LevelRules ().MulticlassXP (Table, len(Classes), Level + 1))
	Dual = DualClass5eLevels (actor)
	if Dual:
		OldClass, OldLevel, NewLevel = Dual
		return max(0, Rules5e.LevelRules ().DualClassXP (Rules5e.XPTable (OldClass), OldLevel, NewLevel + LevelDiff[0] + 1))
	return None

def GetNextLevels (actor, Classes):
	"""Returns the next level the PC will attain based on current XP"""

	Level = [0]*3

	# Used only for TNO, all other games divide XP/Number of classes
	XPStat = [IE_XP, IE_XP_MAGE, IE_XP_THIEF]

	# Dual class character only care about the first class
	# However the inactive class is needed to handle reactivation
	if GUICommon.IsDualClassed (actor):
		NumClasses = 1
		if GUICommon.IsDualSwap(actor):
			Level[1] = GemRB.GetPlayerStat (actor, IE_LEVEL)
		else:
			Level[1] = GemRB.GetPlayerStat (actor, IE_LEVEL2)
	else:
		if GUICommon.IsNamelessOne (actor):
			# no guaranteed class-getting order
			NumClasses = 3
		else:
			NumClasses = len([x for x in Classes if x > 0])

	# 5erules.2da: 5e multi- and dual-classes level by the total XP (Multiclass5e.py)
	XP = GemRB.GetPlayerStat (actor, IE_XP)
	Multi5e = Multiclass5eClasses (actor)
	if Multi5e:
		Table = Rules5e.XPTable (GUICommon.GetClassRowName (Multi5e[0], "class"))
		Target = Rules5e.LevelRules ().MulticlassLevelForXP (Table, len(Multi5e), XP)
		LevelStats = [IE_LEVEL, IE_LEVEL2, IE_LEVEL3]
		# every class to the same level (never down)
		for i in range(len(Multi5e)):
			Level[i] = max(Target, GemRB.GetPlayerStat (actor, LevelStats[i]))
		return Level
	Dual5e = DualClass5eLevels (actor)
	if Dual5e:
		OldClass, OldLevel, NewLevel = Dual5e
		Level[0] = Rules5e.LevelRules ().DualClassLevelForXP (Rules5e.XPTable (OldClass), OldLevel, NewLevel, XP)
		return Level

	for i in range(NumClasses):
		# Get the next level we will use to look up new stats from the 2da tables
		if GUICommon.IsNamelessOne(actor):
			#TNO is the only character in all games that tracks individual XP stats
			Level[i] = GetNextLevelFromExp (GemRB.GetPlayerStat (actor, XPStat[i]), Classes[i])
		else:
			# In all other cases, XP cut exactly by number of classes
			Level[i] = GetNextLevelFromExp (GemRB.GetPlayerStat (actor, IE_XP) // NumClasses, Classes[i])

	return Level

def GetLevelDiff (actor, Level):
	"""Calculate the number of new levels based on current levels"""

	LevelDiff = [0]*3
	LevelStat = [IE_LEVEL, IE_LEVEL2, IE_LEVEL3]

	# Dual Swap: since dual class characters are based on mc combinations
	# the level stat used by the 'new' class must be the one that
	# matches the multiclass combo. EG a Fighter that duals to a Mage
	# will now advance the IE_LEVEL2 stat since he will be FIGHTER_MAGE

	if (GUICommon.IsDualSwap(actor)):
		LevelStat = [IE_LEVEL2, IE_LEVEL, IE_LEVEL3]

	for i in range(len(Level)):
		LevelDiff[i] = max(0, Level[i] - GemRB.GetPlayerStat (actor, LevelStat[i]))

	return LevelDiff

def CanLevelUp(actor):
	"""Returns true if the actor can level up."""
	
	if GameCheck.IsGemRBDemo ():
		return False

	# get our class and placements for Multi'd and Dual'd characters
	Class = GUICommon.GetClassRowName (actor)
	Multi = GUICommon.IsMultiClassed (actor, 1)
	Dual = GUICommon.IsDualClassedDetailed (actor)

	if Class == "":
		return 0

	# get all the levels and overall xp here
	xp = GemRB.GetPlayerStat (actor, IE_XP)
	Levels = [GemRB.GetPlayerStat (actor, IE_LEVEL), GemRB.GetPlayerStat (actor, IE_LEVEL2),\
		GemRB.GetPlayerStat (actor, IE_LEVEL3)]

	if GemRB.GetPlayerStat(actor, IE_LEVELDRAIN)>0:
		return False

	# 5erules.2da PER_CLASS_LEVELS: X(character level + 1), any class that can take it
	import PerClassLevelUp
	if PerClassLevelUp.Eligible (actor):
		return PerClassLevelUp.CanLevelUp (actor)

	if GameCheck.IsIWD2():
		import GUIREC
		levelsum = GemRB.GetPlayerStat (actor, IE_CLASSLEVELSUM)
		nextXP = GUIREC.GetNextLevelExp (levelsum, GUIREC.GetECL (actor))
		return nextXP <= xp

	# hardcoded special case to handle TNO, who is usually a single class 
	# but with three separate Levels/XP values and the ability to switch between them
	# it returns the active class if true
	SwitcherClass = GUICommon.NamelessOneClass(actor) 
	if SwitcherClass:
		xp = { "FIGHTER" : GemRB.GetPlayerStat (actor, IE_XP), "MAGE" : GemRB.GetPlayerStat (actor, IE_XP_MAGE), "THIEF" : GemRB.GetPlayerStat (actor, IE_XP_THIEF) }
		lvls = { "FIGHTER" : Levels[0] , "MAGE": Levels[1], "THIEF": Levels [2] }

		tmpNext = GetNextLevelExp (lvls[SwitcherClass], SwitcherClass)
		if (tmpNext != 0 or lvls[SwitcherClass] == 0) and tmpNext <= xp[SwitcherClass]:
			return True
		#ignore the rest of this function, to avoid false positives
		#other classes can only be achieved by hacking the game somehow
		return False

	# 5erules.2da: 5e multi- and dual-classes level by the total XP (Multiclass5e.py)
	Next5e = NextLevelExp5e (actor)
	if Next5e is not None:
		return Next5e > 0 and Next5e <= xp

	if Multi[0] > 1: # multiclassed
		xp = xp // Multi[0] # divide the xp evenly between the classes
		for i in range (Multi[0]):
			# if any class can level, return 1
			TmpClassName = GUICommon.GetClassRowName (Multi[i+1], "class")
			tmpNext = GetNextLevelExp (Levels[i], TmpClassName)
			if (tmpNext != 0 or Levels[i] == 0) and tmpNext <= xp:
				return True

		# didn't find a class that could level
		return False
	elif Dual[0] > 0: # dual classed
		# get the class we can level
		Class = Dual[2]
		if GUICommon.IsDualSwap(actor):
			Levels = [Levels[1], Levels[0], Levels[2]]

	# check the class that can be level (single or dual)
	tmpNext = GetNextLevelExp (Levels[0], Class)
	return ((tmpNext != 0 or Levels[0] == 0) and tmpNext <= xp)

# expects a list of character levels of all classes
# returns sparse list of class ids (of same length)
def GetAllClasses (Levels):
	Class = [0]*len(Levels)
	for c in range(len(Levels)):
		if Levels[c] > 0:
			# level stats are implicitly keyed by class id
			Class[c] = c + 1
	return Class

# internal shared function for the various Setup* stat updaters
def _SetupLevels (pc, Level, offset=0, noclass=0):
	#storing levels as an array makes them easier to deal with
	if not Level:
		Levels = [IE_LEVEL, IE_LEVEL2, IE_LEVEL3]
		if GameCheck.IsIWD2():
			import IDLUCommon
			Levels = IDLUCommon.Levels
		Levels = [ GemRB.GetPlayerStat (pc, l)+offset for l in Levels ]
	else:
		Levels = []
		for level in Level:
			Levels.append (level+offset)

	if noclass:
		return Levels, -1, -1

	# adjust the class for multi/dual chars
	Class = [GemRB.GetPlayerStat (pc, IE_CLASS)]
	Multi = GUICommon.IsMultiClassed (pc, 1)
	Dual = GUICommon.IsDualClassedDetailed (pc)
	NumClasses = 1
	if Multi[0]>1: #get each of the multi-classes
		NumClasses = Multi[0]
		Class = [Multi[1], Multi[2], Multi[3]]
	elif Dual[0]: #only worry about the newer class
		if Dual[0] == 3:
			Class = [CommonTables.KitList.GetValue (Dual[5], "CLASS", GTV_INT)]
		else:
			Class = [CommonTables.ClassText.GetValue (Dual[2], "CLASSID", GTV_INT)]
		#assume Level is correct if passed
		if GUICommon.IsDualSwap(pc) and not Level:
			Levels = [Levels[1], Levels[0], Levels[2]]
	elif GameCheck.IsIWD2():
		Class = GetAllClasses (Levels)

	return Levels, NumClasses, Class

def SetupSavingThrows (pc, Level=None):
	"""Updates an actors saving throws based upon level.

	Level should contain the actors current level.
	If Level is None, it is filled with the actors current level."""

	Levels, NumClasses, Class = _SetupLevels (pc, Level, -1)
	if NumClasses > len(Levels):
		return

	#see if we can add racial bonuses to saves
	RaceName = GUICommon.GetRaceRowName (pc)
	RaceSaveTableName = CommonTables.RaceData.GetValue (RaceName, "SAVE", GTV_STR)
	RaceSaveTable = None
	if RaceSaveTableName != "-1" and RaceSaveTableName != "*":
		Con = GemRB.GetPlayerStat (pc, IE_CON, 1)-1
		RaceSaveTable = GemRB.LoadTable (RaceSaveTableName)
		if Con >= RaceSaveTable.GetColumnCount ():
			Con = RaceSaveTable.GetColumnCount () - 1

	#preload our tables to limit multi-classed lookups
	SaveTables = []
	ClassBonus = 0
	for i in range (NumClasses):
		RowName = GUICommon.GetClassRowName (Class[i], "class")
		SaveName = CommonTables.Classes.GetValue (RowName, "SAVE", GTV_STR)
		SaveTables.append (GemRB.LoadTable (SaveName) )
		#use numeric value
		ClassBonus += CommonTables.ClassSkills.GetValue (RowName, "SAVEBONUS", GTV_INT)

	if not len (SaveTables):
		return

	#make sure to limit the levels to the table allowable
	MaxLevel = SaveTables[0].GetColumnCount ()-1
	for i in range (len(Levels)):
		if Levels[i] > MaxLevel:
			Levels[i] = MaxLevel

	#save the saves
	for row in range (5):
		CurrentSave = GemRB.GetPlayerStat(pc, IE_SAVEVSDEATH+i, 1)
		for i in range (NumClasses):
			#loop through each class and update the save value if we have
			#a better save
			TmpSave = SaveTables[i].GetValue (row, Levels[i], GTV_INT)
			if TmpSave and (TmpSave < CurrentSave or i == 0):
				CurrentSave = TmpSave

		#add racial bonuses if applicable (small pc's)
		if RaceSaveTable:
			CurrentSave -= RaceSaveTable.GetValue (row, Con, GTV_INT)

		#add class bonuses if applicable (paladin)
		CurrentSave -= ClassBonus
		GemRB.SetPlayerStat (pc, IE_SAVEVSDEATH+row, CurrentSave)
	return

def GetNextLevelFromExp (XP, Class):
	"""Gets the next level based on current experience."""

	ClassName = GUICommon.GetClassRowName (Class, "class")
	Row = CommonTables.NextLevel.GetRowIndex (ClassName)
	NLNumCols = CommonTables.NextLevel.GetColumnCount()
	for i in range(1, NLNumCols):
		if XP < CommonTables.NextLevel.GetValue (Row, i):
			return i
	# fix hacked characters that have more xp than the xp cap
	return NLNumCols

def SetupThaco (pc, Level=None):
	"""Updates an actors THAC0 based upon level.

	Level should contain the actors current level.
	If Level is None it is filled with the actors current level."""

	Levels, NumClasses, Class = _SetupLevels (pc, Level, -1)
	if NumClasses > len(Levels):
		return

	#get some basic values
	ThacoTable = GemRB.LoadTable ("THAC0")

	#make sure to limit the levels to the table allowable
	MaxLevel = ThacoTable.GetColumnCount ()-1
	for i in range (len(Levels)):
		if Levels[i] > MaxLevel:
			Levels[i] = MaxLevel

	# 5erules.2da: 5e multi- and dual-classes use the character level (the sum of the class levels,
	# old and new for a dual-class), as proficiency follows it
	if Multiclass5eClasses (pc) or DualClass5eLevels (pc):
		CharacterLevel = Multiclass5e.CharacterLevel ([level + 1 for level in Levels])
		Levels = [min(CharacterLevel, MaxLevel + 1) - 1] * len(Levels)

	CurrentThaco = GemRB.GetPlayerStat (pc, IE_TOHIT, 1)
	NewThaco = 0
	for i in range (NumClasses):
		#loop through each class and update the save value if we have
		#a better thac0
		ClassName = GUICommon.GetClassRowName (Class[i], "class")
		TmpThaco = ThacoTable.GetValue (ClassName, str(Levels[i] + 1), GTV_INT)
		if TmpThaco < CurrentThaco:
			NewThaco = 1
			CurrentThaco = TmpThaco

	#only update if we have a better thac0
	if NewThaco:
		GemRB.SetPlayerStat (pc, IE_TOHIT, CurrentThaco)
	return

def SetupLore (pc, LevelDiff=None):
	"""Updates an actors lore based upon level.

	Level should contain the actors current level.
	LevelDiff should contain the change in levels.
	Level and LevelDiff must be of the same length.
	If either are None, they are filled with the actors current level."""

	LevelDiffs, NumClasses, Class = _SetupLevels (pc, LevelDiff)
	if NumClasses > len(LevelDiffs):
		return

	#get some basic values
	LoreTable = GemRB.LoadTable ("lore")

	#loop through each class and update the lore value if we have
	CurrentLore = GemRB.GetPlayerStat (pc, IE_LORE, 1)
	for i in range (NumClasses):
		#correct unlisted progressions
		ClassName = GUICommon.GetClassRowName (Class[i], "class")
		if ClassName == "SORCERER":
			ClassName = "MAGE"
		elif ClassName == "MONK": #monks have a rate of 1, so this is arbitrary
			ClassName = "CLERIC"

		#add the lore from this class to the total lore
		TmpLore = LevelDiffs[i] * LoreTable.GetValue (ClassName, "RATE", GTV_INT)
		if TmpLore:
			CurrentLore += TmpLore

	#update our lore value
	GemRB.SetPlayerStat (pc, IE_LORE, CurrentLore)
	return

def SetupHP (pc, Level=None, LevelDiff=None):
	"""Updates an actors hp based upon level.

	Level should contain the actors current level.
	LevelDiff should contain the change in levels.
	Level and LevelDiff must be of the same length.
	If either are None, they are filled with the actors current level."""

	Levels, NumClasses, Class = _SetupLevels (pc, Level, noclass=1)
	LevelDiffs, NumClasses, Class = _SetupLevels (pc, LevelDiff, noclass=1)
	if len (Levels) != len (LevelDiffs):
		return

	#adjust the class for multi/dual chars
	Class = [GemRB.GetPlayerStat (pc, IE_CLASS)]
	Multi = GUICommon.IsMultiClassed (pc, 1)
	Dual = GUICommon.IsDualClassedDetailed (pc)
	NumClasses = 1
	if Multi[0]>1: #get each of the multi-classes
		NumClasses = Multi[0]
		Class = [Multi[1], Multi[2], Multi[3]]
	elif Dual[0]: #only worry about the newer class
		#we only get the hp bonus if the old class is reactivated
		#(5erules.2da DUALCLASS_5E: every new class level counts)
		if (Levels[0]<=Levels[1]) and not DualClass5eLevels (pc):
			return
		if Dual[0] == 3:
			Class = [CommonTables.KitList.GetValue (Dual[5], "CLASS", GTV_INT)]
		else:
			Class = [CommonTables.ClassText.GetValue (Dual[2], "CLASSID", GTV_INT)]
		#if Level and LevelDiff are passed, we assume it is correct
		if GUICommon.IsDualSwap(pc) and not Level and not LevelDiff:
			LevelDiffs = [LevelDiffs[1], LevelDiffs[0], LevelDiffs[2]]
	elif GameCheck.IsIWD2():
		Class = GetAllClasses (Levels)
	if NumClasses>len(Levels):
		return

	#get the correct hp for barbarians
	Kit = GUICommon.GetKitIndex (pc)
	KitName = GUICommon.GetKitRowName (pc, True, Kit)
	ClassName = None
	if Kit and not Dual[0] and Multi[0]<2:
		if CommonTables.Classes.GetRowIndex (KitName) != None:
			ClassName = KitName

	# determine the minimum hp roll
	ConBonTable = GemRB.LoadTable ("hpconbon")
	MinRoll = ConBonTable.GetValue (GemRB.GetPlayerStat (pc, IE_CON)-1, 2) # MIN_ROLL column

	# 5erules.2da: 5e multi- and dual-classes add up every class level's hit points (Multiclass5e.py)
	Gains5e = None
	if Multiclass5eClasses (pc) or DualClass5eLevels (pc):
		Gains5e = []
	elif Rules5e.Switch ("HIT_DICE") and NumClasses == 1 and not Dual[0] and not GameCheck.IsIWD2():
		# 5erules.2da HIT_DICE: a single class's 5e hit dice too (the first level's maximum)
		Gains5e = []

	#loop through each class and update the hp
	OldHP = GemRB.GetPlayerStat (pc, IE_MAXHITPOINTS, 1)
	CurrentHP = 0
	Divisor = float (NumClasses)
	if GameCheck.IsIWD2():
		# hack around so we can reuse more of the main loop
		NumClasses = len(Levels)
		Divisor = 1.0

	for i in range (NumClasses):
		if GameCheck.IsIWD2() and not Class[i]:
			continue

		#check this classes hp table for any gain
		# ees actually provide separate mc and kit tables
		# the mc ones are unused and the same per-class method is used as before
		# so we only need check additionally for kits
		# ... and make sure the kit is for the currently inspected class
		HPClassTable = GemRB.LoadTable ("hpclass", False, True)
		KitRow = CommonTables.KitList.FindValue ("ROWNAME", KitName)
		if GameCheck.IsAnyEE () and Kit and CommonTables.KitList.GetValue (str(KitRow), "CLASS", GTV_INT) == Class[i]:
			# hpclass has a useless default, so we can't check if a row was found easily
			ClassName = KitName
		if not ClassName or NumClasses > 1:
			ClassName = GUICommon.GetClassRowName (Class[i], "class")
		HPTable = HPClassTable.GetValue (ClassName, "TABLE")
		HPTable = GemRB.LoadTable (HPTable)

		#make sure we are within table ranges
		MaxLevel = HPTable.GetRowCount()-1
		LowLevel = Levels[i]-LevelDiffs[i]
		HiLevel = Levels[i]
		if LowLevel >= HiLevel:
			continue
		if LowLevel < 0:
			LowLevel = 0
		elif LowLevel > MaxLevel:
			LowLevel = MaxLevel
		if HiLevel < 0:
			HiLevel = 0
		elif HiLevel > MaxLevel:
			HiLevel = MaxLevel

		if Gains5e is not None:
			Rows = [(HPTable.GetValue (row, 0), HPTable.GetValue (row, 1), HPTable.GetValue (row, 2)) for row in range (MaxLevel + 1)]
			Gains5e.append ((Rows, LowLevel, HiLevel))
			continue

		#add all the hp for the given level
		#we use ceil to ensure each class gets hp
		for level in range(LowLevel, HiLevel):
			sides = HPTable.GetValue (level, 0)
			rolls = HPTable.GetValue (level, 1)
			bonus = HPTable.GetValue (level, 2)

			# we only do a roll on core difficulty or higher
			# and if maximum HP rolls (bg2 and later) are disabled
			# and/or if it is bg1 chargen (I guess too many testers got annoyed)
			# BUT when we do roll, constitution gives a kind of a luck bonus to the roll
			if rolls:
				if GemRB.GetVar ("Difficulty Level") >= 3 and not GemRB.GetVar ("Maximum HP") \
				and not (GameCheck.IsBG1() and LowLevel == 0) and MinRoll < sides:
					if MinRoll > 1:
						roll = GemRB.Roll (rolls, sides, bonus)
						if roll-bonus < MinRoll:
							roll = MinRoll + bonus
						AddedHP = int (roll / Divisor + 0.5)
					else:
						AddedHP = int (GemRB.Roll (rolls, sides, bonus) / Divisor + 0.5)
				else:
					AddedHP = int ((rolls * sides + bonus) / Divisor + 0.5)
			else:
				AddedHP = int (bonus / Divisor + 0.5)
			# ensure atleast 1hp is given
			# this is safe for inactive dualclass levels too (handled above)
			if AddedHP == 0:
				AddedHP = 1
			CurrentHP += AddedHP

	if Gains5e is not None:
		if Dual[0]:
			# the old class's levels: no hit points, but not the first character level either
			Gains5e.append ((None, Levels[1], Levels[1]))
		# LEVELUP_HP (a host option): the later levels rolled with the game's dice, else their average
		Roll = None
		if Rules5e.Switch ("LEVELUP_HP"):
			Roll = GemRB.Roll
		CurrentHP = Multiclass5e.MulticlassHitPoints (Gains5e, Roll)

	#update our hp values
	GemRB.SetPlayerStat (pc, IE_MAXHITPOINTS, CurrentHP+OldHP)
	GemRB.SetPlayerStat (pc, IE_HITPOINTS, CurrentHP + GemRB.GetPlayerStat (pc, IE_HITPOINTS))
	return

def ApplyFeats(MyChar):
	#don't mess with feats outside of IWD2
	if not GameCheck.IsIWD2():
		return

	import IDLUCommon
	IDLUCommon.LearnFeatInnates (MyChar, MyChar < 1000, False) # did we get passed a global id?
