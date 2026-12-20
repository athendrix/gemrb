# Optional D&D 5e rules

This fork can play by some D&D 5e rules natively, for the BG5e mod (`baldurs-gate-5e`, see its
`docs/rules-spec.md`). **Everything is opt-in and enabled by game data.** Without the tables
below, GemRB plays every game exactly as before.

The engine reads the tables once, when a game is created or loaded, and keeps them with the game
(`Game::rules5e`, `core/Rules5e.h`). All peers of a game therefore play by the same rules. The GUI
scripts read the same tables through `GUIScripts/Rules5e.py`.

Sample tables are in [`override/`](override). The mod installs them into the game's `override`
folder (with WeiDU `COPY`), like any other table.

## Tables

### `5erules.2da`: the switches

One row per switch, one `VALUE` column. A missing table or row means off (`0`, or `-1` for the
spell states). Unknown rows are logged and ignored.

| Row | Value | Effect | Where |
|---|---|---|---|
| `SAVES` | 0/1 | 5e saving throws (below). | engine |
| `CON_BONUS_LEVEL` | level, 0 = off | The constitution hit point bonus applies through this level. It replaces the `CONBONLVL` column of `classes.2da` (9 or 10 in BG2) for every class. `20` gives the 5e rule. | engine |
| `NO_SPECIALIST_SLOT` | 0/1 | Specialist wizards get no extra spell slot per spell level, at character creation or level up. Sorcerer kits (Dragon Disciple) keep theirs, since `MXSPLDD` offsets it. | GUI |
| `NO_OPPOSITION` | 0/1 | Specialist wizards can learn spells of their opposition schools. Their own school no longer gets +15% (and others −15%) on the learn roll. | GUI + engine |
| `CLASS_BOOKTYPES` | 0/1 | The `BOOKTYPE` column of `5eclass.2da` replaces the one of `clskills.2da`: any class can cast spontaneously. | engine + GUI |
| `PREPARED_PRIESTS` | 0/1 | Spontaneous priest books (`BOOKTYPE` 3) choose their spells at level up (and at character creation) instead of knowing the whole priest list. The number to choose comes from the class's `KNOWN` table. | GUI |
| `SPONTANEOUS_SCROLLS` | 0/1 | Spontaneous arcane casters (any class with a `MAGESPELL` table) can learn spells from scrolls, as 5e wizards copy spells into their book. The scroll's spell becomes a known spell they can cast. | GUI |
| `PER_CLASS_LEVELS` | 0/1 | Single-classed characters choose the class of every level-up: true 5e multiclassing (below). | GUI + engine |
| `MULTICLASS_TOGETHER` | 0/1 | Engine multiclasses level all their classes together, from the total XP (below). | GUI + engine |
| `MULTICLASS_XP_PERCENT` | percent, default 75 | The share of a character level's XP that a `MULTICLASS_TOGETHER` level-up costs. A missing row or a value ≤ 0 means 75. | GUI |
| `DUALCLASS_5E` | 0/1 | Dual-classing takes levels in a new class: thresholds of the total level, no lockout of the old class (below). | GUI + engine |
| `CHARACTER_LEVEL_CAP` | level, default 20; 0 = uncapped | The highest character level (sum of the class levels) of 5e multi-, dual- and per-class characters: 10/10 at 20 for multiclasses. `0` lifts it (each class up to 20: 20/20/20 is level 60) and also ignores `XPCAP.2DA`. | GUI + engine |
| `MULTICLASS_TRIPLE_CAP` | level, default 7; 0 = derived | The class level cap of three-class multiclasses: 7/7/7 (character level 21) is a deliberate bonus over 20. `0` derives it from `CHARACTER_LEVEL_CAP` (6/6/6). | GUI |
| `XP_PER_LEVEL_ABOVE_20` | XP, default 0 = X(20) − X(19) | The XP of each character level above 20, which `XPLEVEL.2DA` makes unreachable on purpose (1,000,000 with the mod's table). | GUI + engine |
| `ADV_ATTACK` | spell state | The actor's attack rolls have advantage. | engine |
| `DISADV_ATTACK` | spell state | The actor's attack rolls have disadvantage. | engine |
| `ADV_AGAINST` | spell state | Attack rolls against the actor have advantage (for example a restrained target). | engine |
| `DISADV_AGAINST` | spell state | Attack rolls against the actor have disadvantage (for example a dodging target). | engine |
| `ADV_SAVE` | spell state | The actor's saving throws have advantage. Needs `SAVES`. | engine |
| `DISADV_SAVE` | spell state | The actor's saving throws have disadvantage. Needs `SAVES`. | engine |
| `ADV_SAVE_SPELL` ... `ADV_SAVE_POLY` | spell state | Advantage on one engine save type only (`SPELL`, `BREATH`, `DEATH`, `WANDS`, `POLY`): a dwarf's `ADV_SAVE_DEATH` is advantage against poison. | engine |
| `DISADV_SAVE_SPELL` ... `DISADV_SAVE_POLY` | spell state | Disadvantage on one save type. | engine |
| `CONDITION_ADVANTAGE` | 0/1 | Conditions give attack advantage (below): blinded attackers have disadvantage, attacks against blinded, helpless or sleeping targets advantage, unseen attackers advantage, ranged attacks with a hostile at hand (5 ft) disadvantage. | engine |
| `ACTION_ECONOMY` | 0/1 | Bonus actions and reactions (below); needed by the rows after it. | engine |
| `OFFHAND_BONUS_ACTION` | 0/1 | The off-hand attack is the bonus action, not one of the round's attacks. | engine |
| `CONCENTRATION` | 0/1 | One concentration spell (`CONC` in `5espells.2da`) at a time, broken by damage. | engine |
| `UPCASTING` | 0/1 | Spells cast from a higher slot scale by their `UPDICE`/`UPREPEAT`; memorising (prepared) casters cast a memorised spell from any ready slot of its level or higher (2024). | engine + GUI |
| `FREE_PREPARATION` | 0/1 | Needs `UPCASTING`. Prepared casters (wizard and priest books that aren't spontaneous, party members) swap their prepared spells at any time for free; slots are a pool per level ("Free preparation" below). | engine + GUI |
| `DISPEL_5E` | 0/1 | Dispel Magic by slot level and an ability check, ending `DISPEL` spells too ("5e Dispel Magic" below). | engine |
| `ONE_SLOTTED_SPELL` | 0/1, host option | One spell that uses a slot (level 1+) per round, the 2024 rule. Cantrips, innate abilities and reactions are free. | engine |
| `OPPORTUNITY_ATTACKS` | 0/1, host option | Leaving a hostile's melee reach provokes an attack (its reaction). | engine |
| `TURN_BASED` | 0/1, host option | Fights are played in turns ("Turn-based mode" below); off: real time as always. The host can switch it during the game (between turns). | engine + GUI |
| `TURN_TIMEOUT` | 0 (none), 30, 60 or 120 seconds; host option | With `TURN_BASED`: a player's turn ends by itself after this long (simulation ticks). A missing row is 0. | engine |
| `ABILITY_SCORES` | 0 rolled, 1 point buy, 2 standard array; host option | How characters get their scores ("Character creation" below); a session's server checks it. | GUI + engine |
| `LEVELUP_HP` | 0 average, 1 rolled; host option | With `HIT_DICE`: each level after the first gets the die's average (die / 2 + 1) or a roll of the simulation's dice. | GUI + engine |
| `HIT_DICE` | 0/1 | The `HP*` tables are the classes' real hit dice (`SIDES` the die, `ROLLS` 1, the first level its maximum): single classes too go through the multiclass hit point rule, which then follows `LEVELUP_HP`. | GUI + engine |
| `FEAT_MARKER` | spell state | Each feat or Ability Score Improvement taken leaves an effect setting it, with the feat as its source: a repeatable feat is counted by them. | engine |
| `ABILITY_CAP` | score, default 20 | The highest score a background or feat raises an ability to. | engine |

The rows marked *host option* (and `CHARACTER_LEVEL_CAP`, `XP_PER_LEVEL_ABOVE_20`,
`MULTICLASS_XP_PERCENT`) are only the defaults: the host chooses them once at a new game (the
Valhalla lobby, `ValhallaStart.py`, or the single-player new game, `bg2/Start2.py`, both through
`GameOptions5e.py`). The game keeps them (`Game::options5e`, saved in the sidecar and hashed) and
the rules read the game's values. `GemRB.SetGameOption5e` changes one later: a host-only command
(`GameOption5e`).

Spell states are `SPLSTATE.IDS` values (the mod appends its own states and writes the numbers
into this table at install time). They are set with opcode 328 (Set spell state), so any spell,
item or script can grant them. Advantage and disadvantage cancel each other, however many
sources there are, as in 5e.

### `5eclass.2da`: class data

Rows are class names from `CLASS.IDS` (`MAGE`, `FIGHTER_MAGE`, ...), or class numbers. The
default value (second line) must be `*`. Multiclasses need their own rows, and the save
proficiencies use the first class (the mod's `ClassFeatures.SaveProficiencies` already lists
them).

| Column | Values | Used for |
|---|---|---|
| `BOOKTYPE` | `*`, or as in `clskills.2da`: 1 memorize, 2 spontaneous arcane, 3 spontaneous priest | With `CLASS_BOOKTYPES`. A class has one spontaneous book: for Cleric/Mage, only one of the two can be spontaneous. |
| `CASTING` | `STR`, `DEX`, `CON`, `INT`, `WIS`, `CHA` or `*` | The spellcasting ability of the class: the spell save DC of its casters. |
| `SAVES` | Comma separated engine save types: `SPELL`, `BREATH`, `DEATH`, `WANDS`, `POLY` | The class's proficient saves. |
| `PREREQ` | `*`, or alternatives separated by `\|`, each minimums joined by `+`: `INT13`, `STR13\|DEX13`, `DEX13+WIS13` | With `PER_CLASS_LEVELS`: taking a new class needs the `PREREQ` of every class the character has and of the new one (2024 multiclassing). |
| `CASTER` | `FULL`, `HALF`, `PACT` or `*` | With `PER_CLASS_LEVELS`: how the class counts for the shared spell slots. Without the column, classes with a spell book count as full casters. |
| `KNOWN` | a 2DA name or `*` | The spells to choose when levelling up (rows: class level, columns: spell level, values: total spells of that level). Used for spontaneous casters at level up, and for prepared priests. `*` keeps the engine's tables (`SPLSRCKN` for sorcerers, `SPLWIZKN`, `SPLBRDKN`, the slot table for priests). |

### `5esavedc.2da`: DCs without a caster

Rows `0`–`9` (spell level), column `DC`. The save DC of effects whose caster has no `CASTING`
ability: traps, items, monsters, scripts. The default (without the table) is the sample:
12 13 14 15 16 17 18 18 19 19, the DC of a typical 5e caster of the level that casts that spell
(8 + proficiency + 4 or 5).

### `5espells.2da`: the 5e rules of spells

Rows are SPL resrefs; a spell without a row is an ordinary action. Columns:

| Column | Values | Used for |
|---|---|---|
| `ACTION` | `A` (action, default), `B` bonus action, `R` reaction | With `ACTION_ECONOMY`. |
| `TRIGGER` | `HIT`, `DAMAGED`, `SPELL` | What fires a reaction spell: being hit by an attack (Shield), being damaged by a creature (Hellish Rebuke: cast at it), an enemy in sight starting to cast (Counterspell: its spell fails). |
| `HITAC` | AC bonus | A `HIT` reaction's AC bonus: the hit is checked again with it. |
| `CONC` | 0/1 | A concentration spell. |
| `ATTACK` | `MELEE`, `RANGED` or `*` | A spell attack roll against an actor target: d20 + proficiency + casting ability modifier against AC (`20 − AC`); a natural 20 doubles the damage dice, a natural 1 misses; a miss carries no effects. Use it on spells without a save. |
| `UPDICE` | `XdY` or `*` | Per slot level above the spell's: X more dice on its damage (opcode 12) and healing (opcode 17) effects. |
| `UPREPEAT` | count | Per slot level above: its effects once more each (one more missile). |
| `LEVEL` | 0 or 1–9 | The spell's 5e level when it isn't the one in its name (`SPWI306` Hold Person: 2): the class lists (`Spellbook.GetMageSpells`, `GetLearnablePriestSpells`, the server's `SessionRules` and `CommandSpells` list checks) offer it at that level. The installer moves the spell file's own level too. |
| `REMOVED` | 0/1 | Left out of the class lists, character creation, level-up and scroll learning (rules-spec 6.7: Spell Turning, the breach chain); creatures that have it still cast it. |
| `DISPEL` | 0/1 | With `DISPEL_5E`: a 5e dispel ends the spell's timed effects even where the file makes them undispellable (Spell Turning, the Globes, Spell Trap). The mod sets it on every player spell (5e Dispel Magic ends any spell); items and innate abilities have no row and keep the file's flags. |
| `UPCAST` | 0/1 | The upcast window is offered without upcast dice: Dispel Magic and Remove Magic (their level counts, `DISPEL_5E`). `Upcast5e` refuses a spell whose row neither grows (`UPDICE`, `UPREPEAT`) nor has `UPCAST`. |

### Known spells tables

`spl5ewiz.2da` is the Wizard's spellbook: six 1st-level spells at level 1 and two more each
level after, of levels it has slots for (the totals the level-up window, `LUSpellSelection`,
adds to the book; the wizard prepares from the book). `spl5ebrd.2da` (Bard: 9 levels) gives the
2024 spells known, spread over the spell levels like the 5e slot table. The totals never go down
from one level to the next (the level-up window can only add spells). Clerics, Druids, Paladins
and Rangers have no table: they prepare from their whole class list (`KNOWN` `*`). Swapping a
known spell at level up is not supported yet.

## The rules

### Saving throws (`SAVES`)

`Actor::GetSavingThrow` (`core/Scriptable/Actor.cpp`) succeeds when

    d20 + ability modifier + proficiency (if proficient) + effect bonuses >= DC

- **Abilities**: Spell → WIS, Breath → DEX, Death → CON, Polymorph → STR, Wands → the better of
  INT and CHA (rules-spec §4). Modifier = ⌊(score − 10) / 2⌋.
- **Proficiency**: if the target's class row in `5eclass.2da` lists the save; +2 at levels 1–4,
  then +1 every 4 levels to +6 at 17 (the highest class level of a multiclass, or the
  character level with `MULTICLASS_TOGETHER`/`DUALCLASS_5E`).
- **DC**: 8 + the caster's proficiency + the caster's `CASTING` modifier, when the caster is an
  actor with a `CASTING` ability; else `5esavedc.2da` by the effect's spell level.
- **Effect bonuses stay additive**: the effect's own save bonus or penalty (the SPL/ITM field),
  school bonuses and penalties (specialists, opcodes 219/325/346), luck, and any change effects
  make to the save stats (Cloak of Protection lowers a 2e save by 1, which becomes +1 here).
- The save tables (`SAVEWAR`, ... and `SAVEBONUS` of `clskills.2da`) are no longer used, nor the
  racial save tables that feed them.
- **Natural 20 and 1**: no automatic success or failure, as for 5e saves (2014 and 2024).
- The dice are rolled from the simulation RNG once per tick (`Actor::RollSaves`), so all effects
  of one spell share one roll, as before. With save advantage states configured, a second die is
  rolled alongside.
- Combat feedback shows `Save Vs. Spell: 17 (d20 9) vs. DC 15`.
- IWD2 (3rd edition rules) ignores the switch.

### Advantage (`ADV_*`, `DISADV_*`)

Attack rolls (`Actor::PerformAttack`) roll the d20 twice and keep the higher (advantage) or the
lower (disadvantage); saves use the second die rolled with the first. Both draw from the
simulation RNG only, so deterministic games stay deterministic. Without these rows no extra
die is drawn and the random sequence is unchanged.

### Action economy (`ACTION_ECONOMY`, `OFFHAND_BONUS_ACTION`, `ONE_SLOTTED_SPELL`)

Every creature has a bonus action and a reaction each round (6 seconds of game time: the round
is `GameTime / round size`, the same for everyone, so nothing has to refresh them; each stores
the round it last used them, `ActorCombat5e`, saved in the sidecar and hashed only when used).

- **Bonus-action spells** (`ACTION B`): while the bonus action is unused the spell is cast at
  once, without casting time, and the creature's current action (an attack, a spell being cast,
  walking) goes on. A player's cast goes through the same `Action` command as any cast
  (`ApplyBonusActionSpell`); a script's `Spell()` through `SpellCore`. Once the bonus action is
  spent, it is an ordinary cast.
- **Off-hand attacks** (`OFFHAND_BONUS_ACTION`): `Actor::InitRound` takes the off-hand attack out
  of the round's attacks and gives it back as the bonus action, the last attack of the round.
  Spent bonus actions (a bonus-action spell) mean no off-hand attack.
- **One slotted spell per round** (`ONE_SLOTTED_SPELL`): a creature that cast a level 1+ wizard
  or priest spell this round waits for the next round to cast another. Reaction spells don't
  count.
- **Reactions**: an opportunity attack or a reaction spell (`ACTION R`). Each creature has a
  setting per reaction (`*OPPORT` for opportunity attacks, or the spell's resref): Always, Never
  or Ask. Party members default to Always for opportunity attacks and Ask for reaction spells
  that use a slot; creatures the players don't control always react. A `HIT` reaction set to
  Always is only cast when it turns that hit into a miss. **Ask** pauses the game (for every
  seat), and the reactor's player answers (`GemRB.AnswerReaction5e`, the `Reaction5e` command;
  `Reactions5e.py` shows the question to the seat that commands the creature and tells the others
  whom the game waits for). An opportunity attack answered yes still catches the creature that
  left; for a `HIT` reaction the hit that asked stands and the spell protects from the following
  attacks (the attack roll can't wait for an answer). A prompt left when the game runs on
  unpaused counts as no. `GemRB.SetReaction5e` / `GetReactions5e` change and list the settings
  (the `ReactionSetting5e` command).

### Buttons (GUI)

- **Disengage**: with `OPPORTUNITY_ATTACKS`, a single selected character's action bar shows a
  Disengage button (the Guard icon) in its first free button, else in place of Talk (talking is a
  click on the creature too); `ActionsWindow.SetupDisengage5e`. Its right click opens the
  character's **reaction settings** (`Reactions5e.OpenSettings`): each reaction (opportunity
  attacks, the reaction spells the character has) with Always / Never / Ask, changed with
  `GemRB.SetReaction5e` (a command). The controller's radial menu (`RadialMenu.TopRing`) has both
  as wedges.
- **Upcasting**: with `UPCASTING`, casting a spell whose `5espells.2da` row has `UPDICE` or
  `UPREPEAT` while a higher slot of its book is ready first asks for the slot level
  (`ActionsWindow.Upcast5eOffer`, a small window: Cast / Slot level / Cancel); a higher level goes
  through `GemRB.Upcast5e`. Memorising casters can upcast too: they spend a ready memorisation
  of the higher level, as a 5e prepared caster casts from any higher slot. The window lists the
  slot levels with a ready memorisation, the lowest first; Enter casts, Escape cancels; on a
  controller the D-pad jumps the pointer between its buttons, A presses, B cancels
  (fork/CONTROLLER.md). The radial menu's spell entries call the same `SpellPressed`.
- **Valhalla clients**: the prompts are in the game detail and the reaction settings in each
  party member's detail (fork/CLIENT.md §5), so a client's `Reactions5e.py` asks the seat that
  commands the creature and the other seats see whom the game waits for. Checked live by
  `client/session-reaction-prompt.sh` (a session from a save on the modded game; the server asks
  through the smoke's `--ask-reaction` test hook).

### Opportunity attacks (`OPPORTUNITY_ATTACKS`)

After every step (`Map::UpdateScripts`), a creature that leaves the melee reach of a hostile
that can see it provokes one attack from it (main-hand melee weapon, outside the round's
attacks), which spends that hostile's reaction. The Disengage action (`GemRB.Disengage5e`, the
`Disengage5e` command) spends the round's attacks and lets the creature walk away that round.

Creatures the players don't control avoid provoking (`AttackCore`): when an enemy is in reach
and their target is not, they fight the nearest one in reach instead (lowest global ID on a tie);
with nobody in reach to fight, they Disengage while their round's attacks are unused. All of this
reads only simulation state, so it is deterministic.

### Turn-based mode (`TURN_BASED`, `TURN_TIMEOUT`)

rules-spec 7a.6. `core/TurnBased5e.{h,cpp}`, the state `Game::turnBased5e`; the strip `GUIScripts/TurnBased5e.py`.

- **Starting and ending.** With the option on, a fight starts on the tick a hostile creature (`EA` above
  `EVILCUTOFF`, alive, not hidden or invisible, not `IF_STOPATTACK`) stands where the party sees it (the fog's
  visible cells, the auto-pause's "enemy seen"). It ends when no hostile is still fighting: none in the party's
  area that the party sees or that targets a party member (`LastTarget`, `LastSpellTarget`). Outside fights the
  game runs in real time.
- **Who takes part.** The party, allies the party sees (`EA` up to `GOODCUTOFF`: summons, charmed creatures,
  friendly NPCs) and the hostiles in the fight. Creatures that join later (come in sight, summoned) roll then and
  take their place in the order; one placed before the current creature first acts next round. The dead and those
  who leave drop out at the end of a turn.
- **Initiative.** d20 + DEX modifier with the simulation's dice, rolled in global ID order; the order is the highest
  first, ties by the higher DEX score, then the lower global ID. The order stays for the whole fight.
- **A turn.** Only the current creature acts; everybody else is frozen as under Time Stop (scripts, actions and
  movement wait; dead creatures and projectiles in flight go on). The creature gets an action (a round of attacks, a
  spell that is not a bonus action, Disengage), its bonus action and reaction as in real time (`Combat5e`, the round
  is the fight's round), and movement: its speed in feet, 30 ft at BG's walking rate (movement rate 9), scaled by its
  own (haste, slow, encumbrance), at most 120. Movement is measured with the 5e feet the rest of the code uses
  (`Feet2Pixels`: 16 pixels across, 12 up or down a foot); the walk stops when it is used up. Reactions (opportunity
  attacks, Shield) happen on others' turns; an Ask prompt still pauses the game.
- **Party members** are played by the seat that commands them (the host for unassigned ones; nobody else, not even
  the host for another player's character). Their turn ends with End Turn (`EndTurn5e`, below) or the host's
  `TURN_TIMEOUT`; never by itself. Panicked, berserk or confused party members and every other creature run their
  own scripts for one turn, which ends when the round of attacks is done, a spell has been cast, the movement is used
  up, after 2 seconds of doing nothing or at the latest after 12 seconds. Helpless, sleeping and held creatures'
  turns are skipped.
- **World time.** The world clock stands still during the turns. At the end of each turn the world advances by that
  turn's share of the 6-second round: what is left of the round split evenly over the turns left, the round's last
  turn taking the rest (effects, durations, spell timers, weather run tick by tick), so a round of turns is 6 seconds of game time and a
  "1 round" effect lasts until its creature's next turn ends. The active creature's attacks are timed by its own
  clock (`Game::ActionTime`).
- **Cutscenes, dialogue.** While a cutscene runs or a dialogue is open the fight is suspended: the game runs in real
  time and the fight resumes at the same turn afterwards (the same places the auto-pause is suppressed).
- **A whole-run setting** (user decision 2026-12-19). The host chooses `TURN_BASED` with the other game options at a
  new game (in a session's lobby, the `NewGame` command's options; in single player, the new game's options screen),
  and the game keeps it to the end: there is no key or button to switch it during the game. The `SwitchTurnBased5e`
  command that did (wire number 64) stays reserved, as the verbs are append-only, and is refused from every seat,
  the host's too ("the turn-based mode is chosen when the game starts, for the whole game"; malformed ones, other
  seats' and those of a game without the 5e rules are refused for that first). A save keeps the mode it was made
  with (`TURN_BASED` is in the sidecar's host options), so an older save that was switched during its game loads
  with the mode it had.
- **End Turn** (`CommandVerb::EndTurn5e`, wire number 63): `actors` the current creature, `ints[0]` the turn's serial
  (`TurnBasedState5e::turnSerial`, so a late or doubled press is dropped), nothing else set. Accepted only from the
  seat that commands that party member, on its own turn, while a seat plays it (`TurnBased5e::CheckEndTurn`, on the
  server and again where it is applied).
- **State.** `Game::turnBased5e` is simulation state: hashed (`game/turnbased`, only during a fight; the
  `TURN_TIMEOUT` option only when not 0) and saved in the sidecar (chunk `TBST`, combatants by party slot or by area,
  script name and rank, so a save made mid-fight comes back at the same turn; BG still refuses to save with enemies near,
  so that is a fight against enemies further away). Without the option nothing of it
  runs: real time and the smoke digests are unchanged.
- **Interface** (`TurnBased5e.py`, started with the reaction prompts): a strip at the top shows the round, the order
  (party blue, hostiles red, the current creature framed), the current turn's movement left, action, bonus action,
  reaction and the time left; other seats see whose turn they wait for. End Turn: the strip's button, Ctrl+E, the
  `End_Turn` row of `keymap.2da`, the radial menu (last wedge, on the player's turn) and the controller (`LT` + right
  stick click). Session clients get the fight in the game detail (fork/CLIENT.md §5).

### Spell attacks, save DCs, concentration, upcasting

- **Spell attack rolls** (`ATTACK` in `5espells.2da`): rolled when the projectile is made, from
  the simulation RNG, with the attack advantage rules (a ranged spell attack with a hostile at
  hand has disadvantage with `CONDITION_ADVANTAGE`).
- **Save DCs**: with `SAVES`, a caster whose class has a `CASTING` ability uses 8 + proficiency +
  that modifier; the spell level table is only for casters without one (unchanged).
- **Concentration** (`CONCENTRATION`, `CONC 1`): casting a concentration spell ends the previous
  one (its effects, from that caster, on everyone in the loaded areas). Damage asks for a CON save
  (the engine's death save, with `SAVES` its 5e modifier) against max(10, damage / 2); failing,
  dying or being incapacitated ends it. Once its effects have all expired, it is over.
- **Upcasting** (`UPCASTING`): `GemRB.Upcast5e` spends a higher-level slot of a spontaneous
  book and casts the lower-level known spell from it (like `PrepareSpontaneousCast`): its
  `UPDICE` and `UPREPEAT` apply per level of difference. For a memorising book the spell must be
  memorised (prepared) at its own level of that book, else the command is refused.
- **Prepared casting** (`UPCASTING`, party members of a wizard or priest book that isn't
  spontaneous): a memorised spell is prepared, and stays castable while any slot of its level or
  higher is ready, as in 2024. `Spellbook::GenerateSpellInfo` keeps a spent memorisation on the
  action bar with the count of ready slots of its level and above (`ReadySlotsFrom`); casting it
  without a ready copy of its own (`Combat5e::CastPrepared`, from `Actor::HandleCastingStance`)
  spends the lowest ready memorisation of a level at or above it and, when that is higher,
  upcasts it (`SetUpcast`, the same state `Upcast5e` sets: hashed and saved). Creatures cast
  only what they memorised, as before (their scripts check `HaveSpell` first).
- **Free preparation** (`FREE_PREPARATION`, needs `UPCASTING`; `Spellbook::FreePrepared`): a free-prepared book's
  memorisations are its *hotlist*: one entry per spell, at most `SlotCountWithBonus` a level, all marked ready.
  The slots are a pool: `Spellbook::SpentSlots` reads the actor's 5e pool `*SLOTW<level>` / `*SLOTP<level>`
  (`ActorCombat5e::poolsUsed`: hashed, saved in the `C5EF` sidecar chunk, in the detail view), `ReadyCharges` is
  the total less the spent, casting a hotlist spell spends one of its level or the lowest higher one (upcasting it;
  `DepleteLevelCharge`), a rest refills the pool (`Actor::RestoreSpellLevel`, `Features5e::RecoverSlots` for Arcane
  and Natural Recovery). `Prepare5e` (command 65: one party member the seat commands, `ints` = book type, level,
  1 prepare / 0 unprepare, 0; `resref` the spell; no target, text or point) prepares a spell the book knows at that
  level and that isn't removed, while the level has fewer entries than slots, or unprepares one; it is checked on
  the peer (`CheckPeerCombat5e`) and again where it applies, and costs nothing. `NormalizeFreePrepared` (every
  tick, party members) turns an old save's memorisations into a hotlist: depleted ones become spent slots, a
  spell memorised twice one entry; a page laid out as a spontaneous book (every known spell memorised the same
  number of times, more than the slots: a save from when the mod made these classes spontaneous) keeps its first
  spells up to the slots and one spell's spent copies as the spent slots. `Spellbook::FillHotlist` prepares the
  first known spells up to the slots (`SessionCharGen::FinishCharacter`; `Prepare5e.FillHotlist` from
  `CharGenEnd.py` in single player), so a new character can cast at once; slots a level-up adds start empty.
  A free-prepared priest book knows its whole class list up to the highest level it has slots for, less the
  spells the 5e lists removed (`Features5e::LearnPriestList` from `Game::JoinParty`: on load and on joining). A
  book without slots (a wizard's priest book holding a feat's Bless) isn't free-prepared and memorises as before.
  GUI (`Prepare5e.py`, used by `GUIMG.py` and `GUIPR.py`): the level's label reads "Slots ready: r/t" and
  "Prepared: p/t"; the memorisation buttons are the hotlist (click to unprepare); the known spells show the prepared
  ones with their place on the hotlist at the corner (a gold border where the buttons draw one; the EEs' spell
  buttons draw none) and a click toggles them; the controller moves between buttons and presses them as everywhere
  (CONTROLLER.md). No keyboard shortcuts: the digits and most letters are the game's own (portraits, Toggle AI,
  Quick Save and Load, the keymap), which take the key first. `GemRB.Prepare5e(pc, type,
  level, spell, prepare)`, `GemRB.GetSlotPool5e(pc, type, level)` → `(ready, total, prepared)` or None.
- **5e Dispel Magic** (`DISPEL_5E`, `Combat5e::Dispel`): a dispel by level (opcode 58, `Parameter2` 1 or 2) carried
  by a spell (not an item's) works at its slot level: `ModifySpellProjectile` sets its `SpellLevel` to the spell's
  5e level plus the levels it was upcast by. On the target it ends each spell (the effects of one source and
  caster) of that level or lower; a higher one on d20 + `DispelCheckModifier` (the caster's spellcasting modifier,
  else its best of INT, WIS, CHA) ≥ 10 + its level (`RAND`, one roll per spell, the roll in the feedback).
  Candidates: dispellable effects, and timed effects of `DISPEL` spells. A block of effects with such a dispel is
  not stopped by the target's spell protections (`EffectQueue::CheckImmunity`: it is aimed at them).

### Hit points (`CON_BONUS_LEVEL`)

`Actor::RefreshHP` adds the CON bonus for every level up to the cap. With `CON_BONUS_LEVEL 20`
the mod doesn't need to override GemRB's own `classes.2da` (an override would have to copy all
of its columns, and would break when GemRB adds one). Without the switch, an override of
`classes.2da` (from `gemrb/unhardcoded/bg2ee/classes.2da`) with `CONBONLVL` 20 on every row
does the same.

**Where CON goes** (2026-12-19). A creature file's maximum HP leave the CON bonus out; the engine
adds it, `HPCONBON`'s modifier times the levels, to the maximum (the `Modified` stat) at every
refresh, so a CON change (an item, a drain, an Ability Score Improvement) moves the maximum by the
modifier's change per level, as 5e's retroactive rule. A file's current HP leave it out too:
`CREImporter` takes it off on saving and `Actor::InitStatsOnLoad` puts it back on loading. With
5e rules (`5erules.2da` present) both count the levels `RefreshHP` counts
(`Actor::HpAdjustmentLevels`: every level up to the cap, a 5e multiclass's and dual-class's every
class level), so a loaded creature is at full health and a save and load keeps its HP; before,
they counted the average level, and a multiclass companion such as Jaheira 7/7 came in short of
its maximum. The engine's "fresh out of chargen" step (in a game's first 1000 ticks a creature
gets the bonus added to its current HP once more, for chargen's characters, whose HP lack it)
only applies, with 5e rules, to a creature whose current HP still equal its file maximum: every
creature loaded from a file in those ticks had it already, and a companion with a negative CON
lost it twice (BG1's Xan, CON 7, died spawned early). Without 5erules.2da nothing changes. The
mod's companion and monster files leave the bonus out accordingly (its `HitPoints.cs`).

### Multiclassing (`MULTICLASS_TOGETHER`, `MULTICLASS_XP_PERCENT`, `DUALCLASS_5E`)

Rules-spec 7.4. X(n) is the XP of character level n: the `XPLEVEL.2DA` row of the first class
(the old class of a dual-class); in the mod all rows are the same. The formulas are in
`core/Rules5e.cpp` (`MulticlassXP`, `DualClassXP`, `MulticlassHitPoints`, ...) and, for the GUI
scripts that run level-ups, in `GUIScripts/Multiclass5e.py` (`LevelRules`, read from the switches
by `Rules5e.LevelRules ()`, with `Rules5e.XPTable`); keep the two in step (the gtest and
`demo/Tests.py` check the same numbers). They are meant to be reused by other level systems:
`CharacterLevelXP`, `LevelUpXP`, `MaxClassLevelOf`, `LevelHitPoints`, `MulticlassHitPoints`,
`ConBonusLevels`, `ProficiencyBonus`, `ProficiencyLevel`.

- **Engine multiclass** (`MULTICLASS_TOGETHER`): k classes at class level L are character level
  k × L. Every level-up raises all classes by one; it needs a total XP of
  ⌈`MULTICLASS_XP_PERCENT` % × X(k × (L + 1))⌉ (F/M 3/3: 75 % of X(6)). The first level is free
  (creation). Character level 20 is the cap: 10/10, 6/6/6. The XP is no longer divided between
  the classes (`LUCommon.GetNextLevels`, `CanLevelUp`, the record screen, character creation with
  starting XP).
- **Level caps**: each class of a k-class multiclass stops at `CHARACTER_LEVEL_CAP` / k (10/10),
  except three classes: `MULTICLASS_TRIPLE_CAP` (7/7/7 = character level 21, priced at
  75 % of X(21)). With `CHARACTER_LEVEL_CAP 0` every class goes to 20 (20/20/20 = level 60, a
  dual-class to O + n with n ≤ 20).
- **XP above level 20**: X(n) = X(20) + (n − 20) × `XP_PER_LEVEL_ABOVE_20` (default X(20) − X(19)),
  computed by the rules instead of read from `XPLEVEL.2DA`. Proficiency stays +6, THAC0 and hit
  point tables are read at their last column/row. `XPCAP.2DA` (8,000,000 in BG2 for every class)
  would stop uncapped characters: with `CHARACTER_LEVEL_CAP 0` the engine ignores it
  (`Actor::AddExperience`); the capped thresholds (at most 6,000,000; 5,250,000 for 7/7/7) stay
  below it.
- **Dual-class** (`DUALCLASS_5E`): after dual-classing at level O, new class level n needs a total
  XP of X(O + n); O + n ≤ 20. Dual-classing keeps the XP and is itself the first level-up: it needs
  X(O + 1). The old class is never inactive (`Actor::IsDualInactive`, through
  `FifthEditionRules::DualClassInactive`): its abilities, spells and weapon proficiencies stay, and
  there is no reactivation step. The dual-class ability requirements stay in `ABDCSCRQ`/`ABDCDSRQ`.
- **Both**:
  - Proficiency follows the character level (the sum of the class levels): saves, spell DCs
    (`FifthEditionRules::ProficiencyLevel`) and THAC0 (`LUCommon.SetupThaco` reads `THAC0.2DA`
    at the character level).
  - Save proficiencies: the class row of `5eclass.2da` (the first class of a multiclass name); a
    dual-class uses its old class's row.
  - Hit points: every class level gained adds that class's average (die / 2 + 1 per die of its
    hit point table row, no roll), except the very first character level: the first class's
    maximum (row 1). The other classes' first levels use their level 2 row. Constitution
    (`Actor::RefreshHP`) counts every class level, each class up to the `CON_BONUS_LEVEL` (or
    `CONBONLVL`) cap, so 20/20/20 gets it 60 times with `CON_BONUS_LEVEL 20`. F/M at creation: 10 + 4 + 2 × CON; each level-up: 6 + 4 + 2 × CON.
  - Spell slots stay per class book. That is exact for one caster class; two casters (Cleric/Mage,
    or a Fighter/Mage dual-classed to Cleric) keep two books with each class's own slots instead of
    5e's shared multiclass slot table.

- **Companions** (2026-12-19): the engine takes a creature file's class levels, THAC0 and spell slots
  (its memorisation info) as they are until a level-up sets them from the tables, so the mod's companion
  files (its component 30) carry what these rules give their XP: an engine multiclass at the
  `MULTICLASS_XP_PERCENT` level (SoA's Aerie, C/M with 800,000 XP: 6/6, where an even XP split made her
  10/10), a dual-class at the character level its XP buys (X(old + new)) split between its classes in its
  file's proportion of old to new class levels (2026-12-20: SoA's Anomen, a fighter 7 / cleric 9 in the file, is
  fighter 3 / cleric 6; Imoen mage 4 / thief 3), single classes at their XP's level; THAC0 from the
  character level and the MXSPL slots of those levels. A dual-class companion is an ordinary 5e dual-class:
  both classes active (`DualClassInactive` is false under `DUALCLASS_5E`, whichever class is higher), its
  level-ups go to the new class. Wilson the bear (WILSON9, WILSON13; 2026-12-20) is a companion, a fighter
  with his Grizzly Bear kit (no engine change: his kit's own ability keeps armour and jewellery off him).
  The real-data tests (`Bg5eRealDataTest.CompanionsHaveTheir5eHitPoints`, `Eet5eRealDataTest` of the same
  name) hold every companion file of BG2:EE and EET to a table of levels, HP and slots, and check that
  `SessionLevelUp` offers no level-up at the companion's XP and one at the next level's XP
  (`LevelsSettledProblem` in `tests/core/HitPoints5e.h`); `Eet5eRealDataTest.PlayerCharactersLevelByThe5eRules`
  does the same for new characters.

### Per-class levels (`PER_CLASS_LEVELS`)

Rules-spec 7.4 and 1.5: true 5e multiclassing, as IWD2 does it. Engine multi- and dual-classes
(`MULTICLASS_*`, `DUALCLASS_5E`) keep their own rules; everyone else is a single-classed
character that may take levels in other classes.

- **Level-up**: before the level-up window, a class picker (the chargen class window) lists the
  game's single classes (mage, fighter, cleric, thief, bard, paladin, druid, ranger, sorcerer,
  monk, shaman; barbarian is a fighter kit) with their levels. Any class the character has can
  take the level, and a new class when the `PREREQ` of every current class and of the new one
  are met. Choosing the only class the character has is the usual single-class level-up.
  Dual-classing is off with the switch: new classes come with the level-ups.
- **XP**: the next level needs X(character level + 1) of the first class's `XPLEVEL.2DA` row,
  whichever class takes it, up to `CHARACTER_LEVEL_CAP`; a class stops at 20. Above 20 and the
  `XPCAP.2DA` lift work as for multiclasses (above). One level per level-up: with XP for more, the
  button stays lit.
- **Storage**: `Actor::classLevels5e` (`ClassLevels5e`, by class ID) holds the class levels of a
  character that took a second class. `IE_CLASS` stays the first class (scripts' `Class()` and
  the class row of every class table keep working) and `IE_LEVEL` is the character level, the sum
  of the class levels; `IE_LEVEL2`/`IE_LEVEL3` stay 0. The IWD2 per-class level stats can't be used
  for BG2 actors: fighter, mage and thief share their slots with `IE_LEVEL`, `IE_LEVEL2` and
  `IE_LEVEL3`, and CRE V1.0 saves none of them. So the levels live in the save sidecar
  (`gemrbsim.dat`, chunk `CLSL`, `core/SimulationSave.h`) for the party and the global NPCs,
  applied on every load (not only in deterministic mode), and are hashed with the actor
  (`core/StateHash.cpp`). A save loaded without the sidecar, or a character another engine
  changed, is a plain character of its first class at the character level.
- **Scripts**: `Class()`/`Kit()` see the first class and its kit; `Level()`, `LevelGT()`,
  `LevelLT()`, `LevelParty*()` and the XP level see the character level (F5/W3 is level 8);
  `LevelInClass()` (and `LevelInClassGT/LT`) see each class's level. In the engine,
  `GetClassLevel()` gives the per-class levels, so caster levels (a F5/W3 casts wizard spells at
  3), turn undead, backstab, lay on hands, monk AC and `IsWarrior()` follow the classes taken.
- **Hit points**: each level adds the class's hit die average (die / 2 + 1, the 5e fixed rule;
  its kit's table for the kit's class) without rolling; a new class's first level uses its
  table's level 2 row (the average, not the maximum). `GemRB.TakeClassLevel5e` (the player command
  `TakeClassLevel`, in the level-up's command batch) adds them with the level. Constitution counts every class level, each class up to the `CON_BONUS_LEVEL` cap (of the first class's row), as for multiclasses.
- **Proficiency**: the character level (`GetHighestLevel()` is `IE_LEVEL`): saves, spell DCs and
  THAC0 (`THAC0.2DA` of the first class at the character level). Save proficiencies: the first
  class only. Spell DC: the best `CASTING` ability of the classes taken.
- **Class abilities**: `ApplyKit` grants each class's `CLAB` up to its own level (the kit's
  `CLAB` for the class the kit belongs to); a level-up only adds those of the class that took it.
  Spontaneous books (`CLASS_BOOKTYPES`) are those of every class taken.
- **Spell slots** (5e multiclass spellcaster, `PerClass5e.CombinedSlots`): with one casting class,
  its book keeps its own table. With two or more, the combined caster level (full casters' levels
  + half casters' rounded up; `PACT` apart) gives the slots of `MXSPLWIZ` at that level, which are
  shared between the wizard and the priest book: every book casts up to the highest spell level
  its own classes reach (their own tables at their own levels); each spell level's slots are
  split by the books' caster levels, and slots above a book's highest level become slots of that
  level (5e casts lower spells from them). The total is the 5e table's. Cleric 3/Wizard 3: 4/3/3
  becomes wizard 2/3 and priest 2/3. Spells known and prepared stay per class (`KNOWN` tables at
  the class's own level, chosen when that class levels).
- **Not shared**: Extra Attack and other class features come from each class's own `CLAB` at its
  own level, so they don't stack across classes; item usability: any class taken (as for engine
  multiclasses), the kit's restrictions too; weapon proficiency points and thief skills come
  from the class that took the level; lore from its rate. No high level abilities.

### Spontaneous casting (`CLASS_BOOKTYPES`, `PREPARED_PRIESTS`, `SPONTANEOUS_SCROLLS`)

- The engine marks the book of a class with `BOOKTYPE` 2 or 3 as sorcerer-style
  (`Actor::ChangeSorcererType`): every known spell can be cast from the slots of its level.
- At level up, a spontaneous arcane caster chooses new spells (the window opened only for
  sorcerers before; now for any class with a spontaneous book and a `MAGESPELL` table), counted
  by its `KNOWN` table.
- With `PREPARED_PRIESTS`, a spontaneous priest chooses from the priest spells of its class and
  alignment in the same window, at level up and at character creation (bg2 `CharGen6.py`),
  instead of learning the whole list. Dual-class reactivation no longer re-learns the list.
- With `SPONTANEOUS_SCROLLS`, arcane spontaneous casters can read scrolls. The usual checks stay
  (spell known, intelligence on harder difficulties, the INT limit of spells per level).

### Spells chosen by level (all games)

Character creation and level-up offer only the spell levels the character can cast: those its slot table
(`MXSPLxxx`, the table the spell window is given) has slots of at its level. Learning tables such as
`SPLWIZKN.2DA` give the same counts at every level, so a level-1 mage used to choose 2nd- to 9th-level spells as
well; now it chooses 1st-level ones, and a memorising mage chooses a new spell level's spells at the level-up
that brings its first slots (`LevelUp.py`; BG2 and the EEs). The session server's chargen check
(`SessionCharGen`, `Picks`) applies the same rule. Every game, modded or not; IWD2 is unchanged.

### Specialist wizards (`NO_SPECIALIST_SLOT`, `NO_OPPOSITION`)

The bonus slot is a GUI rule (`LevelUp.py`, `Spellbook.SetupSpellLevels`), so the switch drops
it there. Opposition schools are the specialist kit bits in the spells' exclusion flags; with
`NO_OPPOSITION` the spell lists ignore them. The kit usability bits on scrolls (ITM) are separate
data: the mod clears them (as it does now). The specialist +2/−2 save modifiers vs their school
are unchanged.

### Class features (`5ekit.2da`, `5epools.2da`, `5epicks.2da`, `5echoice.2da`, feature columns)

`core/Features5e.cpp`; all off without the tables and columns (the mod's component 90 writes them).

- **`5ekit.2da`** (rows: kitlist `ROWNAME`): `MAGESPELL`/`KNOWN` replace the class's slot and known
  tables for the kit (chargen, level up, the session's checks, `Spellbook.py`); `CASTER PACT` is Pact
  Magic: the slot table gives the same count at every level up to the pact level, a cast spends a
  charge at every level up to 5th and is cast at the highest (auto-upcast); levels 6–9 are Mystic
  Arcanum slots, outside the pact (no short-rest refill); `UNARMORED` (a stat, from kit level
  `UNARMOREDLV`, default 3: the Barbarian's is 1); `ONKILL` (a spell applied to the killer at level 3+). The EE kits, which share
  usability 0x4000, are matched by `KITIDS` (`KitMatches` in `Actor.cpp`) in every game whose
  `kitlist.2da` has the column, modded or not (an unmodded Sun Soul monk read as Dark Moon before).
- **`5epools.2da`** (rows: pool names): `CLASS`, `KIT` (`NAME|NAME`, `!NAME|NAME` for every kit but
  those, `*`), `FROM`, `MAX` (`LEVEL`, `LEVEL*N`, a number, `a,b,c,...` by class level with the last
  holding on, or an ability `STR`..`CHA`: its modifier, at least 1), `REST` (`SHORT`/`LONG`; `ONE`:
  a short rest gives one back; `SHORT:N`: short rests refill it from class level N), `NEEDS` (an
  option spell the character must have: a subclass's pool), `RECOVER` (`WIZARD`/`PRIEST`: a short
  rest spends a point to bring back that book's spent slots worth half the class level, the highest
  first, none above 5th: Arcane and Natural Recovery). Points used are `ActorCombat5e::poolsUsed`.
  A `COST` in a pool the table lacks is no cost (5espells.2da without the class tables).
- **`5egrant.2da`** (rows: spells): `CLASS`, `KIT` (as above), `LEVEL`, `NEEDS`. A party member who
  has the class level (and kit, and needed option) gets the spell applied once (`ActorTick`, once a
  round; `GrantFeatures` also after a choice); it counts as given while an effect of the spell is on
  the character, so the mod's grant spells leave a marker state. A grant of a choice option counts
  as that choice (a BG2 kit's subclass): the level-up screen doesn't ask for it.
- **`5eclass.2da`**: `UNARMORED` (10 + DEX + that stat without body armour or shield), `MARTIAL`
  (the level of the bonus-action unarmed strike with the fist equipped), `DEFLECT` (the level of the
  Deflect Attacks reaction, key `*DEFLECT`: 1d10 + DEX + level off a weapon hit; Ask acts as Always).
  The 2024 classes (from these class levels): `SNEAK` (Sneak Attack, (level + 1) / 2 d6 once a round
  with a finesse or ranged weapon and advantage or an ally within 5 ft of the target, never with
  disadvantage; the backstab multiplier is off for that character), `UNCANNY` (Uncanny Dodge, a
  reaction halving a weapon hit, key `*UNCANNY`), `EVASION` (DEX, i.e. Breath, saves for half: none
  on a save, half on a failure), `RAGE` (the class whose level sets Rage's +2/+3/+4 while
  `STATE_RAGE`), `INSPIRE` (the bard class whose level sets the Bardic Inspiration die
  d6/d8/d10/d12), `REROLL` (a pool spent to reroll a failed save + the class level: Indomitable).
- **`5espells.2da`**: `BEAMS` (levels that add a beam; each beam is its own spell attack), `ADDMOD`
  (a state that adds the casting modifier to each beam), `PUSH` (a state that pushes the target),
  `MARK` (dice the caster's hits add against the creature carrying the spell's effects: Hex),
  `DISENGAGE`, `COST`/`GAIN` (`POOL:n` or `SLOT:level`: Font of Magic), `METAMAGIC` (`Q`uickened:
  the next slotted spell is a bonus action, `T`winned: one more projectile at a second creature,
  `E`mpowered, `C`areful: the area spares allies), `REST` (`SHORT`: applying the spell is a short
  rest, refilling short-rest pools and Pact Magic; `WILL`: the innate recharges after use),
  `COST PSLOT:n` (a priest slot: Divine Smite), `NEXTHIT` (dice the caster's next weapon hit adds
  while an effect of the spell is on it, then the effects go: Divine Smite), `HEAL POOL` (the heal
  is what the target misses, as far as the `COST` pool goes, and that much is spent: Lay on Hands),
  `STONE` (`MAKE`/`USE`: the Transmuter's Stone, below).
- **`5epicks.2da`** (rows: choice groups) and **`5echoice.2da`** (rows: option spells): class
  features chosen at level up (Eldritch Invocations, Metamagic options, the Warlock's patron).
  `5epicks.2da`: `CLASS`, `KIT` (as in `5epools.2da`), then columns `1`..`20`: how many options of the
  group a character has at that class level (the last column holds on), and `NEEDS` (optional, an
  option the character must have for the group to count: a subclass's own choices, the Transmuter's
  Stone's form and benefit). `5echoice.2da`: `GROUP`,
  `HOW` (`APPLY`: the spell is applied to the character, and it has the option while an effect of the
  spell is on it; `INNATE`: the innate ability is learnt, and it has the option while it knows it),
  `LEVEL` (the class level the option needs), `ONKILL` (as the kit column, for this option: a
  patron's Dark One's Blessing). `Features5e::FeatureChoices` works out what is left to choose;
  `FeatureChoice5e.py` asks the commanding seat's player after the level up (polling, as the reaction
  prompts) and sends `GemRB.ChooseFeature5e`, the `ChooseFeature5e` command (verb 60): its peer
  check and its applier both run `Features5e::CanChooseFeature` (a plain resref, an option of the
  table, not had yet, the class level, a pick left), so a seat cannot take options its character has
  no right to. The choice is the option's effects or spell book entry, so it is hashed and saved as
  they are.
- **`5ecomp.2da`** (rows: companions' script names, `OPTION`): an option a companion takes by itself
  (Divine Order, Primal Order) once it is in the party and `CanChooseFeature` allows it, i.e. it has
  none of the group yet (`GrantFeatures`); player characters choose on the level-up screen.
- **Wizard schools at level 3**: when `5epicks.2da` has a group of the mage class (the Arcane
  Tradition), `FifthEditionRules::WizardSchoolLater` and `Rules5e.WizardSchoolLater` hold: `GUICG22.py`
  offers no specialist kit (the generalist and the Wild Mage), `GUICG2.py` no longer makes gnome mages
  illusionists, and the session server refuses a specialist at creation ("wizard schools are chosen at
  level 3"). Specialists from elsewhere (companions, old saves) keep their kits.
- **`5erules.2da`**: `STATE_<NAME>` rows name spell states for the columns above;
  `SPELL_ADV_ATTACK`/`SPELL_DC_BONUS` are the states of Innate Sorcery. The 2024 classes' states
  (`Features5e::ClassHit` after each weapon hit, and the save, spell and rest hooks): `RAGE`,
  `RECKLESS`, `FRENZY` (raging and reckless: the round's first hit + rage bonus d6), `BRUTAL_STRIKE`
  (`2`: reckless, the round's first hit + 1d10/2d10), `DIVINE_STRIKE` (`2`: the round's first hit
  + 1d8/2d8), `RADIANT_STRIKES` (melee + 1d8), `COLOSSUS_SLAYER`, `FOE_SLAYER` (the mark's die is a
  d10), `INSPIRED` (Bardic Inspiration: a missed attack or failed save adds the die), `AURA_PROTECTION`
  (allies within 10 ft add its CHA to saves), `ASSASSINATE`, `RAKISH`, `FANCY_FOOTWORK`,
  `DISCIPLE_OF_LIFE`, `EMPOWERED_EVOCATION`, `SCULPT_SPELLS`, `SPELL_MASTERY`, `SIGNATURE_SPELLS`; the
  once-a-round states `SNEAK_USED`, `FRENZY_USED`, `BRUTAL_USED`, `DIVINE_USED`, `COLOSSUS_USED` (a
  one-round effect, so hashed and saved; without them the round's first attack counts).
- **The 2014 wizard schools** (the mod's Schools of Conjuration, Enchantment, Necromancy and
  Transmutation; `STATE_` rows, the rest is the mod's spells): `GRIM_HARVEST` (fx_damage →
  `Features5e::SpellKill`: a slotted spell's kill heals the caster 2 × the spell's level, 3 × for a
  necromancy one, not for undead or constructs, once a round with `GRIM_USED`), `FOCUSED_CONJURATION`
  (`ConcentrationCheck` → `ConcentrationKept`: no save while concentrating on a conjuration spell),
  `DURABLE_SUMMONS` (`Interface::SummonCreature` → `Summoned`: 30 more hit points, base),
  `UNDEAD_THRALLS` (undead summoned: + the summoner's mage level in hit points and + its proficiency
  bonus in `IE_DAMAGEBONUS`, base), `SPLIT_ENCHANTMENT` (`TwinTarget`: an enchantment spell of a slot
  at one creature gets the Twinned Spell projectile without metamagic), `SAVE_PROF_CON`
  (`SaveModifier`: proficiency in death saves, the stone of Constitution).
- **The Transmuter's Stone** (`5estone.2da`, rows: item resrefs; `FORM`, `BENEFIT`: options of two
  `5echoice.2da` groups). When a choice (`ChooseFeature`) leaves the character with a row's form and
  benefit, the engine creates that item in its inventory (at its feet when full), unless the party
  already carries it. `5espells.2da` `STONE MAKE`: releasing the spell destroys the stone wherever it
  is (`DestroyItems`: party inventories, the seats' hands, creatures and containers of the loaded
  areas) and removes the form and benefit options' effects, so they are chosen again; `STONE USE`: the
  spell can be cast only while the party carries the stone (`CanPay`) and destroys it. The stone is
  told apart by its resref and its maker: each stone is tagged in its charge counters (`Usages[1]`,
  `Usages[2]`: a 32-bit FNV-1a hash of the wizard's scripting name, of its short name without one:
  `Features5e::StoneMaker`, never 0) when it is made, so two transmuters with the same form and benefit
  each have their own and remaking, using up or looking for the stone only touches the wizard's own
  (`StoneIsMakers`; an untagged stone of an older save is anyone's). Anyone may wear or carry any stone.
  The tag is a function of the character alone, so it is the same on every machine; the counters are
  saved with the creature, kept by equipping and by giving (the same `CREItem`), hashed and in the
  sidecar's `HAND` chunk, and `Interface::SanitizeItem` leaves the counters of a stone row's item alone
  (`FifthEditionRules::KeepsCharges`). Each stone made is a new *generation* of its maker's (the game
  global `B5ST<maker hash>`, `StoneGeneration`; the first stone's tag is the maker hash, later ones a
  hash of the maker and the generation, `StoneTagFor`/`StoneTagNow`): once a round
  (`Features5e::SettleStones`, from `Unique5e::Tick`) the out-of-date tags of the party's and the
  NPCs' makers (the last 256 generations) are destroyed wherever the loaded game keeps items, so a
  stone left in an area or store kept in the saved game goes the moment that area or store is loaded
  again (unloaded areas are never opened or rewritten for this).

### Unique items (`5eunique.2da`)

`core/Unique5e.cpp`; the mod's component 110 writes the table (the Moonblade, docs/xan-moonblade.md in
the mod repository). Rows: item resrefs (at most 16); bad cells are left out with a warning.

- **Columns**: `ALIASES` (`A|B`: other items that are copies of this one, such as a mod's own version),
  `NAMES` (`XAN|...`: wielders are characters whose name starts with one, any case), `SCRIPTS`
  (scripting names of wielders, any case), `TIERS` (`1,5,9,13,17`: the wielder's levels of +1, +2, ...
  rising), `RUNES` (`SPELL:LEVEL[:USES]|...`: innate abilities a wielder in the party has while the
  party holds the item, from that level, memorised USES times, so recovered by resting; an at-will
  rune is a `5espells.2da` `REST WILL` row; with the bond the party holds it only while a wielder is in
  the party), `PROFICIENT` (1: wielders are proficient with it), `START`
  (1: a created party member who is a wielder begins holding it when it never existed).
- **Only one exists.** The genuine item carries the row's mark in `Usages[1]` (a 16-bit FNV-1a hash of
  the item resref, never 0) and the item's *generation* in `Usages[2]`; the generation is the game
  global `B5UQ<item>` (0: it never existed). Each tick (`Unique5e::Tick`, from `Game::UpdateScripts`;
  nothing happens without the table) the engine collects every copy and alias in the loaded game in a
  fixed order (party, seats' hands, the game's NPCs, the loaded areas' creatures, containers and piles,
  the loaded stores by name) and: destroys out-of-date ones (an older generation: an area or store kept
  in the saved game is cleaned the moment it loads); a new copy on a creature (a script's `CreateItem`,
  a mod's item) is destroyed when the genuine is with that creature or with a wielder in the party,
  else the genuine is destroyed and the copy becomes it in place (same slot, still equipped), a new
  generation; a new copy anywhere else is destroyed once the item exists (before, it is an ordinary
  item lying somewhere). With `START`, the first created (`MC_EXPORTABLE`) party member who is a
  wielder gets it when the generation is 0.
- **The bond**: the item belongs with a wielder, and the party carries it only while a wielder (alive or
  dead) is in the party. Who holds it in the party is the bond: handing it between wielders moves it, and
  a non-wielder may carry it for them. Each tick: in the party with no wielder there, it goes *away*: to a
  living wielder outside the party (`Unique5e::Away`: a former party member among the game's NPCs, else a
  creature with a `SCRIPTS` name in a loaded area, companion Xan), else no one holds it (the item is gone,
  the generation stays), so BG1's blade found before any Xan held it goes to companion Xan. With a living
  creature outside the party it comes back to a living party wielder when there is one, stays when that
  creature is a wielder (away with them), and goes away otherwise. With a dead creature outside the party
  it stays with the body until the body is left behind (no living party member on its map, or no map) and
  a living wielder is in the party. Lying in a container, a pile or a store, it goes to a party wielder,
  else away. When it exists but is nowhere in the loaded game (no one holds it, or it is in an area the
  game swapped out) and a living wielder is in the party, it is made again in their backpack, a new
  generation, so the old one is out of date wherever it turns up. `Game::LeaveParty`: a living wielder
  still in the party takes it from the one leaving; else a wielder leaving takes it with them, from
  wherever in the party it is. `Map::DeleteActor` (removed from the game): to a party wielder, else away.
  Into a backpack it goes as before: a full one puts its last droppable, non-critical item at their feet.
- **Never lost**: scripts and effects leave it alone (`Inventory::DestroyItem`, `RemoveItem` by name
  as `TakePartyItem`/`TakeCreatureItems`, `DropItemAtLocation`: it stays with its holder); players may
  move it between slots and to party members (`Inventory::UnEquipItem` allows it although it is
  undroppable), never onto the ground, into a container, a bag or a store (`DropItem`, `ContainerItem`,
  `StoreItem`'s sell); the inventory command never destroys it or changes more than its identified and
  selected flags, and a peer's such command is refused (`CheckPeerCommand`).
- **Wielders only**: `Actor::Unusable` refuses it to anyone else. Attacking with it (`GetCombatDetails`)
  adds the tier at the wielder's character level (`ProficiencyLevel`) to hit and damage, and the
  weapon's enchantment for what it can hurt is the tier when higher (`Unique5e::Enchantment`); nothing
  is stored, so it is the same on every machine.
- The mark and generation travel with the `CREItem` (saved with the creature or container, hashed,
  the sidecar's `HAND` chunk); `SanitizeItem` keeps them (`KeepsCharges`); the generation global is a
  game variable (saved and hashed).
- State: pending metamagic and pools used are simulation state (hashed only when set; saved in the
  `C5EF` chunk; sent in the client's actor details). A long rest (8 hours) refills every pool.

### Character creation (`ABILITY_SCORES`, `5eback.2da`, `5efeats.2da`, `5emastry.2da`, `5emprops.2da`, `5erace.2da`)

`core/Chargen5e.cpp`, `GUIScripts/GUICG4.py`, `Background5e.py`; the mod's component 95 writes the tables.

- **Ability scores**: `GUICG4.py` offers the host's method. *Rolled* is BG's reroll (in single player
  and for pre-generated characters `GemRB.RollAbilities5e`, the simulation's RNG; in sessions the
  server's `RollAbilities`); *point buy* starts every score at 8 with 27 points (2024 costs: 9–13 one
  point each, 14 two more, 15 two more; nothing above 15); the *standard array* starts at 15, 14, 13,
  12, 10, 8 and the +/− buttons swap scores. The session server checks the result
  (`SessionCharGen::ValidateScores5e`): the method's limits on the scores before the background, a
  background when the game has backgrounds, the increases.
- **Backgrounds** (`5eback.2da`, rows: names): `ABILITIES` (three, `STR+DEX+CON`), `FEAT` (the
  origin feat, a `5efeats.2da` row), `SPELL` (a marker applied to the character, which carries its
  skill bonuses), `SKILLS`, `NAME`/`DESC` (strrefs). `Background5e.py` comes after the ability scores
  (in the import window, GUICG 20): the background, then +2/+1 or +1/+1/+1 to its abilities
  (`GemRB.CheckBackground5e` offers only what the cap allows). The choice travels as the
  `Background5e` token (`NAME:a,b,c,d,e,f`, the six increases; `Chargen5e::ParseChoice` is strict and
  bounded) and in a session's character description (`bg=`); `CharGenEnd.py`
  (`GemRB.ApplyBackground5e`) or the server applies the marker and the origin feat.
- **Feats** (`5efeats.2da`, rows: the feat's spell): `TYPE` (`ORIGIN`, `GENERAL`, `INCREASE`),
  `ABILITY` (`STR2`, `STR1+DEX1`), `REPEAT`, `LEVEL`, `PREREQ`, `SAVES` (save proficiencies: Resilient).
  The general feats and Ability Score Improvements are the `FEAT` family of `5epicks.2da` (a `FAMILY`
  column: several groups, one per class, share their options; picks add up over a multiclass's
  classes); the feature choice window offers them. Engine hooks (`Features5e`): Tough (`TOUGH`: +2 HP
  per level), Savage Attacker, Tavern Brawler, Great Weapon Master, Heavy Armor Master,
  Sharpshooter, War Caster (`Combat5e`), Sentinel.
- **Weapon Mastery** (`5emastry.2da`, rows: option spells; `PROF` the weapon proficiency,
  `PROPERTY`): the `MASTERY` family. On a hit with a mastered weapon (`attackContext5e`): Cleave, Graze
  (a miss), Nick, Push in the engine; Sap, Slow, Topple (`SAVE CON`), Vex (`TARGET SELF`) apply the
  spell of `5emprops.2da`.
- **Species** (`5erace.2da`, rows: `RACE.IDS` names): `SCALE`, the size the race is drawn at in
  percent (`Actor::DrawActorSprite` scales the frames, nearest neighbour, cached): presentation only,
  the simulation never reads it. `5epicks.2da` `RACE` gives a species its own choice (the Goliath's
  Giant Ancestry, by character level). `bg2/GUICG8.py` lists the first seven races and the species
  of `5erace.2da` (more buttons in the same column).

### Pre-generated characters

The single player menu's **Pre-generate character** (`bg2/Start2.py`) and the Valhalla lobby's
(`ValhallaStart.py`) choose 5e options for it, run character creation on a scratch game and save a
level 1 `characters/<name>.chr` (`ExportFile.py`, `GemRB.SavePregenerated5e`). After the creature
the file carries a record (`Chargen5e::Record`): the 8 bytes `BG5EPREG`, a 32-bit length (at most
1024) and text: the method, the final scores, the background and increases, race, class and kit,
for a rolled character the simulation RNG's state before the roll (`Chargen5e::RollLog`), the
`RulesKey` of the game (backgrounds, ability cap, per-class levels, multiclass rules, legacy species,
uncapped levels) and an FNV seal over all of it. GemRB and the EEs ignore what follows the creature.

When a 5e game takes the character in (`ImportFile.py`: `GemRB.CheckImport5e` in single player; the
session server's `Validate` for the folder's files and the uploads, `CharacterAsset`), the record
must be there, intact (`ReadRecord` is bounded: the trailer right after the creature the CHR header
names, a length inside the file), match the creature's scores, race, class and kit, use the host's
method (point buy and the array checked exactly; rolled: `ReplayRoll` rolls again from the state,
with a private RNG, and the total and exceptional strength must be the roll's), and have the
game's rules key. Otherwise the player sees why. The record makes a game-rolled character tell
itself apart from a hand-edited one; it is not a signature (anyone can compute the seal), which is
enough for a family game. In single player a character from elsewhere (no record, another method,
or a record that does not match) is still refused (`CheckImport5e`).

**Conversion in a session** (`docs/import-conversion.md` in the mod). In a Valhalla session such a
character is converted instead of refused, by the server alone (`SessionCharGen::ConvertImport`,
`Chargen5e::MapToMethod`/`AssignRoll`/`BestBackground`): the client sends `ConvertImport` (verb 61, the
file's name; a picked file is uploaded first) and the server answers the seat with an
`ImportConversion` event (37): the species, kit, scores, background and a summary to preview, or
"needs none" (a valid pre-generated character: imported as before), or the reason it cannot be
converted. The conversion takes the file's sex, class and alignment; a matching record's base scores
(the record's scores without its increases), otherwise the scores with BG2's racial adjustments
taken off (`RacialAdjustments2e`: dwarf, elf, gnome, halfling, half-orc; the vanilla `abracead`
values, not the mod's table, which has none); the species when the game offers it, else the nearest
(`MapRace`, last of all human); the kit unless it is a wizard specialist (schools come at level 3) or
the class does not allow it. The scores are mapped onto the host's method so that their order stays
as close as it can (the standard array's permutations or every 27-point buy: fewest order
inversions, then the least squared distance to the original scaled onto 8..15, then the class's
and species' preferences); rolled, the server rolls 30 sets with the simulation's dice and keeps the
one that maps closest. The background is the best fit for the class's primary abilities
(`BestBackground`). The seat's conversion is kept until its character is made (part of
`SessionHash`); the description then says `cnv=1` (version 4), `Validate` requires the kept
conversion and the description's identity, scores and background must be exactly its own. The
player sees the preview and presses **Accept** (or goes back); the character continues at level 1
with the class's starting gear, nothing of the file's experience, items or gold, and carries a
marker effect (`B5CONVRT`) so the record screen says "Converted from a character made elsewhere";
the `Session` event counts the converted seats for the lobby.

In a session client a pre-generated character becomes one of the player's own files for the run
(`SessionCharacterFiles` lists it; the import sends it as an upload); the client's options for it
are set on its scratch game only (`SetGameOption5e(..., local)`), never sent to the server.

## What the mod should do on GemRB

Ship:

- `5erules.2da`, `5eclass.2da`, `5esavedc.2da` and the known spells tables (samples here), with
  the mod's spell state numbers filled in for the `ADV_*` rows.

Skip or change on this engine (detect GemRB with `GAME_IS ~...~` / `ENGINE_IS`, or a component
of its own):

- **Component 10's save refresh spell**: native saves already add the ability modifiers and
  proficiency. The refresh spell's bonuses lower the save stats, which the native rule counts as
  effect bonuses: they would be counted twice. Don't install the refresh spell or its
  `baldur.bcs` block.
- **Spell save penalties for the DC approximation** (rules-spec 4.2–4.3, `DC − B`): the engine
  computes the caster's DC; keep only penalties that mean something in 5e.
- **The flat `SAVE*` tables and `SAVECNDH`/`SAVECNG`**: harmless but unused. Racial save
  advantage (Dwarf vs poison, Gnome vs magic) needs effects with `ADV_SAVE`, which applies to all
  saves; use the per-type rows (`ADV_SAVE_DEATH` for poison).
- **The specialist −1 slot spell (opcode 42)** of component 10: with `NO_SPECIALIST_SLOT` it would
  remove a real slot. Clearing the forbidden-school bits is unneeded with `NO_OPPOSITION`.
- **`classes.2da` override**: unneeded with `CON_BONUS_LEVEL`.
- **Multiclass hit point tables** (`HPFM`, ... the mean of the classes): GemRB uses each class's own
  table; with `MULTICLASS_TOGETHER` it adds them up per class level, so they are unused.
- **Advantage stand-ins** (+4/−4 to-hit, rules-spec 2.9): replace with spell states.
- **`5espells.2da`** for the spells it changes: bonus actions, reactions, concentration, spell
  attacks (the attack-roll cantrips lose their stand-in save) and upcasting.

## Not done yet

- Turn-based mode: items used (`UseItem`) are not limited to the turn's action; the Alert feat adds nothing to
  initiative; a creature's reaction comes back at the start of each round, not its own turn; modal actions (stealth,
  detect traps) and area and global scripts are not frozen; summons and charmed allies are played by their scripts.
  Checked by gtest (`Test_TurnBased5e.cpp`, the game detail in `Test_ValhallaViewV2.cpp`) and the EET real-data suite
  (`Eet5eRealData*TurnBased*`: a two-seat fight in Candlekeep watched by two linked clients, the fight state through
  the sidecar), not yet played by people. The initiative strip (`TurnBased5e.py`) was run in a live two-seat EET
  client (a gibberling fight in Candlekeep, End Turn from both seats): End Turn did nothing on a seat other than
  the host's (`GemRB.EndTurn5e` compared the turn's seat with the command queue's `localSeat`, which a session
  client leaves at 0, instead of its `sessionSeat`) and the status line was cut short; both fixed.
- Free preparation applies to memorising books only: with `CLASS_BOOKTYPES` a class whose `5eclass.2da` `BOOKTYPE`
  is 2 or 3 has a spontaneous book (its known spells are its prepared ones, chosen at level up) and is left alone.
  The mod's table keeps the Wizard, Cleric, Druid, Paladin and Ranger memorising (`*`) and only the Bard (and the
  Sorcerer, Warlock through clskills.2da) spontaneous. A new spell level's slots after a level-up start with
  nothing prepared (the level window shows the known spells to prepare).
- `DISPEL` marks a spell's own resource: its subspells and copies (a shapechange form's spell, a sequencer's
  stored spell) keep the file's flags.
- Per-class levels: the action bar follows the first class (a fighter who takes wizard levels
  has no cast button unless the bar is customised); 5e's limited multiclass armour and weapon
  proficiencies aren't modelled (usability is that of any class taken);
  one kit for all classes (a subclass of a second class needs `AddSuperKit`, which replaces the
  first class's kit); the record screen shows the first class's title and the character level;
  character export (`.chr`) and saves without the sidecar drop the class levels; the picker
  reuses the chargen class window (title "Class"); a `PACT` kit (the mod's warlock is a sorcerer
  kit) can't be told apart from its class, since `CASTER` is per class. Checked by gtest (rules,
  an actor taking levels, hash, sidecar, save and load) and `demo/Tests.py` (rules, picker, slots),
  not in a running BG2.

- Swapping a known spell at level up; Cleric/Mage multiclasses with two spontaneous books.
- A shared multiclass spell slot table for two-caster multi- and dual-classes.
- High level abilities (ToB) still count class levels as before; the mod caps at 20.
- Multiclassing checked by gtest (formulas, proficiency) and demo/Tests.py (formulas) only, not
  in a running BG2.
- Dual-classing into a prepared priest (`DualClass.py`) still learns the whole level-1 list.
- Advantage on ability checks (so Large Form has none).
- The 2024 classes: Relentless Rage, Persistent Rage, Wild Companion, Tactical Mind, Magical Secrets,
  Potent Spellcasting, Slippery Mind, Aura of Courage; maneuvers as riders on a hit; Uncanny Dodge
  and Deflect Attacks have no Ask (it acts as Always); Wild Shape uses BG2's fixed forms. Checked by
  gtest (`Test_Combat5e.cpp`) and the real-data suite (a level-up with a subclass choice, Rage,
  Sneak Attack, smite, Lay on Hands, Wild Shape, Arcane Recovery, Indomitable), not played.
- Character creation: Crafter, Polearm Master and Shield Master; Powerful Build; Musician's Heroic
  Inspiration (Bless); a per-character visual scale (only per species); in the browser (wasm) a
  pre-generated character lasts for the run only, until Valhalla can save a file to the player's
  machine.
- Combat rules (action economy, reactions, opportunity attacks, concentration, spell attacks,
  upcasting): checked by gtest (`Test_Combat5e.cpp`) and the real-data suite's table checks, not
  in a running BG2 yet.
- 5e monster save proficiencies (creatures without a class row get none).
- The priest choice reuses the level-up mage spell window (`GUIREC` window 8); its title still
  says mage spells. Checked for syntax and logic only, not in a running BG2.
