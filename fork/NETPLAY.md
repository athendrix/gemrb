# Lockstep multiplayer prototype

A first end-to-end network mode on top of the deterministic simulation (ARCHITECTURE.md, S1–S3): two GemRB
processes each run the whole simulation and exchange only player commands, in **deterministic lockstep**, and check
every few ticks that their states are still identical. Code: `gemrb/core/Net/`; tests: `gemrb/tests/core/Test_NetPlay.cpp`.

## Trying it with two real processes

Both players need the same game data and **the same save game**. The session forces deterministic mode, so
`DeterministicMode` need not be set.

1. Pick a save both will load (copy the save folder to the other player's `SavePath`). A save made in
   deterministic mode carries the `gemrbsim.dat` sidecar; an older one loads reseeded with the session's seed, the
   same on both sides.
2. Start the host, then the joiner. Either in `GemRB.cfg`:

   ```
   NetHost = 7777            # host: listen on TCP port 7777 (all IPv4 interfaces)
   NetJoin = 192.168.1.10:7777   # joiner instead: the host's address
   NetSeat = 1               # joiner, optional: the seat asked for (default: any free one)
   NetInputDelay = 4         # host: ticks between a click and its effect (1-60; 4 = 267 ms at 15 Hz)
   NetHashEvery = 15         # host: ticks between state checks
   DeterministicSeed = 1234  # host, optional: the session's seed
   ```

   or on the command line: `gemrb -c GemRB.cfg --net-host 7777` and `gemrb -c GemRB.cfg --net-join 127.0.0.1:7777`
   (`--net-seat N` too). The command line wins over the file.
3. On **one machine**, give each process its own `CachePath` (two config files, e.g. `CachePath=Cache-a` and
   `CachePath=Cache-b`): loading a game empties the cache directory, and two processes sharing one corrupt each
   other's areas. A windowed `Fullscreen=0` for both helps.
4. The log shows `Net` lines: `Listening on TCP port 7777`, `… joined as seat 1`, `Joined as seat 1 of 2 …`,
   `Every seat is taken; waiting for the game.` Then both load the save. A loaded game stands still
   (`The game waits for the other player.`) until both are in; then `Lockstep from tick T as seat S` and play.
   The host is seat 0, the joiner seat 1.
5. A divergence stops both games with `Session stopped: desync at tick T …` and a list of the state hash
   sections that differ (`map AR2600/actor 3 IMOEN/core: … here, … there`). Quitting either process stops the other
   (`a peer left: quit`).

Both players command the whole party (there is no seat → character ownership yet); each sees its own selection and
camera.

## Design

- **Lockstep with input delay.** A local command is stamped for tick `T + D` (`Game::SubmitCommand()` with the
  queue's `inputDelay = D` and `localSeat`). After a peer has run tick `T` it sends `TickCommands(T + D, seat, …)`
  — possibly empty: "no commands for this tick" is an explicit message. That is the earliest moment the list is
  final: every command stamped `T + D` was submitted while `T` was the next tick, between the end of tick `T - 1`
  and the end of tick `T` (including commands submitted while the tick ran). On attaching, a peer sends its lists
  for the first `D` ticks (normally empty). A peer may run tick `T` only once it holds every other seat's list for
  `T` (`NetSession::ReadyForTick()`, the gate); the lists then go into the `CommandQueue` (`Insert`) and the tick
  applies them in the queue's (tick, seat, sequence) order, the same on every peer. A peer is therefore at most `D`
  ticks ahead of the other; the slower peer sets the pace. With `D` ticks at 15 Hz the round trip may take up to
  `D × 67 ms` before anyone waits.
- **Desync detection.** At the start tick and whenever the next tick is a multiple of `N` (`hashEvery`) a peer
  computes `ComputeStateHash(game, &sections)`, keeps the sections and sends `Hash(T, value)`. Equal hashes drop
  the kept sections. On a mismatch both peers send `HashSections(T, …)`, log every section whose hash differs (or
  exists on one side only) and stop (state `Desynced`: the gate stays shut). The start-tick check shows at once
  whether both loaded the same game with the same seed.
- **Messages** (`NetMessage.h`): a type byte, then fixed-width little-endian fields: `Hello` (magic, protocol
  version, requested seat), `Welcome` (seat, seat count, start tick, seed, input delay, hash interval),
  `TickCommands` (tick, seat, the commands in their S3 binary form), `Hash` (tick, seat, value), `HashSections`
  (tick, seat, names and values), `Bye` (reason). Decoding checks every length and count against the input and
  rejects anything that is not exactly one message. The session also checks what a well-formed message claims:
  the sender's seat, every command stamped for that tick and seat, no tick in the past, no tick sent twice, bounded
  numbers of pending ticks and hashes. Any violation ends the session (`Bye` with the reason).
- **Transports** (`NetTransport.h`): a reliable, ordered, message-oriented connection to one peer.
  `LoopbackTransport` (an in-process pair, for tests), `SocketTransport`/`SocketListener` (TCP, plain BSD sockets,
  non-blocking, `TCP_NODELAY`, 32-bit length prefix, at most 1 MiB per message, a Winsock shim behind `_WIN32` and
  `ws2_32` linked on Windows; not tried on Windows yet) and `ChaosTransport`, a decorator that holds every received
  message for a random delay so later ones overtake earlier ones (tests). TCP rather than UDP: lockstep needs
  every message, and TCP gives that without a reliability layer.
- **Session** (`NetSession`): host or join, seat numbers, the parameters from `Welcome`, the gate
  (`ReadyForTick`/`TickDone`), the hash checks. It drives a `LockstepSimulation` (next tick, the local seat's queued
  commands, insert a peer's command, state hash); `GameSimulation` is the `Game` one, tests also use a toy one.
  The session does not know the Interface.
- **Engine glue** (`NetPlay`): made from the options in `Interface::Init()`; forces deterministic mode (the host's
  seed: the joiner switches to it on `Welcome`); polled every frame in the main loop; attaches the current game
  once every seat is taken; `Interface::GameLoop()` asks it before `Game::SimulationTick()` and tells it after.
  Without `NetHost`/`NetJoin` there is no `NetPlay` and the single-player path is unchanged. No change to
  `Command*` or the `Game` command queue was needed: the session reads the local seat's pending commands through
  `CommandQueue::PendingCommands()` and inserts the peers' with `Insert()`.

## Tests

`Test_NetPlay.cpp`:

- messages round trip and reject truncations, trailing bytes, wrong magic, absurd counts and lengths; address
  parsing; the chaos decorator loses nothing and reorders; TCP on 127.0.0.1 carries small, empty and 300 kB
  messages both ways in order and reports the peer closing; connecting to a closed port fails;
- a toy simulation (an order-dependent 64-bit mix of every applied command and tick) as two in-process peers over
  the loopback transport with 0–12 steps of random delay each way (D = 3, N = 10): 600 ticks with random input on
  both seats, all 61 checkpoints confirmed, equal states, every command applied on both peers and none late, more
  than 20 reordered messages each way; a bit flipped on one peer after tick 305 is reported by both at the 310
  checkpoint with exactly the `toy/value` section; the same over TCP with real-time jitter; a peer sending commands
  for the host's seat and a garbage-sending third connection are refused;
- **the game**: two GemRB processes play the demo in lockstep over TCP on 127.0.0.1 with 0–15 ms of random delay
  and reordering on both ends (D = 4, N = 15, 300 ticks). The host (seat 0) moves party member 1, the joiner
  (seat 1) moves party member 2 and sends it at a rabbit (whose HP must drop). Every checkpoint's hash must match
  on both sides. A second run makes the joiner change a stat of party member 2 outside any command after tick 100:
  both processes must stop at the next checkpoint with that actor's `core` section among the differing ones.

  Two `Game`s cannot live in one process: `core`, `gamedata`, the `Scriptable` global ID counter, the
  `GlobalTimer`, the world map, the stores and the cache directory are process-wide, and swapping all of them
  between ticks would be fragile and need engine changes. So the test process is the host and starts itself
  again (`posix_spawn` of `/proc/self/exe`) running only `NetPlayGameTest.DISABLED_Peer`, which joins over
  TCP; parameters go in the `GEMRB_NETPLAY_PEER` environment variable, and each process gets its own `CachePath`
  (`LiveGameTest::StartEngine()` takes setting overrides). That is also the setup of real play. Linux only, like
  the other live tests.

## Not supported yet

- **More than two peers.** The session keeps one transport per peer and the gate waits for every seat, but the
  host does not relay messages between joiners (a star) and joiners do not connect to each other (a mesh); the
  seat count is fixed at 2.
- **NAT traversal, relays, encryption, authentication.** The host listens on every IPv4 interface with no
  password: use it on a trusted LAN or through a VPN/SSH tunnel.
- **Resync and late join.** A desync stops the game. A future resync would have the host save at a tick, send
  the save folder with its `gemrbsim.dat` sidecar and the pending commands to the others, who load it, compare the
  start hash and continue; that needs the runtime state no save keeps yet (action queues, current actions, paths,
  stances, pending triggers; ARCHITECTURE.md S2 notes) and the pending command queue in the sidecar. Late join and
  reconnecting are the same operation.
- **Loading another game in a session** ends it (`the game was replaced`); saving works locally but the save is
  not shared. Starting a new game through character generation does not give equal games (chargen's Python
  mutators are not commands), so both must load a save.
- **Per-seat UI**: selection, camera and windows are local, every seat commands the whole party (no seat → actor
  ownership check), and the shown area follows the local selection. Either player's pause pauses both (it is a
  command). Dialogue choices are commands, but the dialogue state lives in `GameControl` and is untested here.
- **GUI actions that are not commands yet** (ARCHITECTURE.md S3 table) change only the local game and so cause a
  desync: inventory (drag/drop, containers, identify), stores, spellbook (memorise, learn), level-up and record
  screen changes, resting, world-map travel, map notes, cheats and the console (`ExecuteString`), game options
  (`SetVar` → rule options), cutscene/screen flags. The S3 trust work (an allowlist of `Action` texts, seat
  ownership) is not applied to peers' commands yet.
- **Commands submitted while a tick runs** (a dialogue choice opening another) are stamped with the local seat on
  every peer that runs the code that submits them, so they would be applied once per peer; they need a
  simulation-owned seat.
- **Pacing**: both run at 15 ticks/s at most; the gate holds the faster peer, there is no catch-up after a stall
  and no adaptive input delay.
- **Cross-platform play** needs S4 (deterministic math) first.
