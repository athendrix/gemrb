# Baldur's Gate 1 on the fork: EET and the other routes

The goal: one game holding BG1, Shadows of Amn and Throne of Bhaal, under the 5e rules, played co-op
through one Valhalla `.hall`. This page records what was found (2026-12-18), what the fork does now
and the plan.

## The data

- **The user's BG1**: Baldur's Gate: Enhanced Edition **2.7.3.0** (GOG, 64-bit, `goggame-1207666353`),
  English plus the usual EE languages. **No Siege of Dragonspear**: no `sod-dlc.zip`, no `movies/sodcin*.wbm`,
  no `BD*` areas. `data/BDTP_DLC.BIF` is only the base game's SoD teaser content.
- **The user's BG2**: BG2:EE 2.7.3.0 (GOG), the same patch level, as EET wants.
- Both ship `campaign.2da` with columns but **no rows** (the EE Lua start screens add the campaigns).

## The routes

### (a) EET on a copy of BG2:EE (preferred, blocked)

EET (Gibberlings3/EET, cloned from GitHub without trouble: no network host was blocked) imports every
BG:EE resource into BG2:EE, renames the clashing ones (BG1's `AR2600` Candlekeep becomes `BG2600`), merges
the world maps, journals and chapters, and adds `campaign.2da` rows (`BG1`, `SOD`, `SOA`, `TOB`, `BP1`, `BP2`,
`TUT`) whose tables give each campaign its own start, party, banter and dialogue tables.

**EET requires BG:EE with Siege of Dragonspear.** It is not optional:

- `EET/lib/bgee_dir.tph` accepts a BG:EE folder only if `movies/sodcin05.wbm` exists (the GOG/Steam SoD
  also needs Argent77's DLC Merger first);
- the importer patches SoD resources by name without `IF_EXISTS` (about 990 references to `BD*` files, e.g.
  `COPY_EXISTING ~BDBALDUR.BCS~` in `lib/bg1_BCS.tph`, `sodmap.wmp`), so faking the marker would only move
  the failure into the middle of a long install.

So EET cannot be installed from this BG:EE. Everything else it needs is here: WeiDU 25100 (EET wants a
64-bit WeiDU ≥ 251 on a case-sensitive file system), a clean BG2:EE 2.7.3.0 to copy (without its stray
`gemrb_path.txt`), and the disk (EET wants 4.8 GB free during the install, 2.65 GB after). EET plays SoD
between BG1 and SoA (its end-of-BG1 transition goes to Korlasz' tomb); skipping SoD would be a tweak on top.

### (b) Our own merge (BGT/EET-like)

Re-doing what EET does: renaming clashing resources, rewriting every script, dialogue and area that names
them, merging world maps, journals, chapters, NPC continuity. EET is years of work by several people;
redoing it is not sensible. **Not recommended.**

### (c) Chained campaigns: BG1 as its own game, then BG2 (works now)

GemRB runs BG:EE as a game of its own (`GameType bgee`) on the same fork, simulation and 5e rules code.
The trilogy then is two games in sequence, as the original BG1→BG2 import was: play BG1 on the BG:EE data;
at its end the party (characters, items, chosen globals) is exported and a SoA game is started with it.
For Valhalla both games' data go into the `.hall`, and the session server switches game data at the
transition.

What it costs: the end-of-BG1 transition (export the party, start SoA with it: the session already imports
characters, `ImportFile`), carrying BG1's choices that SoA reads (EET's continuity is richer: NPC states,
journal), a second set of 5e mod tables for BG:EE (the mod's GemRB target accepts only BG2:EE today), and two
games' data in the `.hall` (about 3.2 GB more). It needs no SoD.

## What the fork does now

- **BG:EE in the fork** (route c): a new game starts in **Candlekeep (`AR2600`)**, natively and in a
  headless Valhalla session, deterministically:
  - `gemrb-sim -s GameType=bgee -s GamePath=<BG:EE> -s GameLanguagePath=lang/en_US --new-game --party IMOEN
    --ticks 3000` enters `AR2600` and gives the same hash on every run (`0x94D62ACD8FF0ABF2` at tick 3000).
  - Test `Bg1RealDataTest.ANewGameStartsInCandlekeep` (`GEMRB_TEST_BG1=<BG:EE or EET folder>`, run alone with
    `--gtest_filter='Bg1RealData*'`): a two-seat session, `NewGame` campaign 2 (Baldur's Gate), two characters
    made by the seats, the host starts: `AR2600` (`BG2600` on EET), XP 0 and level 1 (BG1's `START_XP`, not
    SoA's 89000), the first save made, 900 ticks of the prologue run, two replicas end on the same hash.
    `ThroneOfBhaalIsNotBaldursGate`: BG:EE refuses a ToB game.
- **`campaign.2da`** (for EET; `core/Campaign.*`, GemRB upstream's META issue #164 lists it as missing):
  - a campaign row's tables replace the default ones (`GameData::LoadTable` aliases: EET's BG1 reads
    `BGSTARTA` for `STARTARE`, `BGSTARTP` for `STARTPOS`, `BGDIALOG` for `PDIALOG`, `BGBANTER` for `INTERDIA`,
    `BGYEARS`, `BGCLATXT`, `BGRACTXT`, `STWEAPON` for `25STWEAP`...). The default names are the first row's
    values (the column's name where it has `*`). SoA and ToB keep GemRB's own expansion handling (no tables
    replaced);
  - `Interface::SelectCampaign(name, newGame)`: a new game records the campaign in the GAM
    (`Game::CurrentCampaign`, already read and written by `GAMImporter`), with its world script and world map;
    loading a save selects the save's campaign;
  - **`MoveToCampaign`** is implemented (it was a stub that only swapped the world map and never ended):
    EET's BG1 ends with `MoveToCampaign("SoA")`, its SoA with `MoveToCampaign("ToB")` (in place of
    `MoveToExpansion()`, so ToB also runs the expansion step);
  - the state hash covers the campaign only when one is set: every existing hash stays.
  - Tests: `CampaignTest.*` (demo data with an EET-like `campaign.2da`).
- **Sessions**: `NewGame` `ints[0]` 2 is Baldur's Gate (refused when the game has neither a BG1 campaign nor
  is BG:EE); the `Session` event's campaign 3; `gemrb-sim --campaign NAME` for a native headless new game.
- **Found on the way** (every game): the head-turn animation of the `VHR` character animations chose its
  variant (`g12` or `g18`, of different lengths) with the cosmetic RNG, but its length ends the simulation's
  stance (S2's stance clock): a BG:EE game idling in Candlekeep diverged between runs (the protagonist's
  stance clock, 46 or 56 ticks). The variant now follows the orientation.

## What is missing for EET (once it can be installed)

In rough order of need; none of it can be checked without an EET install:

1. The native start screen (bg2 `Start.py`/`Start2.py`) offering the campaign (BG1, SoA, ToB) and calling
   `SelectCampaign`; the Valhalla lobby's button for campaign 2 (`ValhallaStart.py`). The session server and
   `gemrb-sim` take it already.
2. Character creation for BG1 under EET: BG1's class and race texts (`BGCLATXT`, `BGRACTXT` are aliased
   already), its starting gear (`STWEAPON`), no SoA kits/items the BG1 game shouldn't give.
3. EET's GUI is EE Lua (`M_K#EET.lua`, `M_K#GUI.LUA`): continuous chapters and journal, chapter text
   screens, the campaign start screens. GemRB has its own Python GUI, so these need Python counterparts
   (chapter screens via `chapters.2da`/`TextScreen`, the journal's chapter numbers 1–22).
4. `SAVE_DIR` per campaign (the EE engine's save folders) and the "Active Campaign" ini setting: not done.
5. The BG1→SoA transition's movie and party move (EET's `K#TELBGT`), NPC continuity scripts: should run as
   plain scripts; to check.
6. EE-only script actions and triggers EET's BG1 scripts use (e.g. `StartCutSceneEx`, already in GemRB);
   an EET install's script and dialogue errors in a headless run will list the rest.
7. The 5e mod installed on top of EET (the mod supports EET on the EE target; its GemRB target accepts only
   BG2:EE: lift that once the fork plays EET).
8. Valhalla: an EET install is one BG2:EE game folder, so the converter and `.hall` work as for BG2:EE
   (larger: about 2.7 GB more).

## Plan

- **If the user gets Siege of Dragonspear** (any store; GOG/Steam need DLC Merger on BG:EE first): install
  EET on a copy of BG2:EE (`weidu --use-lang en_US EET/EET.tp2` in the copy, the BG:EE + SoD folder as its
  argument), point `GEMRB_TEST_BG1` at it, and work down the list above; the tests above already switch to
  EET's area names and the BG1 campaign.
- **Without SoD**: route (c). Next steps: the 5e mod's GemRB target on BG:EE; BG:EE in the session's lobby
  and client; the BG1→SoA transition (party export, a SoA game started with it, chosen globals carried); both
  games in one `.hall`.
- Route (b) is not planned.
