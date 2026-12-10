# athendrix/gemrb: fork architecture

This fork departs from upstream GemRB's goal of reproducing the original engine's behaviour exactly. Goals:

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
| S2 Clock | Rule-relevant animation timing, projectiles, visual-effect lifetimes, fades and waits moved onto ticks; local options that change rules moved into game state | The hash is equal at different render frame rates (including no rendering) |
| S3 Commands | Command type; GameControl and dialogue produce commands; Python mutators routed through commands | No game state changes outside command application in a test run |
| S4 Math | Deterministic replacements for hypot/trig in simulation code | Hash equal across Linux/glibc and Windows builds |
| S5 Split | Simulation compiled and runnable without SDL video/audio/Python; presentation as a separate layer | A headless simulation binary steps the demo game |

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
- Not yet hashed: global NPCs outside loaded maps, spawn points, map notes, area effects (VEF/VVC), GlobalTimer
  (fades/shakes, moving in S2), saved/planar party locations, familiars, bestiary.
- Found while hashing spellbooks: `Spellbook::DepleteSpell(type, page, slot)` indexes `spells[page][type]` (swapped),
  an upstream bug, left alone. The `Game.h` comment on `simRNG` ("not yet stored in saves") is stale; it is left for
  the S2 merge, which owns `Game.*`.
- Sim RNG accessed only from the main thread; worker-thread `FindPath()` does not draw from it (keep it that way).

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
