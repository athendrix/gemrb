# athendrix/gemrb: fork architecture

This fork departs from upstream GemRB's goal of reproducing the original engine's behaviour exactly.

## Guiding principle

**The core logic is deterministic; the view is derived from it, and need not be deterministic.**

The simulation is a pure function of its starting state and the command stream. Everything a player sees or hears is
computed *from* the simulation's state and may differ per machine (frame rate, interpolation, effects quality,
cosmetic randomness, camera, UI). Information flows one way: commands in, state out. Nothing presentational may ever
influence the simulation: not frame timing, animation progress, the camera, the screen size, audio, wall-clock time,
the GUI's own state, or the cosmetic RNG.

Holding to this solves whole classes of problems before they happen: multiplayer needs only commands on the wire;
desyncs are detected by a state hash, and the per-section hashes say where; saves, rollback, replays and late join are
the core state plus commands; weak devices can drop frames or effects without changing outcomes; and the whole game is
testable headless against golden hashes. It is also Valhalla's model (server modules deterministic, clients derived).

Treat any change that lets presentation reach back into the simulation as a design error, not a bug to patch around.
The hardest fixes so far were exactly such leaks inherited from the original engine: hits landing on an animation
frame (S2), "on screen" meaning the local camera (S3), the GUI mutating game objects directly (S3), and effects sharing
the gameplay RNG (S1).

## Goals

1. **A lean simulation**, separate from presentation: game rules advance in fixed ticks from commands only, with no
   rendering, audio, GUI or wall-clock input. It is **deterministic**: the same starting state and the same command
   stream give bit-identical state on every machine, so it can run in lockstep or replicated with rollback (e.g. as a
   Valhalla session server) and be checksummed.
2. **Presentation derived from simulation state**: animation frames, projectile visuals, particles, sound, camera and
   GUI read the simulation and never write it; anything that changes the game goes through a command.
3. **A first-class controller mode**, so every seat can play with a pad (split-screen).
4. **D&D 5e rules support** for the companion mod at github.com/athendrix/baldurs-gate-5e: spontaneous casting, 5e
   saves, advantage, multiclass level choice.

Upstream merges stay possible for as long as practical; keep changes in focused commits and prefer new files over
scattering edits.

## Background: what ties simulation to presentation today

From an audit of master `56871aa` (paths relative to `gemrb/`):

- **Combat timing follows drawing:**
  - attacks fire when the animation reaches frame 8 (`core/Scriptable/Actor.cpp:7917-7933`), with animation frames
    advanced by milliseconds while drawing (`core/Animation.cpp:89-108`, `Map::DrawMap` → `Actor::UpdateDrawingState`);
  - stance changes fire at animation end.
- **Wall-clock time:**
  - projectiles move by `GetMilliseconds()` (`core/Projectile.cpp:744-753`);
  - visual-effect and particle lifetimes;
  - fades and shakes gate scripts (`core/GlobalTimer.cpp:108-163`);
  - `DisplayStringWait` waits for the sound's length (`core/GameScript/GSUtils.cpp:544-559`);
  - the A* timeout is 15 s of wall clock.
- **Random numbers:**
  - one `thread_local` `std::mt19937_64` per thread, seeded from the clock (`core/RNG.cpp`);
  - ~114 `RAND` sites plus ~110 `Roll`/`LuckyRoll` sites, mixing gameplay with cosmetics and local-option-gated sounds.
- **Threads:** pathfinding workers (`core/PathFinderScheduler.*`; a synchronous mode exists: 0 threads, `immediate`).
- **Floating point:** `hypot`/`sin`/`cos`/`atan2`/`pow` in distances, ranges, movement and projectiles (`core/Core.cpp`,
  `core/Geometry.cpp`, `core/PathFinder.cpp`, `core/Scriptable/Movable.cpp`, `core/Projectile.cpp`): these can differ
  between libm implementations.
- **Ordering:** unstable `std::sort` of actors by Y (`core/Map.cpp:2444`); a pointer-ordered `std::set<Spawn*>`
  (`core/Map.cpp:3074`).
- **Simulation state held in GUI and local settings:**
  - pause and cutscene flags in `GameControl`;
  - the "current area" follows the local selection;
  - effects and projectiles update only for the current area;
  - difficulty and other local options read by rules code.
- **State changed outside the action queue:**
  - ~85 Python `GemRB.*` functions (`plugins/GUIScript/GUIScript.cpp`);
  - per-frame dialogue choices (`core/Interface.cpp:1915`);
  - immediate side effects of clicks in `GameControl`.

## Target structure

```
                 commands (tick-stamped)
 input → GUI/controller ─────────────────────► Simulation (core rules)
           ▲                                    │  advances 1 tick at a time
           │ reads                              │  deterministic; owns all game state
           └──────── Presentation ◄─────────────┘  emits events (sound at x, text over actor, ...)
                     (animation, projectiles, particles, audio, camera; local, non-deterministic)
```

- **Simulation clock:** a fixed tick (15 Hz is the original game-time unit; movement already uses `game->Ticks`).
  Animation *timing* that matters to rules (attack frame, casting duration) is computed in ticks by the simulation from
  animation metadata; presentation interpolates the visible frame from the simulation's "animation started at tick T"
  state.
- **RNG:** `SimRNG` (seeded per game, stored in saves, used only by simulation code) and `CosmeticRNG` (unseeded,
  presentation only). No other source of randomness in the simulation.
- **Commands:** a serialisable `Command` (actor, verb, arguments; most map onto existing script action strings) applied
  at a given tick. GUI and Python functions that mutate state become command producers.
- **Determinism harness:** a headless runner (based on `tests/core/LiveGameFixture.h`) that loads a game, applies a
  scripted command stream for N ticks, and produces a **state hash** over a canonical serialisation of simulation
  state. A test runs it twice (and with different frame rates and thread settings) and compares the hashes.
- **Floating point:** replace libm transcendental calls in simulation code with deterministic implementations (integer
  or table-based distance and angle helpers), or confine them to presentation.

## Stages

| Stage | Content | Done when |
|---|---|---|
| S1 Foundations | `SimRNG`/`CosmeticRNG` split; synchronous pathfinding forced in deterministic mode; stable actor ordering; state hash; headless determinism harness and test | The harness runs the demo game twice with the same commands and gets equal hashes — **done** (see S1 notes) |
| S2 Clock | Rule-relevant animation timing, projectiles, visual-effect lifetimes, fades and waits moved onto ticks; local options that change rules moved into game state | The hash is equal at different render frame rates (including no rendering) — **done** (see S2 notes; the camera-dependent script ticking moves to S3) |
| S3 Commands | Command type; GameControl and dialogue produce commands; Python mutators routed through commands | No game state changes outside command application in a test run — **done** for the GUI click paths, dialogue, pause, action bar, inventory/containers, spellbook, stores, rest, world-map travel, map notes, variables, console/cheat functions and level-up stats (enforced by tests); peer allowlist; screen-reading script actions on simulation state; pending commands saved. Chargen stays local by design; a few mutators remain (see S3 notes) |
| S4 Math | Deterministic replacements for hypot/trig in simulation code | Hash equal across Linux/glibc and Windows builds — **done** on Linux (GCC and Clang give the golden hashes, see S4 notes) and wasm32-wasip1 (gemrb-sim under wasmtime, see S5 notes); a Windows run of the golden-hash test is what remains |
| S5 Split | Simulation compiled and runnable without SDL video/audio/Python; presentation as a separate layer | A headless simulation binary steps the demo game — **done** for the server side: `gemrb-sim` runs the golden scenarios natively and as WebAssembly with identical hashes, and the Valhalla session server (`gemrb-valhalla-server.wasm`) turns seat commands into per-seat views and events (see S5 notes, [VALHALLA.md](VALHALLA.md)); the client side of the presentation split remains |

### S1 notes (status)

Done (branch `sim-foundations`):

- **Deterministic mode** (`core/Determinism.h`): config `DeterministicMode=1`, `DeterministicSeed=<n>`, or
  `Interface::SetDeterministicMode()`. Forces `PathFinderScheduler` to 0 workers + `immediate`, drops the A*
  wall-clock timeout, seeds each new `Game`'s RNG with the fixed seed and restarts the `Scriptable` global ID
  counter per `Game` (script staggering is `Ticks % 16` against the global ID, so IDs must not depend on what the
  process created earlier).
- **RNG** (`core/RNG.h`): portable xoshiro256\*\* with its own unbiased range mapping (no `std::*_distribution`).
  The simulation RNG is a `Game` member (`Game::GetSimRNG()`) behind `RAND`/`RandomFlip`/`RandomPoint` and so
  `Roll`/`LuckyRoll`; the cosmetic RNG is thread-local and clock-seeded (`CosmeticRAND`, `CosmeticRandomFlip`,
  `CosmeticRandomPoint`, `CosmeticRoll`). 39 `RAND`-family and 2 `Roll` sites moved to cosmetic (particles,
  animation frames/cycles of actors, area animations and projectiles, ambient audio, screen shake, GameControl debug
  keys, selection/command/existence/hit/armour sounds, verbal-constant and 2DA sound choice, `HandleActorStance`
  head-turn because it runs from the drawing path, cynicism and used-item feedback strings); 73 `RAND`-family and
  ~110 `Roll`/`LuckyRoll` sites stay on the simulation RNG.
  Uncertain, kept on the simulation RNG: the idle head-turn in `Actor::IdleActions` (sets the stance from the
  simulation tick), `GemRB_GetRumour`/random-encounter area choice in GUIScript (rules reached from Python),
  `FindOffScreenPoint` (uses the viewport, see S2), `Interface::GetResRefFrom2DA`, `SrcVector::RandomRef`.
- **Ordering**: actor queues sort by Y with the global ID as tie-breaker; spawn points are checked in actor order.
- **State hash** (`core/StateHash.h`): FNV-1a 64 over a canonical little-endian serialisation; coverage and gaps are
  listed in the header. `ComputeStateHash(game, &sections)` gives a hash per named part: `game/{core,rng,vars,
  runtime,journal,worldmap,stores}`, `map X/{core,vars,runtime,fog,projectiles}` and per actor
  `…/actor I NAME/{core,spellbook,pcstats,vars,runtime}`, children before their aggregate. `runtime` collects what no
  IE save format stores (global ID, Ticks, actions, waits, script timers, pending triggers, stored object references,
  path, stance, pre-rolled saves). Covered since `sim-saves`: spellbooks, PC stats, journal, world map area status,
  stores in memory, projectiles in flight (identity, position, target), script timers, triggers, info points and
  traps, LastAttacker & co., fog of war (explored bitmap).
- **Saves** (`core/SimulationSave.h`, branch `sim-saves`): every save folder gets a 76-byte sidecar `gemrbsim.dat`
  (magic, version, flags, seed, xoshiro state, exact GameTime in ticks, RealTime, the Game's tick counters). A sidecar
  rather than a GAM extension: the original engines and GemRB's own save list ignore unknown files, and no GAM
  reader is touched. Loading applies it only in deterministic mode (normal play keeps rerolling on reload), only
  if its game and real time match the GAM, and in two steps: `Apply()` in `Interface::LoadGame()`, then `Commit()`
  after entering the game, because recreating the area's actors draws from the RNG (every `Actor` rolls its saving
  throws in its constructor) and those draws already happened before the save. Old saves load reseeded.
- **Harness** (`tests/core/DeterminismHarness.h`, `Test_Determinism.cpp`): fresh demo load, two recruited
  protagonists, tick-stamped commands, a `Tick()` mirroring the simulation part of `GlobalTimer::Update()` +
  `GameLoop()`; two runs give equal hashes at every checkpoint (450 ticks in the test, 4000 checked by hand).

Remaining / found on the way:

- Save/load (`Test_SimulationSave.cpp`): the RNG round-trips exactly, saving changes nothing, and right after loading
  every part equals the saved game except the `runtime` parts (action queues, per-object Ticks, waits, trigger
  countdowns, internal flags, stances, destinations, pre-rolled saves, pending triggers), party members' `core`
  (the fist slot is not saved, so its equipped state resets) and `pcstats` (the GAM keeps four of the eight quick
  weapon slots). Continuing with the same commands then diverges (stopped walks, scripts on other ticks, so the RNG
  is drawn in another order): replay equality across a load needs the runtime state saved too (a later sidecar
  version: per-object ticks and actions keyed by global ID, which the deterministic ID counter makes stable).
- The harness drives the simulation without drawing, so the drawing-path rules (attack at animation frame 8,
  stance changes at animation end) never fire in it; attacks therefore do not land in the test. That is S2.
- Pause lives in `GameControl`; the harness lifts it every tick (the demo's `IncrementChapter()` pauses for the
  chapter screen). `Map::InitActors()` is skipped with `UseAsLibrary`, so the harness sets actors' maps itself.
- `Game::AdvanceTime()` runs a GUI script on every hour boundary; the harness avoids crossing one.
- Not yet hashed: global NPCs outside loaded maps, spawn points, map notes, saved/planar party locations,
  familiars, bestiary (area effects and GlobalTimer are hashed since S2).
- Found while hashing spellbooks: `Spellbook::DepleteSpell(type, page, slot)` indexes `spells[page][type]` (swapped),
  an upstream bug, left alone. The `Game.h` comment on `simRNG` ("not yet stored in saves") is stale; it is left for
  the S2 merge, which owns `Game.*`.
- Sim RNG accessed only from the main thread; worker-thread `FindPath()` does not draw from it (keep it that way).

### S2 notes (status)

Done (branches `s2-clock`, `s2-wrapup`):

- **One simulation tick**: `Game::SimulationTick()` is the simulation part of a tick (fade/shake counters, then
  unless paused or held by a fade/shake: fog, effects and projectiles of *every loaded map*, game time,
  banter/comments, `UpdateScripts()`); `Interface::GameLoop()` and the harness call it. Pause (`DF_FREEZE_SCRIPTS`)
  and cutscene state live in `Game` (`IsPaused()`, `InCutscene()`); `GameControl` forwards its flag accessors there.
  `GlobalTimer::SimTick()` counts fades and shakes down one per tick (they hold the scripts);
  `GlobalTimer::UpdatePresentation()` pans the viewport and applies the shake offset by the wall clock.
  The hourly `Clock` GUI call, the death window and the party-reform window are skipped without GUI scripts.
  `Map::InitActors()` also runs with `UseAsLibrary`.
- **Stance clock** (`Movable::GetStanceTicks()`): ticks the current stance has played, restarted by a new stance or a
  new one-shot (swing, hit, death...). `Actor::UpdateActorState()` gets frame count/fps/once from the animation
  metadata (`GetStanceAnimInfo()`), frame = ticks × fps / 15: the attack projectile leaves at frame 8 (half the
  frames for short animations), one-shot stances end after their last frame, both in the tick.
  `AdvanceAnimations()` shows that frame for one-shot stances; looping stances and the dead keep wall-clock frames.
- **Drawing-path rules moved into the tick** (`Map::UpdateShownArea()`, current area only, as only it was drawn):
  hibernating actors the party does not see (`IF_TRIGGER_AP`, `HibernateIfAble()`), PST `spawn.ini` checks.
  `TickScripting()` uses `Actor::SimRegion()` (the stance animation's area) instead of the drawn `DrawingRegion()`.
- **Projectiles** travel by their own tick count (`Projectile::SimMilliseconds()`); **`DisplayStringWait`** waits for
  the sound header's length, not the audio driver's answer.
- **Rule options** (`Game::ruleOptions`): difficulty, Nightmare/Story Mode, Heal Party on Rest, Suppress Extra
  Difficulty Damage, 3E sneak attack, crit-hit shake, Gore, Detail Level, Bored Timeout, Weather; copied from the
  config at game creation and by `UpdateActorConfig()` (which `GemRB.SetVar` calls, so the options UI works;
  `UpdateActorConfig(false)` applies the game's own options to the caches). Random treasure keeps both tables
  (normal, Nightmare) and picks by the game's option; choosing new weather (RNG, read by the `Weather` trigger)
  moved from drawing to the tick (`Game::UpdateWeather()`).
- **Visual effects** (`ScriptedAnimation`, VEF cells on areas and actors): `ScriptedAnimation::SimTick()` runs the
  start delay (frames of the cell's rate, at least a tick), the onset/hold/release phases (each its animation's
  frame count, frame = ticks × FrameRate / 15), explicit durations, fade-out and the release of inactive
  effect-owned cells; `Map::UpdateVisualEffects()` ticks the area's and its actors' cells from
  `Game::SimulationTick()` (also while a fade or shake holds the scripts, not while paused) and drops expired ones;
  VEF cells are created when their start time comes, in the tick. Drawing only shows them (one-shot phases at the
  clock's frame, looping ones by the wall clock; lights and sounds). `Map::HasVVCCell()` uses the clock's frame.
- **Hash** (`StateHash.h`): `game/options`; `game/runtime` adds pause, cutscene, rest-until-healed and the
  `GlobalTimer` fade/shake counters; `game/core` the weather bits; actor `runtime` the stance clock and visual
  effects; per map `projectiles` the travel clock and a new `vfx` part.
- **Sidecar** (`gemrbsim.dat` version 2): tagged chunks after the version 1 prefix (unknown ones skipped, version 1
  files still load): `GAME` (pause/cutscene/rest flags, fade and shake counters), `OPTS` (rule options), `CLKS`
  (stance clocks by global ID), `SCRP` (prototype: Ticks, AdjustedTicks, ScriptTicks, IdleTicks, wait counter and
  script timers of the game and every object in the loaded areas, by global ID, checked against the scripting
  name). Visual effects and projectiles in flight are in no save format and stay out (effects recreate their
  overlays). In deterministic mode a new `Game` starts without the previous game's fades and shakes.
- **Continuation after loading** (`Test_SimulationSave`): global IDs come back the same; with the script clocks
  restored the RNG and the globals follow the never-loaded run for 11 and 15 ticks (they diverged on the first
  tick before). The rest of the gap is the state no format keeps: action queues and current actions (a random walk
  in progress is lost), destinations, paths, stances, pending triggers, pre-rolled saves, the fist slot.
- RNG moves: idle head turn in `HandleActorStance()` back to the simulation RNG (it runs in the tick now); footstep
  sound choice to cosmetic (it was gated by the wall clock and broke equality with slow frames).
- **Tests** (`Test_Determinism.cpp`): a delayed one-shot visual effect on an actor and one on the area expire after
  the frames their data gives, at the same tick and with equal hashes at 0/1/3 frames per tick; 0/1/3 presentation
  updates per tick and slow frames (real time passing) give equal hashes, in the walking scenario and in combat that
  kills a rabbit (HP asserted); with an injected 12-frame attack animation (`CharAnimations::SetStanceAnimation()`,
  the demo has none) the projectile leaves 8 ticks into the swing, the swing ends after 12 and drawing shows the
  clock's frame; an hour boundary runs headless; options are game state. Also fixed: a second `Interface` per process registered effect opcodes twice, so later live test
  suites resolved `Damage` to nothing and crashed on the first weapon hit.

Timing approximations:

- Frame = ticks × fps / 15 (default tick rate): at the default rate and 15 fps one frame per tick as before (attack
  at +8 ticks, a 12-frame swing ends at +12); a changed game speed (`ticksPerSec`) now scales animations with it.
- A new swing/hit always restarts its animation (it used to continue a still-playing one); the hit frame check is
  `>=` instead of `==`, so a projectile never waits a whole loop.
- An attack whose stance is overridden (e.g. by walking) still fires at frame 8 of whatever stance follows, as the
  drawing-based check did.
- Projectile clock: whole milliseconds per tick (`Ticks2Ms`), no time passes while paused or held by timestop.
- Visual effects: the fade-out (PST ice dagger) steps once per tick after the hold phase (it stepped once per drawn
  frame); a timestop freezes a cell's phases but not its start delay, as before; cells of actors and areas that are
  loaded but not shown now age and expire too (they used to wait until drawn).

Remaining (for S3 and later):

- `TickScripting()` still forces script runs for actors inside the local **viewport** (and inhibits neutrals outside
  it): rules depend on the local camera; needs a party-visibility criterion (S3/multiplayer) — done in S3.
- Drawing still clears `WB_INCREASESTORM` when weather particles were drawn (the `Weather` trigger can see that bit).
- `Animation::IsFreezed()`-style pause checks in presentation read `Game::IsPaused()`; area animations, particles,
  weather particles and the looping frames of visual effects stay wall-clock (cosmetic).
- Saves: action queues, current actions, pending triggers, stances, destinations and paths (see continuation above).
  Rule options from a save override the local config only in deterministic mode; normal play keeps reading the
  config into the game when a game is created.
- The harness still unpauses every tick (a player dismissing GUI pauses such as text screens); the demo's rabbits get
  scripting names and the protagonists THAC0 0 in the combat setup.

### S3 notes (status)

Done (branch `s3-commands`):

- **Command** (`core/Command.h`): seat, per-seat sequence, tick, verb, actor global IDs, target global ID, action
  text, point, four ints, resref, flags. Verbs (numbers are wire format, append only): `Action` (a script action per
  actor; flags pick replace/append/in-front, stop first, clear modal, parameter overrides, target `trigger_clicked`,
  `LastMarked`, open container, dialogue target, PST world-map flag, `Destination` for the paused reticle),
  `UseExit`, `ClickTravel`, `ClickTrigger` (a trigger region's dialogue or script), `DialogChoose`, `Pause`,
  `SetModal`, `Stop`, `SetupQuickSlot`, `SetupQuickSpell`, `SetupQuickItemSlot`, `SetEquippedQuickSlot`, `SwapPCs`,
  `SetFormation`, `UseItem` (untargeted), `ApplySpell` (untargeted innates).
- **Serialisation**: verb, seat, then LEB128 tick, sequence and a presence mask, then only the present fields
  (zigzag for signed values, length-prefixed text ≤ 4096 bytes, ≤ 256 actors); an empty command is 5 bytes.
  Deserialisation is bounds-checked and rejects unknown verbs/fields (peers are untrusted); lists are a count plus
  commands with no trailing bytes.
- **Queue** (`CommandQueue`, a `Game` member): `Game::SubmitCommand()` stamps local input with tick
  `RealTime + inputDelay` (`RealTime` is the number of the next tick; `inputDelay` is 0 locally, a few ticks for
  lockstep), the local seat and the seat's next sequence; `Insert()` takes commands stamped elsewhere (peers,
  replays) and refuses past ticks. `Game::SimulationTick()` applies the due commands first, also while paused, in
  (tick, seat, sequence) order; a `recorder` sees each applied command. Applying (`core/CommandApply.cpp`) looks up
  every ID and only commands party members and creatures with EA ≤ `EA_CHARMED`.
- **What goes through commands**: every `GameControl` click path (moves, formation moves and waypoints, PST world-map
  moves and `NIDSpecial2`, attack, defend, talk, pick pockets/locks, disarm, spell/item at a point or creature, doors,
  containers, travel/trigger regions, exits, `ActOnPC`); dialogue choices (text area and the `DialogChoose`
  variable; a choice names the dialogue's choice serial, so double clicks and late choices are dropped); pause
  (keyboard, pads, `GemRB.GamePause`, minimising, the quit prompt: `Interface::RequestPause`/`TogglePause`;
  `SetPause` stays for script actions and autopause); the Python mutators marked *command* below. Without a running
  game (chargen before entering it) Python-submitted commands apply at once, as no tick would. After application,
  `EF_COMMANDS` runs `GUICommonWindows.CommandsApplied` to refresh portraits and the open window.
- **Selection** stays presentation/seat state (`Game::selected`), decided so because it is per seat; rules still read
  it in a few places (see remaining).
- **Script ticking**: `TickScripting()` forces script runs, and inhibits neutrals' AI without `START_ACTIVE`, by the
  party's sight (visible fog, recomputed every tick) and the explored fog instead of the local viewport;
  `RandomWalk()` pauses out of the party's sight instead of off screen.
- **Enforcement**: `SimulationWriteGuard` — the tick is the write window; armed in deterministic mode it counts writes
  outside it in `Scriptable::AddAction/AddActionInFront/ClearActions`, `Actor::SetModal`, `Inventory::SetSlotItem/
  RemoveItem` and `Game::SetPaused`. The harness feeds its scripted commands and its "player dismisses pauses"
  unpausing through the queue, takes player input between ticks, can check that the state hash right before a tick
  equals the hash after the previous one, and can record or replay. Tests (`Test_Commands.cpp`): serialisation round
  trips and malformed input, queue order, a click changes nothing until its tick at any number of frames (also with
  an input delay), GUI clicks/pause/stop over 120 ticks with 0/1/4 frames per tick give equal hashes with no write
  outside a tick and no change between ticks, the recorded commands sent through their binary form replay on a fresh
  load to the same hash at every tick, and moving the camera does not change the run (it did: the demo's riddler).

Done (branch `s3-finish`):

- **New verbs** (appended, numbers 17–32; the wire format and the existing API are unchanged, the queue's API only
  grew): `PickUpItem`, `DropItem`, `ContainerItem`, `MemorizeSpell`, `UnmemorizeSpell`, `LearnSpell`, `RemoveSpell`,
  `Rest`, `StoreItem`, `PartyGold`, `Travel`, `MapNote`, `SetVariable`, `Script` (with `ScriptOp`), `SetStat`,
  `Batch`. `ApplyCommand()` gained an optional result out-parameter; new: `PredictCommand()`, `CheckPeerCommand()`,
  `IsPeerAllowedAction()`, `CommandQueue::AppliesAtOnce/ApplyNow/FlushDue/StampApplied/NextSequence/Sequences/
  Restore`, members `networked` and `hostSeat`, `Game::RunCommand/GetHeldItem/SetHeldItem/GetHeldItems`.
  Later: `TakeClassLevel` (33, 5e per-class levels, `GemRB.TakeClassLevel5e`, in the level-up `Batch`); the
  client's windows `LeaveContainer` 34, `LeaveStore` 35, `InventoryItem` 36, `PlayerSetting` 37; the M4
  left-overs `ApplyEffect` 38, `PrepareSpontaneousCast` 39, `ConsolidateLoot` 40, `Bag` 41, `JournalEntry` 42,
  `LeaveParty` 43, `EndCutScene` 44; `DismissTextScreen` 45 (a text screen by its server-side serial, CLIENT.md §8a);
  `AssignSeat` 46 (who commands which party member in a session, CLIENT.md §10a); `SetPermissions` 62 (what the host
  allows each seat, CLIENT.md §10b); `EndTurn5e` 63 (ends the current turn of a 5e turn-based fight, 5e/README.md
  "Turn-based mode"), `SwitchTurnBased5e` 64 (retired: the mode is chosen at the new game for the whole run;
  the number stays reserved and the verb is refused from every seat) (CLIENT.md §10); `Prepare5e` 65
  (a free-prepared caster's hotlist, 5e/README.md "Free preparation").
- **Drag state**: the item between drag and drop is simulation state, a per-seat *held item* owned by `Game`
  (hashed in `game/runtime`, saved in the sidecar `HAND` chunk). `PickUpItem` moves it from a slot or the pile at
  the actor's feet into the seat's hand (gold goes to the party at once), `DropItem` places it (swapping puts the
  displaced item in the hand, as before). The GUI's `Interface::DraggedItem` only shows the local seat's held item
  (it no longer owns or deletes it). Chosen over "the drop names source and destination" because the GUI really
  does hold the item in between (swaps, splitting stacks, dropping on portraits, closing the inventory) and every
  seat has its own hand. The drag/drop/container/store logic moved from GUIScript to `core/CommandItems.cpp`.
- **Immediate or queued** (`CommandQueue::AppliesAtOnce()`): GUI-synchronous verbs (inventory, spellbook, stores,
  rest, stats; `GemRB.*` functions that return a result or whose result the GUI reads at once) run through
  `Game::RunCommand()`. In a **local session** (`!networked && inputDelay == 0`), paused or not, they apply at once
  between ticks: stamped for the coming tick like `Submit()`, after applying the commands already due by then, and
  recorded; since nothing else changes the state before that tick starts (commands apply first in the tick), a
  replay applying them at the tick's start reaches the same state (tested: the local run, the same scenario queued
  and the recorded replay give equal hashes at every tick). In a **networked session** they are queued like every
  command; the GUI gets `PredictCommand()`'s answer (the applier's own checks where cheap: spell slots, known
  spells, held item, slot contents) and refreshes on `EF_COMMANDS` (`GUICommonWindows.CommandsApplied`). Not
  restricted to pauses: applying between ticks is replay-equivalent either way. Without a running game (chargen)
  they apply at once, unrecorded, as before.
- **Batches**: `GemRB.BeginCommandBatch()`/`EndCommandBatch()` collect the commands in between into `Batch`
  commands (≤ 4 KiB each, split if longer); locally the parts apply one by one (the GUI reads back between them) and
  the batch is recorded as applied; networked it is queued. `LevelUp.py` (bg2/bg1/iwd level-up) uses it. Chargen of
  a new character stays local: there is no running game, and the finished character enters the game with the party.
  In a session the chargen GUI's character is a description sent as a `CreateCharacter` command, which the server
  checks against chargen's rules and makes from its own dice between ticks (`core/SessionCharGen.cpp`; VALHALLA.md,
  "A new game").
- **Peer safety** (`core/CommandPeer.cpp`): commands of any seat but `hostSeat` pass `CheckPeerCommand()` when
  applied, on every machine alike (reads only game state). `Action`: an allowlist of the script actions the GUI
  generates (`MoveToPoint`, `RunToPoint`, `AddWayPoint`, `NIDSpecial1-9`, `BashDoor`, `PickPockets`, `PickLock`,
  `RemoveTraps`, `UseContainer`, `Spell(Point)(NoDec)`, `UseItem(Point)`, `Attack`, `Interact`, `Dialogue`,
  `EquipWeapon`, `EquipMostDamagingMelee`, `EquipRanged`, `NoAction`, `Wait`, `ProtectPoint`, `Hide`),
  one well-formed call ≤ 512 bytes, no object references but the target by ID (so no `ActionOverride`, no
  `NearestEnemyOf`), actors under the party's control, target in the actor's area, points inside the area, spells the
  actor has, items in the slot used. `Script` only RevealArea and allowlisted actions; `SetVariable` only
  `APPEARANCE`, `TutorialLesson`, `partyScriptsActive`, `Specialist`; no `PartyGold` (stores price and pay their
  trades in `StoreItem`); `SetStat` only the level-up/dual-class/record/spellbook stats within bounds (CLIENT.md
  §10), level gains only to what the XP gives; `ApplyEffect`/`ApplySpell` only the GUI's effects and the spells the
  actor is entitled to, HLAs within the total the levels allow; `LearnSpell` only what a GUI flow teaches (a scroll
  scribed and used up, an innate due, a pick within the known-spell tables); `DismissTextScreen` the open serial;
  `LeaveParty`/`EndCutScene` never; `AssignSeat` only from the host seat; in a session (`CommandQueue::seatOwnership`)
  every command only on the party members assigned to the seat and only what the host allows the seat
  (`CheckSeatPermissions`, CLIENT.md §10b; `SetPermissions` only from the host seat); `TakeClassLevel` single classes of commandable actors (the level-up rules check the rest when
  applied); `Batch` part by part. The appliers bound-check their own arguments (spell types/levels, slots). Rejections
  are logged with the reason. Tests feed ~25 malicious commands and check nothing changes.
- **Screen-reading actions/triggers** (`PartyViewport()` in `GSUtils`): `OnScreen`, `MoveToCenterOfScreen`,
  `RandomTurn`, `FindOffScreenPoint` and `FindEscapePosition` use the original 640×480 view centred on the integer
  mean of the party members' positions in the area, not the camera.
- **Saves**: queued commands are saved (`CMDQ` chunk: sequence counters and the command list in wire form), not
  dropped, so a lockstep save keeps what peers agreed on; held items in `HAND`. Restored by `Apply()` in
  deterministic mode (past-tick commands dropped).
- **Harness**: checkpoints are taken right after the tick, before the player's input (an at-once command belongs
  to the coming tick); `InsertNow` uses the seat's next sequence number.

Remaining (S3 finish):

- The *todo* mutators below; `GameControl::OnCheatKeyRelease()` debug keys still act directly (wrap them as host-only
  `Script` operations); `LeaveContainer` still cleans up empty piles outside a tick.
- Seat→actor ownership is not checked (any seat may command any party member); a level-up `Batch` from a peer is
  bounded (CLIENT.md §10) but not recomputed against the rules; store gold is priced in `StoreItem` (done).
- GUI scripts that the simulation itself triggers (PST maze generation, `Game.py` hooks, dream scripts asking for
  rest) would submit commands on every machine in lockstep: such GUI-from-rules paths need to run on one seat.
- Networked inventory GUIs that drag and drop in one handler (quiver selection, dual-class unequip) see predictions
  until the commands apply; the GUI is eventually consistent, not speculative.
- A held item is restored from a save only in deterministic mode (the GUI drops it into the inventory on closing,
  so saves normally have none).

Python `GemRB.*` mutator inventory (the rest of the 284 functions read state or are GUI/presentation: tables,
views, controls, windows, sprites, sounds, music, tooltips, video options, save-game listing, getters):

| Group | Function → status |
|---|---|
| Actions / action bar | `ActOnPC` → *command* (`GameControl::PerformActionOn`); `ClearActions` → *command* `Stop`; `SetModalState` → *command* `SetModal`; `SetupQuickSlot`, `SetupQuickSpell`, `SetupQuickItemSlot`, `SetEquippedQuickSlot` → *command* (same names); `SpellCast` → *command* (targeted via `TryToCast` → `Action`, untargeted → `ApplySpell`; type −1/−3 only reset the GUI spell-info cache); `UseItem` → *command* (targeted → `Action`, untargeted → `UseItem`); `SetDefaultActions` (iwd2 button defaults), `GameControlSetTargetMode`, `GameControlToggleAlwaysRun`, `SetRadialMenu*` → presentation/seat |
| Party | `GameSwapPCs` → *command* `SwapPCs`; `GameSetFormation` → *command* `SetFormation`; `GamePause` → *command* `Pause`; `GameSelectPC`, `GameSelectPCSingle` → seat state; `GameSetPartyGold` → *command* `PartyGold` (a change, not a total; host only); `LeaveParty` → *command* `LeaveParty` (host only); `IncreaseReputation` → `StoreItem` mode 4; `GameSetReputation`, `GameSetPartySize`, `GameSetProtagonistMode`, `GameSetExpansion` → todo |
| Inventory | `DragItem` → *sync command* `PickUpItem`; `DropDraggedItem` → *sync command* `DropItem`; `ChangeContainerItem` → *sync command* `ContainerItem`; `IsDraggingItem`, `GetSlotItem(0)` read the local seat's held item; `LeaveContainer` → presentation (closes the GUI's container; empty piles are cleaned up there: todo); `ChangeItemFlag` (identify), `RemoveItem` (scroll copying), `CreateItem` (chargen, cheats), `ConsolidateLoot` → todo |
| Stores | `ChangeStoreItem` (buy/sell/steal/identify/select), `SetPurchasedAmount`, `StealFailed` → *sync command* `StoreItem` (store and right-hand store by resref); `EnterStore`, `LeaveStore`, `LoadRighthandStore`, `CloseRighthandStore` → presentation (open/cache the store object; selection flags live in it) |
| Spellbook | `MemorizeSpell`, `UnmemorizeSpell`, `LearnSpell`, `RemoveSpell` → *sync command* (same names); `ChargeSpells`, `SetMemorizableSpellsCount`, `PrepareSpontaneousCast` → todo |
| Effects / stats (mostly chargen, level-up, record screen) | `SetPlayerStat` → *sync command* `SetStat` (level-up: one `Batch`); `ApplySpell`, `ApplyEffect`, `DispelEffect`, `RemoveEffects` → *commands* `ApplySpell`/`ApplyEffect` (CLIENT.md §10); `ModifyEffect`, `SetFeat`, `CreatePlayer`, `FillPlayerInfo`, `SetPlayerName`, `SetPlayerString`, `SetPlayerSound`, `SetPlayerScript`, `SetPlayerDialog` → chargen: local (no running game, applied at once); in-game uses todo (`Batch` takes any verb, so each needs only its own verb) |
| Rest / time | `RestParty` → *sync command* `Rest` (the GUI runs the same `CanPartyRest` check for the error text); `RunRestScripts` → *sync command* `Rest` (ints[3] = 1); `SetTimedEvent` → GUI timer (presentation); `SetTimer` → todo |
| World / travel | `CreateMovement` → *command* `Travel` (with the journey's `AdvanceTime` seconds, no separate `ExecuteString`); `SetMapnote` → *command* `MapNote`; `RevealArea` → *command* `Script`/RevealArea (peers allowed: Farsight); `SetMapDoor`, `SetMapExit`, `SetMapRegion`, `SetMapAnimation` (PST maze), `ExploreArea`, `CreateCreature` → *host-only command* `Script`; `MoveToArea`, `UpdateWorldMap`, `AddNewArea` → todo |
| Scripts / variables | `ExecuteString` → *command* `Script`/ExecuteString (host only, except allowlisted actions such as `EquipWeapon`); `SetGlobal` → *command* `SetVariable` (peers: allowlisted names only); `SetJournalEntry` → todo; `SetVar` → config, but `UpdateActorConfig()` copies rule options into `Game::ruleOptions` (S2): needs an option command; `GetRumour`, `Roll` → draw from the simulation RNG (chargen rolls, rumours): todo |
| Maze, cutscenes, session | `SetupMaze`, `SetMazeEntry`, `SetMazeData` (PST maze) → todo; `EndCutSceneMode`, `GameSetScreenFlags`, `GameControlSetScreenFlags` → todo (cutscene/screen flags); `LoadGame`, `EnterGame`, `QuitGame`, `SaveGame`, `SaveCharacter`, `SetFeature` → session/engine operations, not commands; `BeginCommandBatch`, `EndCommandBatch` → new (batches) |

*sync command*: GUI-synchronous, run with `Game::RunCommand()` (see "Immediate or queued" below).

Remaining / found on the way:

- (s3-finish took the todo mutators, the trust allowlist and pending commands in saves; see above.)
- Dialogue state (speaker, state, choice serial) lives in `GameControl`'s `DialogHandler`, and `Interface`'s current
  container is read by `UseContainer`; both should move into `Game`. Applying a command also plays the local
  command/selection sounds for every seat's actors.
- Rules that read the selection: the current area follows the first selected PC (`Interface::GameLoop()`), the talk
  initiator and `Game::OnlyNPCsSelected()`; `Scriptable::Update()` reselects party members (writes it).
- `Map::IsVisible()` honours the local `DEBUG_SHOW_FOG_INVISIBLE` flag (the viewport-reading script actions moved to
  `PartyViewport()` in s3-finish).
- The demo game cannot exercise the GUI under the tests' headless `Interface`; the windowed game starts under xvfb
  but clicks were not driven (no input injection tool).

### S4 notes (status)

Done (branch `s4-math`):

- **Rule**: simulation code uses only IEEE-754 basic operations (+ − × ÷, sqrt, comparisons, conversions,
  floor/ceil/lround-style exact operations), which are correctly rounded and so identical everywhere for the same
  operation order, and `core/DetMath.h` for everything else. Transcendental libm functions (sin, cos, atan2, hypot,
  pow, exp, log, acos) are not correctly rounded and differ between glibc, the MSVC CRT, MinGW and wasm libms in the
  last bit; presentation (drawing, audio, GUI, input) may keep them.
- **`core/DetMath`**: `ISqrt`/`IDistance` (exact integer floor root: IEEE sqrt plus integer correction), `FloorLog2`,
  `Hypotf` (sqrt of the squares in double, what glibc's hypotf does), `Sin`/`Cos`/`Atan2` (fdlibm's kernels and
  Cody-Waite reduction in basic operations, < 1 ulp; correctly rounded for 101 of 108 known answers). It refuses to
  compile with `__FAST_MATH__` or `FLT_EVAL_METHOD != 0` (x87), except on Vita, whose toolchain file uses `-Ofast`.
- **Flags**: `-ffast-math` is gone from `CONFIGURE_COMPILER` (it allowed reassociation, reciprocals and contraction
  and linked `crtfastmath.o`, which flushes denormals process-wide); `-ffp-contract=off` for GCC/Clang (no fused
  multiply-add: it rounds once instead of twice, and GCC contracts by default when the target has FMA);
  `/fp:precise` for MSVC; `gemrb_core` also gets `-fno-fast-math -ffp-contract=off` (or `/fp:precise`) as target
  options, which come after any command-line flags. Removing fast-math changed no test and no state hash.
- **Audit** of floating point reachable from the tick (core and plugins; 30 libm call sites in simulation code, all
  replaced):

  | Site | Was | Now |
  |---|---|---|
  | `Distance`, `PersonalDistance` (`Core.cpp`, 4) | `(unsigned) std::hypot` | `DetMath::IDistance` (identical: floor of the exact root; radii are integers) |
  | `Feet2Pixels` (`Core.cpp`): ranges, `WithinRange`, weapon/item/spell ranges, near-goal cutoff | `sinf`, `cosf`, `pow(x, 2)` | `DetMath::Sin/Cos` rounded to float, exact square in double (same float steps) |
  | `AngleFromPoints(exact)` (`Geometry.cpp`) | `atan2` | `DetMath::Atan2` (no caller passes `exact` today) |
  | `pseudoAtan2` → `GetOrient`, `AngleFromPoints` | float formula, type punning | unchanged formula, `memcpy` (deterministic once contraction is off) |
  | `GetOrient` (`Orientation.h`) | `fmod` | exact conditional subtraction (provably equal) |
  | `PathFinder::ScaleDeltas`; `Movable` bump spot and lookahead (3) | `hypotf` | `DetMath::Hypotf` |
  | `Projectile`: `PEF_CONTINUE` range end, `InCone`, `SetupWall`, child spread (7) | `sin/cos/atan2` | `DetMath` (whole-degree `InCone`: multiples of 45° are bit-exact) |
  | `InLine` trigger, 30° angle (`Triggers.cpp`) | `sqrt` + `acos` on float | exact integer test `num > 0 && num² > 3·d1·d2` |
  | IWD2 spell type (`Spellbook.cpp`), kit columns (`CREImporter.cpp`, 3) | `(int) log2` (UB for 0) | `DetMath::FloorLog2` (−1 for 0, unknown kit either way) |
  | `RotatePoint` (GUI formations; result travels in commands) | `sin/cos` | `DetMath` (not needed, removes a trap) |

  Basic-operation floating point that stays in the simulation (deterministic under the flags): movement step
  fractions and `floor` (`Movable::DoStep`), path costs (`sqrtf`), `RNG::randPct`, `PersonalLineDistance`,
  `Region::Intersect`, ellipse offsets (`sqrt`), animation fps and walk speed scaling. Presentation, left on libm:
  `Projectile::BendPosition` (drawing only), the talking circle's pulse (`Actor.cpp`), audio panning/reverb, gamma
  tables, pad navigation and the radial menu, scroll bars, `GameControl`'s formation angles.
- **Hash**: actor `runtime` now includes the walk's sub-pixel step fraction (exact float bits).
- **Accuracy vs the old behaviour**: integer distances and the `fmod`/`log2` replacements are exactly equal; sin/cos
  and atan2 are within 1 ulp of the exact value as glibc's are, so they can differ from glibc only where the result
  rounds to a different float or a boundary falls within an ulp; `InLine` is now exact (it used float squared
  distances, which round above 2^24). With the step fraction left out of the hash, both harness scenarios give the
  same hash as before S4 at every checkpoint (checked against a build of `bg5e`).
- **Tests** (`Test_DetMath.cpp`): exhaustive `ISqrt` below 2^20 and around large squares, known-answer tables for
  sin/cos/atan2/hypotf/Feet2Pixels computed with 300-bit arithmetic (mpmath), not with the libm under test;
  `GetOrient` against exact sector boundaries; a digest over 4000 sweeps of every function pinning the exact bits.
  `DeterminismTest.GoldenHashes` runs the party and combat scenarios (450 ticks each) and compares all 19 checkpoints
  of each with recorded hashes: party ends at `0xD92D084EEBE731EB`, combat at `0x1A117E4853BBC1CA` (the S4 values; regenerated since, the current table is in `gemrb/sim/GoldenScenarios.h`).
  **Regenerating**: when the simulation, the hash coverage, the demo data or the harness change on purpose, run the
  test, check the change explains the difference (it prints the actual hashes and the final state's sections), and
  paste the printed hashes in; never to make a platform pass. Merges that touch rules (e.g. S3 follow-ups) will
  usually need this.
- **Compilers**: GCC 13.3 and Clang 18.1 builds (`RelWithDebInfo`, LTO with GCC) both pass all 321 core tests, with the
  same golden hashes and `DetMath` digest. The Clang build needs `-DDISABLE_WERROR=ON` for an unrelated, older
  `-Wmismatched-tags` warning (`Event` declared as class in `Input/ControllerMode.h`, struct in `GUI/EventMgr.h`).

Remaining / risks:

- Not yet run on Windows (MSVC, MinGW) or wasm: the golden test and the `DetMath` digest are the check.
- Number parsing: `walkscale`/`runscale` (PST avatars) are read with `atof`, correct only where `strtod` is correctly
  rounded (glibc, recent UCRT, musl); a small exact decimal parser would remove the dependency.
- MSVC before VS 2022 could contract under `/fp:precise` with `/arch:AVX2`; 32-bit x87 builds are refused.
- Python (GUIScript) arithmetic that feeds rules (chargen rolls, level-up) and any float formatting into game state
  are outside this audit; non-floating-point platform differences (`long` is 32 bits on Windows, iteration order of
  unordered containers, `char` signedness is already fixed with `-fsigned-char`) are not covered by S4.
- LTO and different optimisation levels are fine under these rules, but only `RelWithDebInfo` was checked.

### S5 notes (status)

Started (branch `valhalla-sim`):

- **`gemrb-sim`** (`gemrb/sim/`): starts `Interface` with `UseAsLibrary`, `VideoDriver=none`, `AudioDriver=none`
  and deterministic mode, loads the demo like the tests' fixture, runs the golden party and combat scenarios
  (`sim/GoldenScenarios.h`, now the only copy of the scenarios and their hashes, also used by
  `DeterminismTest`) and prints the 38 checkpoint hashes; exit status 0 only if all match. Built in every
  normal build (dynamic plugins; the presentation plugins are skipped with a comma-separated `SkipPlugin`)
  and run by ctest. `sim/SimHarness.h` is the loading/ticking code shared with the tests' harness.
- **`SIM_ONLY=ON`** builds just the core, the simulation's plugins and `gemrb-sim`: no SDL, Python, OpenAL,
  FreeType, libpng, Vorbis. With `STATIC_LINK=ON` the plugins are linked in (`--whole-archive`; static
  initialisers register them). Plugin set: KEY/BIF/Directory/Null resource sources, 2DA, IDS, INI, TLK, CHU
  (the core requires a GUI factory), BAM, BMP (search/height/light maps), TIS/WED/ARE, CRE, ITM, SPL, EFF,
  STO, DLG, GAM, SAV, WMP, PRO, MUS (the core requires a music manager), FX/IWD/PST opcodes, ZLib, NullSound,
  and a new **NullVideo** driver (sprites in memory, nothing drawn). Not needed: PNG (only palettes, GUI and
  minimaps; the core now falls back to a black palette), PVRZ (BAM v2 frames stay empty), MOS, PLT, fonts,
  audio decoders, movies, GUIScript.
- **Threads**: none in a headless run. Deterministic mode already runs the pathfinder on the calling thread;
  the null audio driver now gets no ambient or music thread; logging has a synchronous mode
  (`ToggleLogging(enable, clear, synchronous)`), which gemrb-sim uses.
- **WebAssembly** (`platforms/wasm/`, wasi-sdk 34, wasmtime 51): the same CMake project with a toolchain
  file; C++ exceptions as wasm exception handling (exnref); WASI preopened directories for the data; sockets
  stubbed (`Net/SocketTransportNone.cpp`). **All 38 checkpoints equal the native golden hashes**: S4's rules
  hold on a third libm/compiler/runtime. ~1.1 ms per tick under wasmtime vs ~0.19 ms native; 25 MiB of
  linear memory; 4 MB module without debug info. Re-checked after merging `bg5e`'s regenerated goldens (still
  38/38 on both). Details and numbers: `platforms/wasm/README.md`.
- **Fixes found on the way**: `ResolveCase` recursed forever on "." where "." is inaccessible (WASI without a
  working-directory preopen); the static plugin list doubled on every reconfigure; clang warnings
  (unused private field in `NetSession`, `Event` declared as class and struct).
- **Valhalla session server** (branch `sim-server`, [VALHALLA.md](VALHALLA.md)): `Valhalla::Server`
  (`gemrb/sim/ValhallaServer.*`) behind Valhalla's real server ABI (`ValhallaExports.cpp`:
  `valhalla_server_init`/`valhalla_server_tick`, imports `command`, `view_publish`, `event_send`, ...). Seat
  commands are decoded bounds-checked, restamped with seat and tick, checked for seat ownership and by
  `CheckPeerCommand()`, and queued; rejections go back as events. Per seat and tick a versioned binary view
  (party, the party's areas with actors, doors, containers, projectiles, the state hash) and events from new
  presentation hooks (`core/PresentationEvents.h`: sounds, voice, message-window and overhead text, dialogue
  open/state/close) plus area changes. One simulation tick per four 60 Hz host ticks. The golden hashes hold
  with the scripted commands sent as seat input, natively and under wasmtime, and both builds publish
  byte-identical views and events (the cosmetic RNG is seeded from the session seed). Tests:
  `Test_ValhallaServer.cpp` (11, with input and output fuzzing) and `gemrb-valhalla-smoke` (ctest, wasm).

- **Starting a real game without Python** (branch `sim-gamestart`). Entering a game is core code the GUI also
  runs: `Interface::EnterGame(presentation)` consolidates the party, sets the party size (`MaxPartySize`) and the
  protagonist mode (new `ProtagonistMode` in each game's `gemrb.ini`; both used to be set by every game's
  `Game.py`), enters paused and outside cutscenes, runs the GUI's part (`QF_ENTERGAME`: GameControl, `Game.py`)
  when there is one, moves to the party's area and commits the simulation RNG. `Interface::FollowParty()` is the
  per-frame "current area follows the party" (`GameControl::ChangeMap()` with a view, `Game::ChangeArea()` without
  one). `Interface::TryLoadGame()` is `LoadGame()` returning false instead of exiting on a bad save;
  `SaveGameIterator::OpenFolder()` opens any save folder; `GameData::LoadCreatureFile()` adds a .CRE/.CHR file to
  the party. `gemrb-sim --load DIR` and `--new-game --party a,b` use these (`sim/SimRealGame.h`, with `--ticks`,
  `--hash-every`, `--save`, `--master-script`). Not done headless: chargen's end (`FillPlayerInfo`, starting
  equipment and gold, ToB/SoA expansion upgrades); party size and protagonist mode are not hashed.
- **Cache in memory**: everything under `CachePath` goes through `CacheDir` (`core/CacheDir.h`): unpacked BIFFs,
  the SAV's unpacked stores and areas, swapped-out areas, `default.toh/tot`, the EE world map and `ares.blb`.
  `CacheInMemory=1` (the default in `SIM_ONLY` builds) keeps them in a sorted in-memory directory with a
  budget (`MemoryCacheLimit`, MiB); nothing is written under `CachePath` and saves still write the normal save
  folder to `SavePath`. Same golden hashes either way; ctest runs gemrb-sim with both caches. SAV files list
  their entries in name order from memory (directory order from disk). Save parsing (SAV, BIFC, WMP counts) is
  bounds-checked, since saves come from other players.

Remaining: the client side of the presentation split (a renderer fed by views and events, the remaining direct
presentation calls), the end of character generation without the GUI, the server starting a real game (it still
loads the demo) and Valhalla's `/rom` file access.

## Controller mode

Design goals:
- **Everything playable with a pad:** a virtual cursor (left stick, with acceleration and snap-to-target near
  interactive objects);
- party selection (bumpers cycle characters, a button selects all);
- pause (Start);
- quick radial menus for attack, spells, abilities and items;
- target cycling;
- GUI windows navigable by D-pad focus;
- camera on the right stick or following the selected character;
- button prompts in tooltips.

**Seat-aware:** input devices map to seats, so several pads drive several players in split-screen (prepares for
Valhalla seats and native split-screen). Configurable bindings in a table or ini; sane defaults for Xbox/PlayStation
layouts via SDL's GameController API.

Design, default bindings, configuration and status: [CONTROLLER.md](CONTROLLER.md). Enable with `ControllerMode=1`;
code in `gemrb/core/Input/` (bindings in `unhardcoded/shared/ctlbind.2da`).

## Network play (prototype)

Two processes in deterministic lockstep over TCP: each runs the whole simulation, they exchange only tick-stamped
commands (input delay D, a tick runs once every seat's commands for it are in) and compare state hashes every N
ticks, stopping with the differing hash sections on a mismatch. Enable with `NetHost=<port>` / `NetJoin=<host:port>`
(or `--net-host` / `--net-join`); code in `gemrb/core/Net/`. Design, how to try it, tests and what is missing:
[NETPLAY.md](NETPLAY.md).
