# Baldur's Gate 1 on the fork: EET

The goal: one game holding BG1, Siege of Dragonspear, Shadows of Amn and Throne of Bhaal, under the 5e
rules, played co-op through one Valhalla `.hall`. The route is **EET** (Gibberlings3's Enhanced Edition
Trilogy) on a copy of BG2:EE. This page records the data, how the install was made, what the fork does
with it and what is missing.

## The data

- **The user's BG1**: Baldur's Gate: Enhanced Edition **2.7.3.0** (GOG, 64-bit, `goggame-1207666353`)
  **with Siege of Dragonspear** (GOG DLC `goggame-1459335293`, as `dlc/sod-dlc.zip`, 1.93 GB). It came as one
  7z (4.28 GB, 2357 files, 5.27 GB unpacked): `7z t` is clean, `unzip -t` of `sod-dlc.zip` is clean, and
  every BG:EE file is byte-identical to the earlier SoD-less copy (same `chitin.key`, same `data/`). Only
  `Baldur.exe` is there (no native Linux binary), which may be why it did not start under Wine on the
  user's machine; nothing in the files is missing or damaged. GemRB runs it as it is.
- **The user's BG2**: BG2:EE 2.7.3.0 (GOG), the same patch level, as EET wants; never modified (EET goes on a
  copy).
- Both ship `campaign.2da`; BG2:EE's has columns but no rows, BG:EE's (once SoD is merged) one row, `SOD`.

## The install (2026-12-18)

Tools: WeiDU 25100 (64-bit, Linux), `unzip`. Everything ran with `--use-lang en_US`, non-interactively; the
logs are kept next to the game data (`gamedata/eet-logs/`), not in a repository.

1. **The SoD DLC merged into BG:EE** (GOG and Steam ship SoD as a zip the EE engine mounts; WeiDU and EET
   need it as ordinary files): Argent77's **DLC Merger v2.1** (`Argent77/A7-DlcMerger`, a WeiDU mod; on Linux
   it uses the system `unzip`), component 1 "Merge Siege of Dragonspear DLC" with the language fix. It
   unzips the DLC (its BIFs into `sod-dlc/`, `movies/sodcin*.wbm`, music, `lang/`, `override/`), merges the
   DLC's `mod.key` into `chitin.key` (the original kept as `chitin.original`) and renames the zip
   `sod-dlc.disabled`. This is the step EET's readme asks for on GOG/Steam (there is no separate "pre-EET"
   component in EET v15; DLC Merger is it). `movies/sodcin05.wbm` now exists, which is how EET recognises
   BG:EE + SoD.
2. **EET v15.0** (`Gibberlings3/EET`, the latest release tag) on `gamedata/eet`, a copy of BG2:EE without its
   stray `gemrb_path.txt`: `setup-EET --force-install 0 --args-list p <BG:EE folder>` (16 minutes: it imports
   every BG:EE and SoD resource, renames the clashing ones, merges the world maps, journals and dialogues and
   biffs it all into `data/eet*.bif`), then `setup-EET_end` (the last mod; 18 minutes). No errors. The result:
   `data/` 4.1 GB (280 BIFs), `override/` 121 MB (13 136 files), `dialog.tlk` with 271 484 strings,
   `override/EET.flag`.

## The campaigns (`campaign.2da`)

EET's table has a row per campaign; each row's cells name the tables that replace the default ones (the
first row, `SOA`, holds the defaults), its world script and world map:

| row | world script | world map | start (`STARTARE` alias) | notes |
|---|---|---|---|---|
| `SOA` | `BALDUR` | `WORLDMAP` | `STARTARE` (AR0602) | the defaults |
| `TOB` | `BALDUR25` | `WORLDMAP` | `25STARTA` | EET's one world map holds ToB's areas: no `WORLDM25` |
| `BG1` | `BALDUR` | `WORLDMAP` | `BGSTARTA` (BG2600, Candlekeep, 0 XP) | BG1 **and** SoD: EET plays SoD inside this campaign |
| `SOD` | `BDBALDUR` | `BGMAP` | `SODSTRTA` (BD0120, Korlasz' tomb, 64 000 XP) | a new game started at SoD |
| `BP1`, `BP2`, `TUT` | | | | Black Pits and the tutorial: not offered |

EET's own chain: BG1 (with SoD) ends in `K#TELBGT`, whose last actions are `StartMovie("INTRO15F")
MoveToCampaign("SoA")`; SoA's end has `MoveToCampaign("ToB")` in place of `MoveToExpansion()`.

On BG:EE with SoD merged the table has only the `SOD` row; there the default names are the columns'
(`STARTARE`, `INTERDIA`, `CLASTEXT`...), so `SOD` replaces `STARTARE` with `SODSTRTA` and so on.

## What the fork does

**Natively and headless** (`gemrb-sim`, the session server, the tests):

- `core/Campaign.*`: the rows; a row's tables replace the default ones (`GameData::LoadTable` aliases).
  The defaults are the first row's values when it is `SOA` (EET), otherwise the column names (BG:EE).
- `Interface::SelectCampaign(name, newGame)`: a new game records the campaign in the GAM
  (`Game::CurrentCampaign`) with its world script and world map; **loading a save** selects its campaign
  and now also runs it with the campaign's world script (a SoD save: `BDBALDUR`).
- `MoveToCampaign` switches a running game: the tables, the world map (synced) and the world script; `ToB`
  also asks for the expansion step.
- **The expansion step on the server** (new): a script's `MoveToExpansion` or `MoveToCampaign("ToB")` sets
  `EF_EXPANSION`, which the GUI answers with bg2's `Game.GameExpansion`. The session server has no GUI, so
  until now a running session never reached Throne of Bhaal properly. `SessionCharGen::GameExpansion` is
  its port (expansion 5, the dream globals, the NPCs' ToB scripts and dialogues from `pdialog.2da`, Yoshimo
  and Imoen leaving, Edwin's and Anomen's fixes, each protagonist's Amulet of the Seldarine, `STARTXP2`
  with `XPGIVEN` and the bag, the innates) and runs after any tick that set the flag. Not ported: the extra
  experience a dual-classed protagonist gets for its old class. On EET the world map stays the campaign's
  (no switch to `WORLDM25`), in the native GUI (`Game.py`) too.
- Sessions: `NewGame` `ints[0]` **3 = Siege of Dragonspear** (the `SOD` campaign; refused without it); the
  `Session` event's campaign 4. SoD characters get `SODSTRTA`'s `START_XP` (64 000) as BG1's get
  `BGSTARTA`'s (0) and level up in the game.
- Headless crash fixes found on EET: `BD0120` has doors with 2-vertex polygons (now ignored with a
  warning instead of an assertion), and `SetCursorState`, `SetGlobalTint` and `SetZoomViewport` touched the
  window manager the server does not have.
- `gemrb-sim --campaign BG1|SOD|SOA|TOB` starts a headless new game of that campaign.

**The GUI:**

- Native bg2 start screen (EE): on EET, buttons "Baldur's Gate" and "Siege of Dragonspear" under the
  SoA/ToB/Black Pits logos; they select the campaign (`GemRB.SelectCampaign`) with BG1's master script and
  play its intro (`BGINTRO`, `SODCIN01`). SoA and ToB select their rows too. Character creation gives a
  BG1/SoD character the campaign's `START_XP` (`GUICG2.py`). Not tried on screen yet.
- Python: `GemRB.GetCampaigns()`, `GemRB.GetCampaign()`, `GemRB.SelectCampaign(name)`;
  `GemRB.SessionNewGame(campaign)` takes 0–3.
- Valhalla lobby (`ValhallaStart.py`): the host is offered the install's campaigns: BG2:EE SoA (and ToB);
  BG:EE Baldur's Gate (and SoD when merged); EET all four, behind a "New game" button (the start window has
  six buttons). A seat's character creation selects the session's campaign, so its tables are the
  campaign's (EET's BG1 class and race texts, ...).

**Valhalla:** `make-bg2ee-hall.sh` takes an EET install (it gives `override/` to the converter as well and
names the file `eet-new.hall`; it refuses EET without EET_end); everything else is BG2:EE's path
(fork/VALHALLA.md, "A real game"). The converter accepts EET's `engine.lua` ("Baldur's Gate - Enhanced Edition
Trilogy"); its KEY check (BG2's `AR0602` and `BALDUR25`) is unchanged. Measured on the user's EET: the
converter takes 15 394 input files and writes 15 359 game files (421.5 MiB), `data/` goes on top as a layer
(4.1 GB), the `.hall` is 4.81 GB and takes about a minute to build. `valhalla check` PASSes (server replay
and rollback) on the lobby hall (`eet-new.hall`) and on one started from a BG1 save made headless in
Candlekeep (`gemrb-sim --campaign BG1 --save`): server tick 0.58 ms, server memory 238 MiB, snapshot 1.3 ms.

## Tests and evidence

- **The kit's .hall, EET + 5e** (2026-12-18): `make-bg2ee-hall.sh` with the packed converter on an EET + 5e install (13 components) made `eet-new.hall` (4 836 917 840 bytes, new game, six seats) in about 3 minutes; `valhalla check` (1200 frames): server replay PASS, server rollback PASS.
- **Live, two players, 5e** (`gemrb/client/session-eet5e.sh SMOKE CLIENT_HOST MANIFEST GEMRBPATH PLUGINSPATH
  EET5E WORKDIR`, on the EET install with the bg5e mod): a session server and two clients in lockstep. The host
  picks the 5e options (standard array) and Baldur's Gate; each seat makes a 5e character (background, the host's
  name typed on the scripted keyboard, seat 1's from Random name); the game starts in Candlekeep (`BG2600`) at
  level 1; both choose their Weapon Masteries, walk; Imoen talks to the protagonist and the host answers with the
  keyboard; a gibberling appears and fights seat 1's thief; the host saves under a typed name and loads it.
  The server checks every view and event ("ok"), and both clients end with the same party. What it found and
  fixed: the lobby's Pre-generate button failed on a 5e game (`RES_2DA` not imported in `ValhallaStart.py`); a
  load made every seat look present; EET's Baldur's Gate ran BG2's SoA upgrade on the clients (`Game.py`) and
  could on the server; EET's action.ids has no `EquipWeapon`, so new characters started unarmed.

- `EetRealDataTest.*` (`GEMRB_TEST_EET=<EET install>`, run alone: `--gtest_filter='EetRealData*'`), each
  run twice in one process and compared by state hash:
  - `BaldursGateStartsInCandlekeepAtLevelOne`: a two-seat session, `NewGame` 2: campaign `BG1`, `BG2600`,
    XP 0 and level 1, world script `BALDUR`, Candlekeep on EET's world map; the prologue's text screen
    closed by the host; 900 ticks of the game running.
  - `SiegeOfDragonspearStartsInKorlaszTomb`: `NewGame` 3: campaign `SOD`, `BD0120`, world script
    `BDBALDUR`, 64 000 XP; 900 ticks (the opening runs until its dialogue waits for the players).
  - `CampaignsFollowOneAnother`: a BG1 game, then `MoveToCampaign("SoA")` run as a script action (as
    `K#TELBGT` does): campaign `SOA`, its default tables again (`STARTARE` = AR0602), `BALDUR`/`WORLDMAP`,
    the hash changes; then `MoveToCampaign("ToB")`: `TOB`, `BALDUR25`, expansion 5 (the server's expansion
    step).
- `Bg1RealDataTest.*` (`GEMRB_TEST_BG1=<BG:EE folder or EET install>`): passes on both
  `gamedata/bgeesod` (GameType bgee) and `gamedata/eet`; new `SiegeOfDragonspearWhereTheGameHasIt` (BG:EE
  with SoD merged starts SoD in `BD0120` with 64 000 XP; without the campaign the command is refused).
- `gemrb-sim -s GameType=bg2ee -s GamePath=<EET> --new-game --party IMOEN --campaign BG1 --ticks 1500`:
  `0x1E4E3DA20AC90565` on every run; `--campaign SOD`: `0x250FEEFCA33F53DE` on every run.
- The BG2 goldens are unchanged (`run-valhalla-smoke.sh`: party `0x47CD69EE89283868`, combat
  `0x059F9AF3FFAE1A86`; `gemrb-sim`: all checkpoints match).

Headless script complaints on EET in the first 1500 ticks: `SetCutSceneBreakable` not implemented (SoD),
`CLABMA07.2da` and `vcremap.2da` missing (harmless).

## What is missing

In rough order of need:

1. **Playing through**: only the starts and the transitions as actions are tested. The BG1 chapters, SoD's
   own start from a BG1 save (EET runs SoD inside the BG1 campaign), the `K#TELBGT` party move and NPC
   continuity, and ToB's start from a real SoA end need play-tests (or saves near those points).
2. EET's GUI is EE Lua (`M_K#EET.lua`): continuous chapters and journal (chapters 1–22), chapter text
   screens, the campaign start screens. GemRB's Python GUI has its own; the journal's chapter numbering and
   the chapter screens on EET are unchecked.
3. `SAVE_DIR` per campaign and the "Active Campaign" ini setting: not done (one save folder).
4. `SetCutSceneBreakable` and other EE-only actions EET's scripts use, as a longer headless run reports them.
5. Black Pits (`BP1`, `BP2`) and the tutorial: not offered.
6. The 5e mod on EET: installs and runs (below); not played by hand.

## The 5e mod on EET (installed, 2026-12-18)

The mod (`baldurs-gate-5e`, from commit 0af4025) installs on EET: all twelve components (5, 0, 10–100) without
warnings, in about three minutes. What changed in the mod (its `docs/engine/gemrb-target.md`, "How the mod edits the
game"):

- The generator reads an **export of the EET install** (`Bg5e.Generator export`, taken before the mod goes in) and
  converts its own files by rule; it writes **in-place patches** instead of whole files: table cells by row and column
  name, guarded byte patches for creatures, items and spells. EET's changes stay (its `HPCLASS` row `FERALAN`,
  EET_end's dialogue renames in the creatures).
- Coverage on EET: 7592 creatures as monsters (3129 of the 3471 BG2:EE lacks, 1437 of them SoD's), 235 companion
  files (BG1's and SoD's companions are companions, not monsters), 498 weapons and armour (101 EET-only), 58 spell
  files (the 35 conversions and their copies; BG1's and SoD's casters use the same spell files).
- The global blocks go into `BALDUR` (BG1, SoA), `BDBALDUR` (SoD) and `BALDUR25` (ToB).

**Reinstall:** `gamedata/ml/reinstall-eet.sh` (next to `reinstall.sh`, outside the repositories): exports
`gamedata/eet` to `gamedata/eet-export` if needed, copies EET to `gamedata/eet-5e` (archives, movies and music
hard-linked: WeiDU never writes them), generates into the copy's `bg5e/generated` and installs.

**Tests:** `Eet5eRealDataTest.*` (`GEMRB_TEST_EET5E=<EET with bg5e>`, `--gtest_filter='Eet5eRealData*'`):

- `BaldursGateStartsAtLevelOneUnderThe5eRules`: a two-seat BG1 game in Candlekeep (`BG2600`, `BALDUR`) with the 5e
  switches on; the human mage and dwarf fighter at level 1 with XP 0, base HP 6 and 10 (the 5e die), maximum HP die
  + CON modifier, THAC0 18, 5e save modifiers (ability + proficiency where the class has it); 900 ticks later the
  short rest block has run (`B5SRGIV`, `B5SREST` known); both runs give the same hash.
- `BaldursGateAndSiegeOfDragonspearContentIs5e`: BG1's gnoll and Tazok and SoD's Korlasz and Caelar have the
  numbers of the mod's `monsters-5e.csv` (HP, AC, THAC0, five saves); Khalid (BG1 companion) has 5e HP 13 and THAC0
  18; SoD's `BDSW2H02` deals 2d6; Fireball (`SPWI304`) is 8d6 with a breath (DEX) save in every ability; `HPCLASS`
  keeps EET's `FERALAN` row.
- `SiegeOfDragonspearRunsTheModsBlocks`: a SoD game (`BD0120`, `BDBALDUR`) runs the mod's blocks.
- `CampaignsFollowOneAnotherUnderTheMod`: BG1 → SoA (`AR0602` start again) → ToB (`BALDUR25`, expansion 5), where
  the mod's block runs again; the 5e rules stay on; the same hash twice.

An `.hall` built from the modded install with `make-bg2ee-hall.sh` (4.8 GB; 20 373 game files) passes `valhalla
check` (server replay and rollback) in the lobby.

### Before (analysis of the mod as it was)

On a scratch copy of the EET install (archives hard-linked), with the mod as it is
(`--force-install-list 5 0 10 20 30 40 50 60 70 90 100`, data generated `--engine gemrb` from BG2:EE):

- Component 5 (GemRB target) refuses EET (`REQUIRE_PREDICATE GAME_IS ~bg2ee~`), so every other component then
  fails its engine check (the generated data is GemRB's). Nothing installs.
- With only that predicate widened to `~bg2ee eet~` (in the scratch copy), **all twelve components install**
  (5, 0, 10–70, 80, 90, 100), and `gemrb-sim` runs BG1, SoD and SoA new games on the result for 1500 ticks
  without a crash. So the WeiDU side is close; the data is not:
- **The mod copies whole files generated from vanilla BG2:EE**, which on EET overwrites what EET changed:
  62 of the 113 generated 2DAs are EET-changed files (`XPLEVEL`, `HPCLASS`, `ALIGNMNT`, `ABCLASRQ`, `ABDCDSRQ`,
  `ABDCSCRQ` and the 56 `K_*_*` kit-by-race tables), 186 of the 4474 monster CREs, 1 of 113 companion CREs
  and 13 of 397 items (`SW1H01`, `BLUN02`, `PLAT08`...). EET_end alone patched 8206 CREs (dialogue renames such
  as `IMOEN2_` → `IMOEN2J`), so a vanilla copy undoes them. On EET the generator has to read the EET install
  (or the mod patch in place) instead.
- **BG1 and SoD content is not covered**: EET has 3471 creatures (1526 of them SoD's `BD*`), 674 items
  (452 SoD) and 353 spells (226 SoD) that BG2:EE does not; none get 5e numbers (monsters, weapons and armour,
  spell dice and saves).
- **Scripts**: the mod extends `BALDUR.bcs` only; SoD's world script is `BDBALDUR` and ToB's `BALDUR25`, so
  the racial, refresh, short-rest, choices, basics and cantrip blocks do not run in a SoD-started game (or in
  ToB).
- Kits and classes: EET's `kitlist.2da` has the same 42 kits as BG2:EE's; BG1 has no kits or classes of its
  own to add.

## The other routes (for the record)

Before SoD was available the options were: (b) our own BGT/EET-like merge (not sensible) and (c) BG1 as a
game of its own (`GameType bgee`), chained to a BG2 game at its end. (c) still works on `gamedata/bgeesod` and
now includes SoD as a campaign, but EET gives one continuous game, so it is the route.
