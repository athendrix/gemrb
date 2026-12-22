# The client: presentation from views and events (S5, client side)

Stage S5 of [ARCHITECTURE.md](ARCHITECTURE.md) split the simulation off as a headless session server
([VALHALLA.md](VALHALLA.md)): seat commands in, per-seat views and events out. This document designs the other
half: a GemRB build that **draws the game and runs the UI from views and events** and never reads the server's
objects. Status of each part is at the end (Status).

Goals, in the user's words: the split should be fast "even on lower end devices", particularly as WebAssembly; the
simulation stays small and lean and "the visuals derive from it".

## 1. Shape

```
             commands (S3 wire format)                       views (latest wins) + events (reliable)
 input ─► GameControl / GUIScript ─► client Game's queue ─► link ─► server (Valhalla::Server) ─► link ─►
                     ▲                                                                              │
                     │ reads (unchanged code)                                                       ▼
            client Game / Map / Actors  ◄──── ClientPresenter ◄──── ClientWorld (decoded mirror) ◄──┘
            (presentation copies; never ticked)   (engine glue)        (engine-free; tested)
```

- **Server**: `Valhalla::Server` as today (gemrb/sim), plus view v2 and the detail channel (§4, §5).
- **Link** (`gemrb/client/ClientLink.h`): how bytes travel. Three implementations:
  - Valhalla client imports (`view_read`, `event_recv`, `command_send`; SPEC §20.1) for `client.wasm`;
  - the core/Net TCP transport (`SocketTransport`, reused as is) for a native `gemrb-server` / `gemrb-client` pair,
    with our own framing (§3);
  - an in-process loopback (`LoopbackTransport`) for tests.
- **ClientWorld** (`gemrb/client/ClientWorld.*`, no engine dependency): the decoded mirror. It applies views (full
  or delta), reassembles details, queues events, and answers "where is actor X at render time t" (interpolation,
  §7). It can be compared field by field with the server's views; that is the automated check of M3.
- **ClientPresenter** (`gemrb/client/ClientPresenter.*`, engine glue): turns the ClientWorld into ordinary GemRB
  objects: a **presentation-only `Game`** whose `Map` is loaded from the local game files and whose `Actor`s,
  doors, containers and projectiles are created and updated from the mirror. The existing renderer
  (`GameControl` → `Map::DrawMap`), `GameControl`'s input handling and the GUI scripts then run on it
  **unchanged**: they read `core->GetGame()`, which in a client is this mirror.
- **Commands**: the GUI already produces commands (S3). In a client the mirror `Game`'s queue is marked
  networked and is never applied: each frame the presenter takes what the GUI submitted and sends it over the link.

### Why a mirror made of real engine objects

The renderer, `GameControl` and ~290 `GemRB.*` functions all read `Game`/`Map`/`Actor`. Rewriting them against a
new data model would touch most of the GUI. Populating the same classes from views changes almost nothing in the
readers: the work moves to (a) carrying enough state in views/details and (b) keeping simulation code from running
on the mirror. (b) is cheap: the mirror is never ticked (`Interface::GameLoop()` skips `Game::SimulationTick()` in
client mode), so scripts, effects, AI, pathfinding and the RNG never run on it; the presenter writes only
presentation fields (position, orientation, stance, stance clock, appearance) and imported details.

### One process or two; single player

GemRB has process-wide singletons (`core`, `gamedata`, the `Scriptable` global ID counter, the active `Game`):
two `Game`s in one process would share them, and the server's deterministic global IDs restart per game. A server
and a client therefore **run in separate processes** (or separate wasm instances, which is Valhalla's model: two
modules). **Single player keeps the current direct path** (`Interface` + `Game` + `SimulationTick()` in one
process), which already goes through commands (S3) and is the reference behaviour; the client mode is chosen by
configuration (`ClientConnect=host:port`, or being built as `client.wasm`). Running single player as
server + client in one process would need those singletons made per-instance; not worth it while the direct path
is equivalent and faster (no encode/decode).

## 2. Valhalla client ABI, as used

Valhalla's client module (SPEC §20.1, `guest/sdk-c/valhalla.h`, re-read at `e4924fa`): exports `valhalla_init`,
`valhalla_update` (tick_hz: read input, `command_send`), `valhalla_render` (draw: gfx2d batches, or `fb_present`
RGBA8 without gfx2d; no state change). Imports: `view_read`/`view_tick` (latest view), `event_recv` (reliable ordered, ≤ 1024 bytes each, ≤ 1024
pending), `command_send` (≤ `command_max`, latest call per tick wins), `input`/`pointer`/`keys`/`touches`,
`display_size` (adaptive ROMs; clients may call it in update), `sound_load` (WAV, init only)/`sound_play`/
`audio_stream_track`/`listener_set`, `asset_*` and the read-only WASI file view of the ROM (§19.2: `path_open`,
`fd_read`, `fd_readdir` on the ROM root: the game files can be read with ordinary file I/O). There is **no CPython**
in Valhalla (the client brings its own); its SDL2 layer (§19.9) targets single-module ROMs (main loop under Asyncify
or SDL3-style callbacks).

Limits that shape the design: `view_max` ≤ 131072 bytes per player and tick (manifest default 4096: set it),
latest wins; events ≤ 1024 bytes, ≤ 1024 per server tick, ≤ 1024 pending in a client; `command_max` ≤ 1024 bytes
per player and tick (default 64), one `command_send` per tick, latest wins. `requirements.tick_hz` (1..1000) is
**one rate for the server tick and the client's update**; render follows the display. Clocks (WASI and
`wallclock`) advance only per tick (§10.3, §19.2), so a client cannot measure time inside a tick.

Consequences:
- **Tick rate**: the manifest uses `tick_hz = 15`, the simulation's rate; client and server read it with the
  `tick_hz` import (the server then runs one host tick per simulation tick; cfg keys `ValhallaTickHz` and
  `ValhallaTicksPerSimTick` override). Renders use the host's `render_time` (the time a frame is presented) for the
  share of a tick when it is there, and `display_changed` tells the client to follow a resized display.
  `valhalla_update` runs once per tick; `valhalla_render` runs at the display's rate in between. Since clocks do
  not advance inside a tick, the client keeps its own **presentation clock**: whole ticks, plus the share of a
  tick a render is at (renders since the last update over a running mean of renders per update, 4 on a 60 Hz
  display). The clock never runs backwards; GemRB's `GetMilliseconds()` reads it (`SetPresentationClock`), so
  interpolation (§7), animations and GUI timers advance smoothly between ticks. It is the view's clock only:
  nothing it drives reaches the simulation. Manifests set `features.real_time = false` and `rom.abi = "0.1"`.
- **No blocking main loop**: the runtime enables wasm exception handling (exnref), which Binaryen's Asyncify does
  not support, and GemRB needs exceptions. So GemRB's main loop body is a callable per-frame step,
  `Interface::RunFrame()` (input, update, draw; native `Main()` loops around it unchanged). Movies are frame
  driven (`MoviePlayer::BeginPlay`/`PlayFrame`/`EndPlay`, the GUI waits on the movie window), and the loading
  screens and modal waits the client can hit draw through the same frame. `valhalla_render` calls `RunFrame()`
  once per render.
- `client.wasm` exports the three functions itself; `valhalla_update` drains `event_recv`, reads `view_read` when
  `view_tick` changed, reads the seat's input and sends the frame's commands as one `SerializeCommands()` list
  (≤ 64 commands, ≤ `command_max`; more wait for the next tick: commands are latest-wins per tick, so the client
  must not call `command_send` twice in one update).
- **Rendering: a software `Video` driver, `fb`** (`plugins/FBVideo`), not Valhalla's SDL2 layer. Decision and
  reasons:
  - Valhalla's SDL2 layer (`ports/sdl`: SDL 2.32.8, image, mixer) would need a copy adapted for this ROM: it has no
    session glue (`view_read`/`event_recv`/`command_send`), hard-codes 60 Hz (`vh_audio.c` `TICK_FRAMES`,
    `vh_timer.c`), uses a fixed window of `logical_size`, builds C++ with `-fno-exceptions` and expects a blocking
    main loop (Asyncify) or SDL3-style callbacks. And it would still end in a software renderer (`SDL_Renderer`
    over a surface) with a copy into `fb_present`'s buffer, plus SDL's code (several hundred KB of wasm) for
    windowing, threads and formats the client never uses.
  - `fb` is GemRB's own `Video` interface implemented straight on an RGBA8 buffer, which is `fb_present`'s format:
    no conversion at present. Sprites keep their own format; paletted sprites draw through a cached 256-entry
    RGBA table per palette and flag combination (an opaque table takes a 4×-unrolled copy), RGBA sprites through a
    lazily converted copy that is invalidated on unlock. Blends use 4-lane vector code (`Blitter.h`, GCC/Clang
    vector extensions: SSE2 natively, `simd128` in wasm, a scalar path that the tests check bit for bit against
    it). The screen is composed from its buffers only where they are dirty, and buffers are cleared only where they
    were drawn.
  - It is also the native headless renderer (`VideoDriver = fb`), which makes the wasm frame profilable natively
    with callgrind and gives tests pixels without a display.
- **Drawing through gfx2d** (Valhalla's 2D drawing service, SPEC §6.3). When the host has it and draws it on a GPU
  (`feature_available(1)` and `feature_available(2)`, `gfx_caps` answers), the `fb` driver no longer draws the frame itself: it records GemRB's draws as they come and
  hands them to the host as batches at the end of each frame (`plugins/FBVideo/Gfx2dRenderer.cpp`), and the host
  draws them on its GPU or with its own CPU renderer. The choice is made once, at start-up
  (`FBVideoDriver::CreateDriverDisplay`); `feature_available(1)` answering 0, a `gfx_caps` that answers `-1` or
  too little, a service that fails to start, or `ValhallaGfx2d = 0` in the client's config keeps the framebuffer
  path (`fb_present`) above, which stays complete. A service that draws on the CPU (`feature_available(2)`
  answering 0: `valhalla run --no-gpu`, a software adapter such as lavapipe, SwiftShader or WARP, a browser page
  without a real WebGPU or WebGL2 adapter) also keeps it, because there the module's blitters are faster in a game
  (Measurements, "gfx2d"). The browser draws gfx2d on the page's GPU, WebGPU or else WebGL2, when its adapter is a
  real one (Valhalla SPEC §26.7), and then reports it as a GPU: there the client picks gfx2d as a native host with a
  GPU does (measured there with the demo: VALHALLA.md, "In the browser"). `ValhallaGfx2d = 1` uses gfx2d on a CPU renderer all the same (`auto`, the default, is
  the rule above). The test host reports the reference renderer as a GPU one with `--gfx2d` and as a CPU one with
  `--gfx2d-cpu`, and the display check checks both choices. The client logs which one it uses ("frames drawn by the host's
  2D service (gfx2d, GPU/CPU, wall masks/walls shaded here)" or "frames composed in the module (fb_present)"). The manifests declare
  `graphics = "gfx2d"` and `dynamic_resolution = false` (Valhalla would otherwise draw below size to hold the frame
  rate, which blurs text and pixel art) with `[requirements.gfx2d]` `texture_mb = 256`, `max_textures = 8192`. gfx2d is a hard
  feature (SPEC §5.2a): a host without it refuses the ROM rather than running the fallback, and every current
  Valhalla host has it. How each layer maps:
  - *Buffers* (the game window, each GUI window, the HUD with the cursor and tooltips) are render targets
    (`RGBA8 | 0x100`), made when first drawn into; the frame is their composition on the screen (opaque buffers
    with blend none, the others alpha), fitted to the host's screen when the engine's screen has another size
    (nearest neighbour, centred: what the host does with a presented framebuffer). Pointers are mapped back through
    that fit (`Gfx2dHost::Presented`).
  - *Sprites* (area tiles, BAMs: actors, animations, the fog of war's tiles, GUI controls, font glyphs, cursors)
    are textures, made the first time a sprite is drawn: 8-bit ones as `INDEX8` with a gfx2d palette, the others as
    `RGBA8`. Palettes are made per (GemRB palette, its version, effect, tint, colour key, pass): grey, sepia,
    tints, `HALFTRANS`, the shadow and the colour key are in the palette, as the software driver's colour table
    has them. `BlitGameSpriteWithPalette` (actors' colour gradients) records the palette lent for the draw.
  - *Blend modes*: none, alpha and additive are gfx2d's own; `MOD`, `MUL`, `SRC`, `DST` and `ONE_MINUS_DST`
    become gfx2d's `MOD`/`MULTIPLY`/`ADD` with the palette's colours transformed for them, `ONE_MINUS_DST` in two
    passes. An 8-bit sprite drawn unblended into a buffer with alpha (the cursor with its shadow) uses
    premultiplied blending with its colour key transparent, which is exact in a cleared buffer (where GemRB draws
    it).
  - *Fills, lines, points, polygons, ellipses, the screen fade and tint, the modal shadow* are `FILL_RECTS`,
    rectangle for rectangle as the software driver fills them.
  - *Walls* (actors and area animations behind wall polygons, `STENCIL_*`): where the host has gfx2d's masks
    (`feature_available(26)`, `SET_MASK`), the sprite is drawn as any other, with a mask: an `ALPHA8` texture made
    from the wall stencil (GemRB's buffer, drawn on the CPU from the wall polygons as before). A dithered sprite
    (actors) gets a mask of 255 where it shows and 0 where it doesn't (the stencil's pixels with every other one
    left out, in the blitters' parity), a faded one (animations) 255 minus the stencil's channel, which gfx2d
    multiplies into the sprite's alpha. Masks are made per stencil buffer and its version (the wall stencil is
    redrawn only when the view moves, an object's own stencil when it changes), channel and parity, and kept in
    a small cache: at most 16 textures and 16 MiB, least recently used first, and at most 64 stencil snapshots
    (48 MiB) waiting in a frame; a frame needing more draws the rest as images (below). So a standing actor
    behind a wall costs a quad, not an image uploaded every frame.
  - *Drawn here as an image* (an `RGBA8` texture updated each frame, or a part of a 2048² atlas texture), because
    gfx2d has no colour transform for true-colour textures: true-colour sprites in grey or sepia or with a blend
    mode other than none, alpha and additive, sprites larger than the host's textures, and movie frames
    (`CopyPixels`). Behind walls also: every such sprite; a faded one whose blend gfx2d can't fade by alpha
    alone (`MOD`, `MUL`, `SRC`, `DST`, `ONE_MINUS_DST`: their colour, not their alpha, carries the sprite); and
    all of them on a host without masks (older Valhalla, or the test host's `--gfx2d-no-mask`). These are shaded
    by the software blitters, so they look as on the framebuffer path.
  - *Alpha*: the screen stays opaque, as `fb_present`'s frames are: opaque buffers (the game window) keep alpha
    255: they start and are cleared opaque black, and what is copied into them unblended is made opaque (an
    unblended true-colour sprite with alpha is drawn as an image for that). Found on the real game, where the
    unexplored parts of an area left the screen transparent. Since Valhalla's request 43 no host shows the
    screen's alpha (the browser's views are opaque canvases, screenshots are opaque), so this is no longer needed
    for what the player sees; it stays because it costs nothing measurable, keeps the frame the same on hosts
    before that change, and the 8-bit part is needed anyway (an unblended 8-bit sprite in an opaque buffer
    replaces the colour beneath it, which premultiplied blending, right only in a cleared buffer, would not).
  - *Cursors*: the host cursor where the host has one (as before); otherwise the cursor is a sprite in the HUD.
  - *Text* is GemRB's own (glyph sprites from its fonts), not gfx2d's `DRAW_TEXT`: the layout, colours and
    fonts are the game's, and each glyph is a cached texture like any sprite.
  - *Screenshots* (a save's preview) read nothing back: the last frame's draws are drawn again on the CPU
    (`Gfx2dRenderer::Replay`) with the software blitters.
  Caches are bounded: textures by three quarters of the host's texture quota and by its count (least recently
  used first out, never one the frame being drawn uses; a host that still refuses with `-5` (a limit) gets the oldest
  unused one destroyed and the call retried), palettes by count (at most 1536), and the draws waiting outside a
  render by count and image bytes (more are dropped with a warning, and the next frame draws everything again).
  Sizes from the game data are bounded before anything is made: sprites larger than the host's texture side are
  drawn as images clipped to the screen, buffers larger than it are not drawn (logged), and batch lengths are
  bounded by the scratch memory declared in init (2 MiB) and the host's batch limits. A frame that draws nothing
  new (or exactly the last frame's draws again into parts of their buffers it cleared first: the cursor over a
  menu) sends only one transparent pixel, so the host keeps showing the screen; a frame that changes part of the
  screen composes only those parts (at most 8 rectangles, clipped; the whole screen when they cover more than
  half of it). If the host's service stops (`-9`: device lost), the renderer stops drawing and the last picture
  stays; switching to the framebuffer path at run time is not done. Nothing gfx2d does reaches the simulation: it is drawing only, after the frame's update, and the
  smoke digests are unchanged.
  Tests: `Test_Gfx2dDriver` draws each blend mode and effect (8-bit and true colour, mirrored, tinted), the wall
  stencil, the cursor, primitives with a window, partial and repeated frames through both paths and compares the
  pixels (the gfx2d path through `client/Gfx2dReference.cpp`, a CPU implementation of gfx2d's batches and blend
  equations, within 2 per channel); a bounded cache; ctest `gemrb-valhalla-client-display-gfx2d` runs the display
  checks of `display-check.sh` with the scripted host's gfx2d (`gemrb-valhalla-client-host --gfx2d`).
- **Display size**: adaptive. Valhalla's hosts call `display_size` with the window's size only from the first
  render on (init sees the manifest's `logical_size`), so the client follows the display in every render until
  the GUI opens its first window: `Valhalla::ScreenForDisplay` (`client/ValhallaDisplay.cpp`) takes the display
  (divided by `ValhallaPixelScale`, default 1), grows it with its aspect to at least the game's smallest screen
  (`gemrb.ini` `MinWidth`/`MinHeight`, 1024×768 for the EEs, whose GUI is the 1024×768 window pack below that
  size) and the manifest's `min_size`, shrinks it to `max_size`, and `Interface::ResizeScreen` resizes the video
  driver, the window manager and the game window to it. Once windows are open the screen stays and the host
  scales the frame (live resizing of an open GUI would need every window re-laid out). The host fits the
  presented frame into the display, aspect-correct and centred (SPEC §6.2); pointers come in safe-area units
  measured on the presented frame (the manifest's `logical_size`, read from `manifest.toml` through
  `asset_read`), and `Valhalla::PointerToFrame` inverts the host's mapping for the last presented frame, so a
  pointer lands on the pixel under it at every display and frame size (tested in `Test_ValhallaDisplay` and
  `client/display-check.sh`).
- **Time**: everything drawn between ticks reads the presentation clock (`SetPresentationClock`, natively too),
  and the edge scroll moves by the scroll speed × the time since the last frame (`GameControl::TimedScrollStep`)
  instead of once per drawn frame: the launcher draws at the display's rate, which made it several times too
  fast at 120–240 Hz.
- **Input** (`core/Input/HostInput`): each update reads the seat's `pointer` (motion, buttons, wheel), `keys`
  (key down/up with GemRB key codes and text for printable keys) and `input` (pad buttons, sticks and triggers
  into the fork's controller mode, CONTROLLER.md, with its layout and radial menu, when `ControllerMode` is on), and
  the first real `touches` finger (not the launcher's mouse-emulated contact) as the left button, before the mouse.
  Everything goes into `EventMgr` as native events; values out of range are clamped or dropped. The manifests
  declare `requirements.inputs = ["gamepad", "pointer", "keyboard", "touch"]` (SPEC §7.3): without `"keyboard"`
  the launcher turns the keys into pad input and `keys` reports no keyboard; `"touch"` hides a touch front end's
  on-screen pad. The pad keeps driving controller mode either way.
- **Typing** (character and save names, the export name, any editable field). When a text field takes the focus
  (`FBVideo::StartTextInput`, also on a tap into the focused field) the client opens Valhalla's system keyboard
  (SPEC §7.8, `text_request`, inline mode: the box shows the field's text, its length limit, numbers only for a
  numeric field) and takes `text_event` each update (`ValhallaClientExports.cpp`, `TextEntry`): a change replaces
  the field's text (control characters dropped, the field's own limit applies), Done is the field's Enter, Cancel
  puts back the text it had. Another field taking the focus closes the box (`text_cancel`); so does the field
  being gone for 15 updates (a window that takes the focus from a modal one, as the game's does on an area change,
  leaves the field focused in its own window, and the box stays). GemRB stops text input whenever any field loses
  the focus, also in a window that merely hides, so only starts count. The text then reaches the
  server only as before, inside the command that uses it (a character's description, a save's name, both validated
  there). Pads and touch screens type this way; the launcher records the typing as the seat's input, so replays
  repeat it. Without the feature (`feature_available(7)` false), or for text the box cannot take (a biography over
  256 characters or with line breaks), the client makes the text from `keys` as before: letters (Shift for
  capitals), digits, US-layout punctuation, space, Backspace and Enter with key repeat
  (`HostInputMapper::CharacterForUsage`); chargen's **Random name** stays. `gemrb-valhalla-client-host --type U:TEXT`
  types on the scripted keyboard or, while its text box is open, into the box ('^' Backspace, '|' Done, '~'
  Cancel; `--no-text-entry` has no box), so a headless run proves both (session-two-seats.sh types seat 1's name
  and an export's name into the box; `--no-text-entry` types on keys).
- **Cursor** (SPEC host cursor, `cursor_set`): with `feature_available(25)` the window manager hands the cursor
  sprite and its hotspot to the host (`FramebufferHost::HostCursor`; greyed when the window under it says so;
  1 to 128 pixels a side) and does not draw it in the frame, so it moves at the display's rate, not the game's;
  without the feature, or for a larger cursor, GemRB draws it in the frame as before.
- **Exporting a character** (`file_save`, SPEC §6.5): the record screen's Export (`GUIRECCommon.ExportDonePress`,
  `GemRB.SessionExportCharacter`) saves the character's `.chr` (the server's own, from the actor details it sends
  every seat: `detail.chr`) and its two portraits to the player's device through the host's save prompt, one
  file at a time; the message window says how it went. Only the seat's own characters (`Game::SeatOf`), whatever
  the permissions panel says about viewing others' sheets; the host (`Game::HostSeat`) may export anyone's. Without the feature the button works as natively (a
  `.chr` in the ROM's characters folder, which a client's save folder holds). `--save-to DIR` answers the prompt
  in a headless run.
- **Sound per seat** (SPEC §20.9 roles): the manifest's one role, `player`, has `audio = "own"`, so a host with
  one output per seat (split-screen with headsets, `--seat-audio SEAT=DEVICE`) plays each client's stream on its
  seat's device. Every client mixes its own stream already: positional sound against its own viewport, its own
  selection and command voices; dialogue and area sounds are the world's and reach every seat.
- **GUI scripts: CPython 3.13 for WASI**, built by `platforms/wasm/build-cpython.sh` as a static `libpython3.13.a`
  (upstream's wasm32-wasip1 configuration: no threads, no dynamic loading, its C modules built in) and linked into `client.wasm`. The
  scripts and a trimmed stdlib (`platforms/wasm/valhalla/stdlib.txt`, 66 modules as `.py`, 3.4 MB) are read from
  the ROM's file view under `/python`. GUIScript runs the demo's GUI unchanged.
- **Audio**: GemRB's own mixer (`plugins/MixerAudio`: WAV, ACM, OGG through the usual readers, positional sounds
  panned and attenuated against the listener) mixes 48 kHz stereo in each update and streams it with
  `audio_stream_track` on two tracks, effects and music (the manifest's `[[audio.tracks]]`). `sound_load` takes
  only WAV and only at init, while GemRB's sounds are resources in BIFs found during play, so the event-triggered
  `sound_play` path does not fit; streaming keeps the engine's behaviour (ambients, speech, music cross-fades) the
  same as natively.

## 3. Native link protocol (TCP)

For `gemrb-server`/`gemrb-client` over core/Net's `SocketTransport` (message framing, ≤ 1 MiB per message,
TCP_NODELAY). Each message is a type byte then fields, little-endian, decoded bounds-checked like NetMessage:

| type | direction | fields |
|---|---|---|
| `C` hello | client → server | magic `GRBC`, protocol version u16, requested seat u8 (255 any), view versions supported (bitmask u8) |
| `W` welcome | server → client | seat u8, seats u8, view version u8, host ticks per sim tick u8, session seed u64 |
| `V` view | server → client | tick u32, base tick u32 (0 = key view), raw length u32, payload: the view, or `ViewDelta` against the base (§4.4) |
| `E` events | server → client | the tick's events for this seat, each u16 length + bytes (the Valhalla event format) |
| `K` commands | client → server | a `SerializeCommands()` list (the same bytes `command_send` would carry) |
| `A` ack | client → server | the newest view tick the client holds (the server's next delta base) |
| `B` bye | either | reason text |

The server keeps the last 32 views per seat; a view whose base is unknown to the client is answered by `A` with
tick 0, which makes the next view a key view. Details travel as ordinary events (§5), so TCP and Valhalla carry
them alike.

## 4. View version 2

Design rules, for low-end devices and for Valhalla's host transport, which already sends each view as
`LZ4(view XOR last acknowledged view)` (SPEC §20.8):

1. **Fixed-size records in a stable order** (by area order, then the area's actor order, which is the hash order):
   unchanged state XORs to zeros and compresses to almost nothing; a moving actor changes 4 bytes.
2. **Quantise** what has more precision than the client can use: positions to u16 (IE areas are < 65536 px), HP to
   i16, stance clock to u16 (clamped: the client only needs it for one-shot stances, a few seconds), orientation u8.
3. **Only what the seat may see**: non-party actors only where the party sees them, by the same rule the renderer
   uses (`IsExplored(pos) && IsActorSeen(actor)`, i.e. the party's shared fog, computed by the tick); doors and
   containers always (static, cheap after XOR); projectiles and visual effects in the seat's areas.
4. **Appearance in the record**: everything drawing needs (colours, armour level, weapon/shield/helmet animation
   refs, translucency) so a client never needs the CRE to draw an actor; the full character sheet goes to the
   detail channel (§5), only for party members.
5. **Versioned**: `ValhallaViewVersion=1|2` (default 2); `DecodeView()` reads both; v1 stays as documented.

### 4.1 Header (48 bytes)

| offset | field |
|---|---|
| 0 | magic `GRBV` (u32 0x56425247) |
| 4 | u16 version (2), u16 header size (48) |
| 8 | u32 total length |
| 12 | u32 simulation tick, u32 game time |
| 20 | u64 state hash |
| 28 | u8 seat, u8 flags (1 paused, 2 cutscene, 4 dialogue, 8 truncated), u8 area count, u8 party size |
| 32 | u32 party gold |
| 36 | u8 host ticks per sim tick, u8 seats, u16 section flags (1: fog of the camera area follows the areas) |
| 40 | u32 the newest sequence number of this seat's commands applied so far (+1; 0 none) |
| 44 | i16 reputation (×10 as the game keeps it), u16 the seats in the session (bit `p`: seat `p` has joined; §10a) |

Then the party: 16 bytes per member, as v1.

### 4.2 Areas

Per area a 24-byte header: char[8] name, u16 counts of actors, doors, containers, projectiles, visual effects
and area-animation states, u16 reserved ×2. Then the records:

| record | bytes | fields |
|---|---|---|
| actor | 48 | u32 ID, u16 x, u16 y, u8 orientation, u8 stance, u16 animation ID, i16 HP, i16 max HP, u32 state (`IE_STATE_ID`), u32 short name strref, u8 EA, u8 party slot (255), u8 flags (v1's), u8 armour level, u16 stance ticks (clamped), u8 colours[7] (`IE_COLORS`…, the palette ranges), u8 translucency (`IE_TRANSLUCENT`), char[2] weapon ref, char[2] offhand (shield) ref, char[2] helmet ref, u8 weapon type (`IE_ANI_WEAPON_*`), u8 visual flags (1 avatar removed, 2 invisible/hidden by `IE_AVATARREMOVAL` or state, 4 has overhead text), u8 reserved ×2 |
| door | 12 | as v1 |
| container | 44 | u32 ID, u16 index, u16 type, u16 x, u16 y, u32 flags, u16 item count, u16 reserved, char[8] ×3 the first three items (a pile's ground icons) |
| projectile | 32 | char[8] name, u16 type, u8 orientation, u8 phase, u32 caster, u32 target, u16 x, u16 y, i16 z, u16 destination x, u16 destination y, u16 travel ticks |
| visual effect | 24 | u32 owner actor ID (0: the area), char[8] resource, u16 x, u16 y, i16 z, u8 phase, u8 flags (1 VEF, 2 static), u16 phase ticks, u16 reserved |
| area animation | 2 | u16 flags of the area's animation i (`AreaAnimation::Flags`: active, …), in the area's order |

**Fog** (section flag 1, camera area only): u16 width, u16 height (in fog cells), then the explored bitmap and the
visible bitmap, ⌈w·h/8⌉ bytes each. A BG2 town area is ~160×120 cells: 2 × 2.4 KB, all zeros after XOR unless the
party moves into new ground. The client does not recompute fog (the explored history lives on the server).

Size: header 48 + party 6×16 + area 24 + 30 actors × 48 + 20 doors × 12 + 10 containers × 44 + fog ≈ 7.5 KB for a
busy area: far inside `view_max` (64 KiB default).

### 4.3 What the record does not carry

Pixel-exact walk interpolation (the client interpolates, §7), animation frames of looping stances and area
animations (cosmetic, wall clock, as today), overhead text and sounds (events), selection circles' colours
(derived from EA and selection), portraits and names beyond the strref (static data and details).

### 4.4 Deltas (native link)

`ViewDelta`: the view XOR the base view (the shorter one zero-padded to the new length), then runs coded as
`varint zeros, varint literal count, literal bytes`, repeated; header: u32 new length, u32 base length. Decoding
checks every run against both lengths and refuses output beyond `ValhallaViewMax`. Deterministic and allocation
free on the hot path (the output buffer is reused). Valhalla's host placement does the same with LZ4, so `client.wasm`
always reads whole views; only the native link uses `ViewDelta`.

## 5. The detail channel

What the UI needs beyond the view, for **party members** (the whole party, to every seat: seats may look at each
other's sheets, only owners may change them): inventory, spellbook (known, memorisable, memorised), stats (base and
modified), effects (portrait icons, the record screen), PC stats (quick slots, kill counts, portraits, sound set),
and game-wide values (reputation, journal, formation, chapter).

- **Carrier**: events (reliable, ordered: Valhalla's `event_send`, the native link's `E` messages), type 32
  `Detail`, chunked to ≤ 1024 bytes: u32 subject (actor ID; 0 the game), u32 version, u16 chunk, u16 chunks, u32
  total length, u8 kind, payload. Reliable and ordered, so a client needs no acknowledgement: it reassembles in
  order and drops an incomplete version when a newer chunk 0 arrives. Bounded (≤ 256 KiB, ≤ 256 chunks).
- **Kind 1, party member**: the actor as a CRE (`ActorMgr::PutActor`, the format saves use: base stats,
  inventory, spellbook, effects, portraits, scripts), then the 256 modified stats (u32 each, so the client shows the
  server's values instead of re-running effects), then the PC stats the CRE lacks (quick weapon/spell/item slots,
  quick spell types), then, only when the actor has any, its 5e reaction settings that differ from the defaults
  (u8 count ≤ 64, then per setting char[8] reaction key and u8 setting 0–2; `ActorCombat5e::reactionSettings`),
  then, only when the actor has class feature state, the features: u8 pending metamagic bits, u8 pool count
  (≤ 48: the class features' pools and the free-prepared books' spent slots, `*SLOTW1`..`*SLOTW9` and
  `*SLOTP1`..`*SLOTP7`), then per pool char[8] name and u8 points used (the reaction count can be 0 when the features follow).
  The client imports it with `ActorMgr::GetActor()` into the presentation actor.
- **Kind 2, game**: reputation, formation, journal entries, the chapter variable, party gold (also in the view).
  After the notes and text screen sections (§8a), only while the game waits for answers: the 5e reaction prompts
  (`Game::reactionPrompts5e`; u16 count ≤ 64, per prompt u32 id, actor, source, tick and char[8] reaction). The
  text screen section is then present with serial 0 when no screen is open. The presenter copies them into the
  mirror's game, where `GemRB.GetReactionPrompts5e()` and `Reactions5e.py` read them.
  Then, only during a 5e turn-based fight (`Game::turnBased5e`, 5e/README.md "Turn-based mode"; the prompts' count is
  then 0 when none are open): u8 suspended (0/1), u32 round, round base, turn serial, turn start (`RealTime`), u8
  turn flags, u32 movement used and movement budget (1/48 ft), u16 combatant count (1–256), u16 current index (below
  the count), then per combatant u32 global ID (not 0), i32 initiative (−100–100) and u8 DEX. Anything else, or
  bytes left over, refuses the whole detail. The presenter copies it into the mirror's game, where
  `GemRB.GetTurnBased5e()` and `TurnBased5e.py` read it; the turn's ticks are not sent (the strip counts the time
  left from the turn's start).
- **When**: a party member's detail is rebuilt when a command naming it applied this tick, and otherwise one party
  member per tick round robin; it is sent only if its bytes differ from the last ones sent (the server keeps the
  last sent bytes per subject). A new or reconnected seat gets everything. Every 300 ticks a refresh round sends
  each subject's last bytes again, one a tick, with bit 7 of the kind set (`DetailRefresh`), for a client whose
  server was repaired after a desync (VALHALLA.md, "Desync recovery"); a client that has them already drops them.
- **Cost**: one CRE export per tick (~2–6 KB), nothing on the wire when unchanged.
- **Per-seat subjects**: details that only one seat may see are sent with that seat's events only (`AddEvent`
  to the seat): subject `0xFFFF0000 | seat` for the container, `0xFFFE0000 | seat` for the store (server global
  IDs stay below these). A closed one is sent once more, empty, to whoever had it.
- **Kind 3, container** (to the seat whose party member opened it: the `Action` command with
  `CommandFlag::OpenContainer`, once `UseContainer` reached it, `Interface::IsContainerInUse()`): u8 format (1),
  u32 opener actor, u32 container ID (0: closed, then no items), u16 index in the ARE's container list (0xFFFF a
  pile made at runtime), char[8] area, u16 type, u32 flags, u16 item count, then 20 bytes per item: char[8]
  resref, u16 expiry, u16 usages ×3, u32 flags. Exact length; at most `MaxDetailSize`.
- **Kind 4, store** (to the seat of the party member that started the dialogue that opened it, else seat 0):
  u8 format (1), u32 owner ID, char[8] name (empty: closed, then nothing else), u32 STO length, the STO as
  `StoreMgr::PutStore` writes it (stock, prices, markups, drinks, cures), u16 item count, the availability bitmap
  (⌈count/8⌉ bytes: the item's availability triggers hold, evaluated on the server), then per item u16 amount
  being bought and u8 selected (the trade being prepared, which an STO import forgets). The client imports the
  STO with the STO importer (bounded stream; the importer refuses counts larger than the file), drops the
  unavailable items and clears the triggers, so nothing is evaluated on the client.
- Dialogue is events (5–7, §8).

## 6. Client world and presenter

### ClientWorld (data)

Per seat: the last view (decoded), the previous one (for interpolation), receive time of each, the pending events,
and the details reassembled per subject. API: `ApplyView(bytes)`, `ApplyViewDelta(bytes)`, `ApplyEvent(bytes)`,
`Actor(id)`, `Interpolated(id, alpha)`, `TakeEvents()`, `Detail(subject)`. Every input is untrusted: decoding
reuses the bounds-checked `DecodeView`/`DecodeEvent`, and a malformed input leaves the world unchanged.

### ClientPresenter (engine objects)

- **Game**: `new Game()` set as `core`'s game, `commands.networked = true`, never ticked. The `Scriptable` ID
  counter is moved to a high range (`0x40000000`) at start so locally created objects (the map, info points,
  doors and containers before their IDs are known) never collide with server IDs; presentation actors get **the
  server's global ID**, so commands built from them by `GameControl` name the right actors and
  `GetActorByGlobalID()` works.
- **Areas**: every area of the view (the camera's first, then those of party members elsewhere) is loaded from
  local files once (`ClientPresenter::PrepareMap`: `Game::GetMap(name, true)`), and **the ARE's own actors are
  removed**: actors come only from views. Each mirror actor lives on the map its record's area names and moves
  between maps with it, so party members in other areas keep portrait, hit points and sheet.
  Doors are matched by index (same ARE, same order) and take the server's ID and open state; containers by index
  on first sight (taking the server's ID), piles created at runtime are added at their position
  (`Map::AddContainer`) with the record's items for ground icons; piles the server no longer has are removed
  (unless the view was truncated). Area animations take the low 16 bits of their flags (active, …) in order.
- **Actors**: created on first sight with the record's animation ID and appearance (`Actor::SetBase` of the colour
  stats, `SetAnimationID`, weapon/offhand/helmet refs, armour level), joined to the party in their party slot,
  removed when they leave the view. Each frame: interpolated position, orientation, stance (`SetStanceDirect`)
  and stance clock (`SetStanceTicks`) from the mirror, so `Actor::AdvanceAnimations()` shows the same one-shot
  frames as the simulation (S2) and looping stances advance by the wall clock as before.
- **Details**: imported CRE → a fresh `Actor` whose inventory, spellbook, effects and stats replace the
  presentation actor's (`Actor` swap in party slot and map, between frames, keeping position and ID); then the
  server's modified stats are written over the recomputed ones.
- **Projectiles** and **visual effects**: created from the PRO/VVC/VEF resource on first sight, keyed by
  (area, resource, caster/target or owner, index), positioned from the records each tick, dropped when gone (no
  simulation phase logic on the client: the record's phase and clock drive the frame). A projectile is shown
  with `Projectile::Present` (`Map::PresentProjectile`: travel and shadow animations, position, height,
  destination, orientation, the S2 clock); it interpolates between its last two positions. Explosions, line and
  wall projectiles are not drawn yet (their state is the server's; the record says only `EXPIRED`). Visual effects
  on actors go through `Actor::AddVVCell`, on the area as `VEFObject`s; their phase, phase ticks, delay, height
  and position follow the record (`Actor::RemoveVVCell`, `Map::RemoveVVCell` drop them).
- **Map queues**: the presenter calls `Map::GenerateQueues()`/`SortQueues()` after updating actors (the tick did
  this on the server), and sets the explored/visible bitmaps from the fog section.

### What must not run on the mirror

`Game::SimulationTick()`, `Map::UpdateScripts()`, effect application (`RefreshEffects` is called once on import,
then replaced by the server's modified stats), `Actor::UpdateActorState()`, pathfinding, `GameControl` side
effects that are not commands (none left after S3 except presentation: selection, camera, cursor). A debug guard
(`ClientMode` + `SimulationWriteGuard` armed) can flag writes in a test run.

## 7. Interpolation

Views arrive at 15 Hz; the screen runs at the display rate. The client draws at
**render time = latest view time − one tick + elapsed**: positions are linear between the previous and the latest
record (`alpha` = elapsed / tick length, clamped to [0, 1]; under Valhalla elapsed is read from the client's
presentation clock (§2), natively in milliseconds), so movement is smooth at the cost of one tick (67 ms)
of display delay. Exceptions: an actor whose step exceeds a jump threshold (teleports, area entry: more than
2 × the fastest walk per tick), new actors, and paused views (alpha held) snap. Orientation, stance and the stance
clock switch with the latest record (one-shot stance frames change at ≤ 15 fps anyway). Projectiles interpolate
the same way; the camera follows interpolated positions. Commands are built from what is drawn (interpolated
points are only cosmetic; a click's map point is the same on any client).

## 8. Events

| event | client action |
|---|---|
| 1 sound, 2 speech | `core->GetAudioPlayback()` (positional when flagged), the speech channel for 2 |
| 3 text | `displaymsg` into the message window (GemRB markup kept) |
| 4 overhead text | `Scriptable::overHeadText` on the presentation actor/door/container with that ID (or at the point) |
| 5 dialogue open, 6 state, 7 close | a client-side dialogue view: the message window shows the state's text and the choices; picking one sends `DialogChoose(serial, index)`; close restores the windows (details below) |
| 8 text screen | the GUI's own text screen (chapter text, Done); closing it sends `DismissTextScreen` with the serial (§8a) |
| 9 attack roll | the message window, if the player's options show attack rolls (Options, Feedback) |
| 16 area change | load the new camera area (§6) |
| 17 command rejected | log; the message window in debug builds |
| 38 permissions | the mirror's seat permissions (§10b); refreshes the Party control and Permissions windows |
| 18 events dropped | log |
| 19 sequencer offer | to the seat owning the actor: u32 actor, u32 highest spell level, u32 count \| target << 16, name8 source spell; the presenter sets `P0` (the mirror's party slot), `P1`, `P2` and the actor's spell cast on it, then raises `EF_SEQUENCER` (`GUIMG.OpenSequencerWindow`); the window's answer is the `ApplyEffect` the server checks against its offer (§10) |
| 32 detail | reassemble, then import (§5) |

**Dialogue** (M4). The server runs the DLG; the client only shows it. Event 6 (`DialogState`): u32 serial
(`DialogHandler`'s choice serial), u32 speaker, u32 partner, u32 state strref, text (up to half the event), u16 choice count, per choice i32 transition index, u32
the transition's text strref and its text (≥ 10 bytes each; choices that do not fit are left out), then u8 button
(0 none, 1 continue, 2 end: a state whose only way on is a transition without text) and i32 the transition the
button takes. The options are already filtered by the server (their conditions are simulation state); the serial
names the state, so a choice made for an older state is refused.
- Opening: a headless server has no GUI to send the opening choice (`Interface::HandleGUIBehaviour`); the server
  does it itself after each tick (`Server::OpenDialogue`): when a dialogue started and the `DialogChoose`
  variable asks for the opening state, it queues `DialogChoose{-1, serial, 1}` from `ServerSeat` (255) for the
  next tick, so replays and other servers do the same. `Server::Start` resets the choice serial and that
  variable (they live in process-wide objects).
- Client (`ClientPresenter::OpenDialogue/ShowDialogueState/CloseDialogue`): opening sets `DF_IN_DIALOG`,
  disables the `NOT_DLG` views and runs `GUIWORLD.DialogStarted`; a state sets the handler's serial
  (`DialogHandler::SetChoiceSerial`), the speaker's portrait and the numbered options in the message window, whose
  selection submits `DialogChoose` (`Interface::SubmitDialogChoice`); a button state sets `DialogOption` and the
  continue/end window flag, so the GUI's own button (`GUIWORLD.CloseContinueWindow`) sends the choice; closing
  restores the windows (`GUIWORLD.DialogEnded`). `ClientWorld::CurrentDialogue()` keeps the decoded state for
  scripts and checks.

### 8a. Text screens

The `TextScreen` and `IncrementChapter` script actions (and rest dreams) pause the game and ask the GUI for its
text screen; the GUI unpauses when the player closes it (`TextScreen.py`: `GemRB.GamePause(0, 3)`, a `Pause`
command). A headless server has no GUI, so before event 8 nothing ever closed it: the demo's first script
(`IncrementChapter`) left every session paused, and a tap to walk was accepted (the actor got its action and
destination) but nobody moved, so the views kept the party where it started. Now `Game::StartTextScreen()`
emits event 8 (u32 the `CHAPTER` global, the table resource); `ClientWorld::LatestTextScreen()` keeps it as state
(a count, so one that arrived while the client was still in its start screens is shown once it enters the game),
and `ClientPresenter::PresentTextScreen()` sets the mirror's `Game::TextScreen` (a plain name or none) and
`CHAPTER`, then raises `EF_TEXTSCREEN`: the GUI shows its text screen, and its Done button sends the unpause. The
pause stays simulation state; only a player's command lifts it.

Text screens have a server-side serial (`Game::StartTextScreen()` pauses, counts the serial and opens it;
`Game::OpenTextScreen()` is the open one's serial, 0 for none). Event 8 carries the serial after the resource,
the game detail (kind 2) carries the open screen as an optional trailing section (after the notes section, whose
count may then be 0: u32 serial, u32 chapter, u16-length table name of at most 8 bytes; only while one is open,
so the detail's bytes are as before otherwise), the state hash includes the open serial only while one is open
(the goldens stand) and the sidecar keeps the serial and whether it is open (`TXSC` chunk, only after the first
screen). `TextScreen.py` reads the serial when it starts (`GemRB.GetTextScreen()`; it no longer sends a pause of
its own then) and its Done sends `DismissTextScreen` 45 (ints[0] the serial; `GemRB.DismissTextScreen`) instead
of the general unpause. The server closes the screen and lifts its pause for the **first** Done of any seat
(co-op: whoever reads faster goes on for everyone); a second seat's Done, a duplicate or a late one names a
screen that is no longer open and is a no-op, so it cannot lift a pause another player set since. Any unpause
(`Interface::SetPause(Off)`: a `Pause` command, the server's auto-unpause) also closes the open screen, for the
same reason. Other seats' windows stay up until their players close them (their Done does nothing).
`ClientWorld::LatestTextScreen()` takes the screen from event 8 or from the game detail (`serial`, `open`: a
new serial counts as a new screen), so a client that connects while one is open is shown it: the link server
sends a joining client the details sent before it joined (`Server::DetailsForJoin()`: the game's, the party's
and its seat's own) right after its key view. The presenter sets the mirror's open serial, which
`GemRB.GetTextScreen()` reads.
## 9. UI state: where each window reads from

| UI | needs | source |
|---|---|---|
| portraits, HP bars, party order, selection | party slots, HP, state flags, portrait resref | view (party + actor records); portrait names from details |
| action bar, radial menu | quick weapon/spell/item slots, innates, modal state, equipped weapon | details (kind 1) + view (state) |
| inventory | slots, items, charges, flags, held item, encumbrance | details; item definitions (ITM) from local files |
| spellbook / priest scroll | known, memorisable, memorised | details; spell definitions (SPL) locally |
| record screen, level-up | base/modified stats, class levels, XP, proficiencies, effects | details; tables locally |
| journal | entries | details (kind 2); text from TLK locally |
| dialogue | text, options, serial, button | events 5–7 (§8) |
| containers, stores | contents, prices, availability, the prepared trade | details kind 3/4 (§5) |
| map, world map | area visited flags, map notes | details kind 2 (world map status), view (fog) |
| options, save/load | local config; saving is a server operation | local / a future server verb |

Static data (2DA tables, TLK strings, ITM/SPL/BAM/portrait images, WED/TIS/ARE geometry) is always read locally
from the client's copy of the game; views and details only carry what changes.

## 10. Commands from the UI

Every mutator already produces a `Command` (S3; ARCHITECTURE.md lists them). In a client:
- `Game::SubmitCommand()` queues into the mirror's `CommandQueue` (networked); the presenter drains it each frame
  into the link (Valhalla: one `command_send` per update; native: a `K` message);
- `Game::RunCommand()` (GUI-synchronous verbs) returns `PredictCommand()`'s answer on the mirror, as in lockstep
  networked play, and the GUI refreshes when the detail arrives (`EF_COMMANDS`/`CommandsApplied` is raised by
  the presenter after importing a detail);
- leaving the container and store windows are commands too (`LeaveContainer` 34, `LeaveStore` 35, from
  `GemRB.LeaveContainer`/`LeaveStore`), as both are simulation state (the open container, the current store);
- the window audit (§11) moved the remaining GUI mutators a window needs in a session onto commands:
  `InventoryItem` 36 (ints {slot, value, op, mode}: mode 0 changes item flags, a peer only `IDENTIFIED` with OR;
  mode 1 removes `value` of the slot, 0 all, e.g. a scribed scroll), `PlayerSetting` 37 (mode 0 the AI script at
  an index, a peer only `SCR_CLASS`; mode 1 the sound set, a peer only a name of at most 32 characters of
  `[A-Za-z0-9_-]`), `StoreItem` modes 3 (a store's cure on a party member, the store owner casting) and 4 (a
  temple donation: no store needed, the reputation increase from `reputatio.2da` as the result), `SetStat`
  with the `MemorizableSlotsStat` flag (0x2000 | type<<4 | level, a value of at most 255; spell slot counts
  from the spellbook and level-up), and `UseItem` for the identify scroll (`HasSpecialItem`, a peer only the
  flags `UI_SILENT|UI_FAKE|UI_NOAURA`, never free charges). `UseItem` with no target used to crash (it now
  targets the user);
- the M4 left-overs (§11) are commands too (branch `client-rest`, `core/CommandEffects.cpp`, `CommandGame.cpp`,
  `CommandItems.cpp`; tests in `tests/core/Test_GUICommands.cpp`):
  - `ApplyEffect` 38 (`GemRB.ApplyEffect`, `DispelEffect`, `RemoveEffects`; ints {`EffectOp`, p1, p2, timing},
    resref resource 1, text the opcode name and optional resource 2/3 and source, one per line, each a plain
    resref). A peer only the GUI's own effects on a creature it commands: `Proficiency` (a proficiency stat,
    0–5), `HLA` (an ability in `lu<abbr>.2da` of the actor's classes or kit at its level, alignment, count,
    prerequisites and exclusions as `LUHLASelection` reads them, the batch's earlier picks counted),
    `ChangeBardSong` (a song the actor knows, by its index), `Reveal:Tracks` (no parameters),
    `Sequencer:Store`/`CastSpellOnCondition` (only answering a sequencer or contingency an effect offered the
    actor, `Game::OfferSequencer`: its source, kind, target/condition rows, spells memorised, ready and of a
    level it takes), `SpellFocus` (iwd2: the `splfocus.2da` bonus for the actor's stat); dispels of
    `Proficiency`, `CastSpellOnCondition`, `SpellFocus`; `RemoveBySource` of a class ability the actor's
    `clskills`/`kitlist` tables list. `ApplySpell` (verb 16) from a peer: the actor itself as
    caster and a spell it has, knows, is due as an HLA or class ability, or gets from an iwd2 feat;
  - `PrepareSpontaneousCast` 39 (a ready memorisation at level ints[1] of book ints[0] is depleted for a known
    replacement of the same book and level: checked for every seat) and `ConsolidateLoot` 40 (the actor's
    explored piles come to its feet; a peer only for an actor it commands);
  - `Bag` 41: a bag of holding is a store per seat, the right-hand store beside the open store (detail
    subject `BagSubject(seat)` = `0xFFFD0000 | seat`, kind 4) or the inventory's bag window (the bag becomes the
    current store). Opening needs the bag item (`SLOT_BAG` type, its STO exists) in the named inventory slot of
    an actor the seat commands; a store-item command naming a right-hand store must name the seat's own;
    leaving the store closes the bags beside it. Open bags are not saved, and closing them on load is
    correct: an open bag is a window's state over a store (beside the current store, or the inventory's
    bag window as the current store), and neither the current store nor a GUI window is part of a save;
    the bag's contents are its STO, which the save keeps, so nothing is lost. A load closes the current
    store first (`Interface::TryLoadGame`, whose `SaveAllStores` would otherwise free it under
    `CurrentStore`), the open bags go with the old `Game`, and the clients' store details go empty;
  - `JournalEntry` 42: the player's own note travels as UTF-8 text (strict UTF-8, no controls but tab and
    newline, 1–1024 bytes; at most 1024 notes, 128 KiB) and becomes a game string with a strref in
    `Game::PlayerNoteBase` (0x00E00000) + n, held by `Game`, saved in the sidecar `NOTE` chunk, hashed with the
    journal (only when there are notes, so the goldens stand), sent in the game detail (kind 2) and resolved
    by `Interface::GetString`. A peer may add notes only (no strref entries, no deletions);
  - `LeaveParty` 43 and `EndCutScene` 44: commands in single player, refused from every non-host seat (the
    `LeaveParty` script action left the peer action allowlist too);
  - `DismissTextScreen` 45 (ints[0] the text screen's serial, nothing else): closes that screen and lifts its
    pause if it is the open one, else a no-op; any seat (§8a);
  - the sequencer and contingency window: the server announces each new offer (`Game::OfferSequencer`, made
    by the effect that also raises `EF_SEQUENCER`) after the tick to the seat owning the actor (event 19,
    `Server::AnnounceSequencerOffers`), once per offer; the client opens its window from it (§8);
  - store trades are priced on the server: `StoreItem` modes 5 (buy, sell or identify the selection, steal
    store item ints[0] with the server's roll; a failed theft applies the penalty and closes the store, as
    `GUISTORE.StealPressed` closed its window: the store detail goes empty and the client's presenter runs
    `GUISTORE.StoreClosedByServer`, which closes a store window still open), 6 (a drink), 7 (a room), and the cures (3) and donations (4)
    are paid by the applier (`CommandDetail::StoreItemPrice`/`StoreCurePrice`, ported from `GUISTORE.py`;
    `GemRB.StoreTrade`, `GemRB.StoreService`);
- **peer rules for gold and stats** (`CheckPeerCommand`; the host seat keeps full rights, single player is the
  host):
  - `PartyGold`: refused from peers (a zero change, feedback only, passes). Gold moves only through `StoreItem`
    trades the server prices: no unpaid buy, sale, identification or theft (mode 0 moves without payment only
    between the seat's own inventory bag and the actor carrying it; selections are free), no `StealFailed`
    (mode 2: the theft's roll is the server's), donations only at a store offering them and never negative;
    every paid mode checks the store offers the service and the party has the gold, for every seat;
  - `SetStat`: a party member under the players' control, the PCF flag 0 or 1, and only these stats within
    bounds: hit points and maximum hit points (≥ 0, at most 255 above the value before, the batch's earlier
    parts counted), THAC0 0–40, saves 0–40, levels 1–3 0–50, lore and thief skills 0–255, proficiencies 0–5,
    `IE_FREESLOTS` and racial enemy 0–255, `IE_IDENTIFYMODE` 0, the paper doll's colours 0–255, `IE_XP` only
    down (dual-classing), `IE_MC_FLAGS` only adding `MC_WAS_*` bits, `IE_CLASS` 0 or the current class
    (level-up re-applies it) or a dual-class combining the current single class with one more (`classes.2da`
    `MULTI`), the modal feats' settings (`ExtraSettingsStat` | 0–15) 0–5, spell slot counts
    (`MemorizableSlotsStat`) 0–255; with 3rd edition rules also the iwd2 skills, unspent skill points, racial
    enemies 2–8, class levels 0–30, resistances 0–100, and `IE_KIT`/`IE_SPECFLAGS` only adding (one kit,
    `SPECF_MONKOFF`/`SPECF_PALADINOFF`). Everything else (ability scores, reputation, gold, intoxication, AC,
    ...) is refused. A level gain (a level stat above its value before) needs the experience: at most the
    level `xplevel.2da` gives any of the actor's classes for its XP after the batch's earlier parts
    (`CommandDetail::LevelDue`, `LUCommon.GetNextLevelFromExp` with all the XP, an upper bound for multi-,
    dual- and 5e classes; no limit without the table). Where the game has the tables for it
    (`SessionLevelUp::Supported`, not 3rd edition), the gains themselves (HP, max HP, levels, lore, thief skills,
    proficiencies up; THAC0, saves down) are refused from `SetStat`: they come from the `LevelUp` command, which the
    server computes from the choices (VALHALLA.md "Level-ups"); only the dual-class window's batch and the 5e
    per-class level-up keep these bounds;
  - **HLAs** (`ApplyEffect HLA`, and the HLA's spell): besides the per-ability rules, all the actor's HLA
    effects and the batch's earlier ones stay below the total its levels allow (`lunumab.2da` as
    `LevelUp.py` counts: every level of each class from `FIRST_LEVEL`, a multiclass's `MULTI<n><CLASS>` rows
    with all classes past it, divided by the class's `RATE`; a dual-class as its better class at its highest
    level; none in a 5e per-class level-up, which offers none; no limit without `lunumab.2da`). The levels
    are those after the batch's earlier `SetStat`s, so the picks go in the level-up batch (`LevelUpPicks`).
    An HLA's `ApplySpell` (AP_) or `LearnSpell` `LS_MEMO` (GA_, "learn it or memorize another one") is
    accepted only with its `HLA` effect as the next part of the batch, which `LUHLASelection` always sends
    (outside a level-up in a batch of its own), so a spell cannot be taken without its count;
- **peer rules for spells** (`LearnSpell`, `core/CommandSpells.cpp`, `CommandDetail::CheckPeerLearnSpell`;
  tests in `tests/core/Test_PeerRules.cpp`): a party member the seat commands, no target, a plain resref of a
  spell that exists, flags within `LS_ADDXP|LS_LEARN|LS_STATS|LS_MEMO`, book −1 or a valid type, level −1–8,
  and one of what a GUI flow teaches:
  - **scribing** a scroll: the `LearnSpell` part of a batch whose next part is `InventoryItem` mode 1 removing
    one of the scroll (`Spellbook.LearnFromScroll` sends both in `BeginCommandBatch`/`EndCommandBatch`), the
    slot's item a scroll whose second header teaches that wizard spell (`Spell:Learn`,
    `CommandDetail::ScrollSpell`, as `GemRB.GetItem`'s `Spell`) and an actor whose class scribes (a
    `MAGESPELL` class that is not a sorcerer-style book), so a retry costs a scroll;
  - **innates** (`LS_MEMO`, not yet known): a sequencer's or contingency's stored spell (`<source>D`, the actor
    carries the `Sequencer:Store`/`CastSpellOnCondition` effect of that source), a class or kit ability at the
    actor's level (`GA_` and plain entries of its clab), an HLA it is due (`lu<abbr>.2da`, as `ApplySpell`);
  - **picks** (flags 0; not with 3rd edition rules): a wizard or priest spell of the actor's class list (`spells.2da`
    count, `hidespl.2da`), its school and alignment usable, of a level the class casts. A memorising priest
    learns its whole list up to a level it has slots for (the batch's slot `SetStat`s counted). A chooser
    (sorcerer-style books, 5e prepared priests by `5eclass.2da`/`BookType`) picks within the known-spell table
    (`5eclass.2da` `KNOWN` with the 5e mod, else `MXSPLSRC`→`SPLSRCKN`, `MXSPLBRD`→`SPLBRDKN`, `SPLSHMKN`,
    `SPLWIZKN`): outside a level-up up to the table at its current level (chargen-like picks), inside a
    level-up batch (a level `SetStat` or `TakeClassLevel5e` earlier in it) the new spells the levels gained
    add, the batch's earlier picks counted. `LUSpellSelection` and `LUHLASelection` therefore defer their
    learns into the level-up batch (`LevelUpPicks`, sent by `LevelUp.LevelUpDonePress`). A dual-classed wizard
    at its first new level picks as from `SPLWIZKN` level 1.
  Anything else (a spell outside the lists, a spell of a level not yet due, another seat's actor, known
  spells again) is refused; the host seat keeps full rights (the console);
- verbs that apply locally without a game (chargen) are not available in a client (a "join with this
  character" command is future work, as for lockstep).

## 10a. Seats: who commands which party member

- The **host** (seat 0) commands every party member by default. `player_count()` (`features.max_players`) only caps
  how many people can join; people join and leave whenever they like (Valhalla's `player_active`, SPEC §24.18;
  natively a link client's hello and disconnect).
- `AssignSeat` (verb 46) hands party members to a seat: `actors` (party members, each once) → seat `ints[0]`
  (0–15; 0 gives them back to the host). Without actors it gives everything seat `ints[1]` holds back to the host
  (`ints[0]` must be 0): what the server itself sends, as seat 255, when a seat leaves. Only the host seat (and
  the session) may send it; `CheckPeerCommand()` refuses it from any other seat. The assignment is simulation
  state: `Game::SeatOf()`, the `game/seats` state hash section (only when something is assigned, so single
  player keeps its hashes) and the sidecar's `SEAT` chunk (party slot, seat, scripting name; a slot whose
  member changed is skipped).
- **Ownership checks** (`CommandDetail::CheckSeatOwnership`, run by the server at intake and again by
  `CheckPeerCommand()` at apply time when the queue's `seatOwnership` is on, i.e. in a session): a seat's
  commands may name only the party members assigned to it (plus charmed and summoned creatures, which answer to
  everyone), in actions, `DropItem`'s handing member, both `SwapPCs` slots and every part of a batch. A command
  queued before a reassignment that applies in the same tick is refused when it applies. Lockstep netplay and
  single player keep the old rule (every seat commands the party).
- **Joining mid-session:** the joiner gets a key view (Valhalla, or the link's welcome) and every party
  member's details (`Server::SetSeatActive()` → `DetailsForJoin()`; the link sends them with the welcome).
  **Leaving:** the seat's input is no longer accepted and its members return to the host with the next tick.
- **On the client** the presenter copies the owners from the view's party records into its mirror
  (`Game::SetSeatAssignments`) and the active seats into the queue (`sessionSeats`, `sessionSeat`); members a
  seat gains are selected and those it loses deselected. GUIScript: `GemRB.GetSessionSeats()` (None outside a
  session, else `{Seats, Seat, Host}`), `GemRB.GetPlayerSeat(pc)`, `GemRB.AssignPlayerSeat(pc, seat)`.
- **GUI** (`GUIScripts/PartyControl.py`): once a second player joined (or a member is assigned), each portrait
  shows a small badge with its seat's number (1 the host) in the seat's colour; nothing in single player or
  while the host is alone. Then, for the host, right-clicking a portrait (B in controller mode) opens the Party
  control window instead of the usual right-click action; it is also on the `Party_Control` key
  (`keymap.2da`). It lists the
  party, one button per member that cycles host → joined seats (left click forward, right click back; D-pad and
  A in controller mode); Escape or Done closes it.

## 10b. Seat permissions: what the host allows each seat

The host is an ordinary player in play; its extra powers are session management: handing party members to seats
(§10a) and deciding what each other seat may do. Seven switches per seat (`SeatPermission` in `Command.h`):

| bit | switch | default | checked by |
|---|---|---|---|
| 0 `StoreGold` | spend the party's gold in stores | on | `StoreItem` modes that pay: a cure (3), a donation (4), a trade buying or identifying (5 with `Buy`/`ID`), a drink (6), a room (7). Selling and browsing stay allowed |
| 1 `Travel` | move the party to another area | on | `Travel`, `ClickTravel`, `UseExit`, and the travel region itself (`Map::SeatMayTravel`: a member of such a seat walking onto an exit does not take the party along; a throttled message says why) |
| 2 `Dialogue` | start conversations | on | `Action` with `CommandFlag::DialogTarget` or a `Dialogue`/`Dialog`/`Interact`/`PlayerDialogue` action. Answering a conversation someone else started stays allowed |
| 3 `ViewSheets` | view other players' character sheets | on | the client only (below) |
| 4 `Pause` | pause and unpause | on | `Pause` |
| 5 `LevelUp` | level up and change its own characters | on | `LevelUp`, `TakeClassLevel`, `ChooseFeature5e`, `SetStat`, `PlayerSetting` (the level-up, class feature, record and customisation screens) |
| 6 `OthersInventory` | manage other players' inventories | off | lets `PickUpItem`, `DropItem` and `ContainerItem` name the party members of other seats (§10a's ownership check otherwise refuses them); without it a seat may still *give*: a `DropItem` of what it holds into another seat's party member is allowed, as long as it displaces nothing there (an occupied slot that does not stack is refused at the intake and again when it applies), while taking items out, or rearranging, stays refused |

- `SetPermissions` (verb 62): seat `ints[0]` (1–15) gets the bits `ints[1]` (0–127); no actors, target, text,
  resref, flags, point or further numbers. Only the host seat sends it (`CheckPeerCommand()` refuses it from any
  other seat, the server's intake as `NotPermitted`); the host's own seat always has every permission and cannot
  be named. The permissions are simulation state: `Game::SeatPermissions()`, the `game/permissions` state hash
  section and the sidecar's `PERM` chunk (seat, bits; untrusted on load: a bad chunk is ignored), both only for
  seats that differ from the defaults, so sessions that never change them keep their hashes and goldens.
- **Enforcement** (`CommandDetail::CheckSeatPermissions`): at the server's intake (refused with `CommandRejected`
  reason 7, *not permitted*, and the text "the host has not allowed this seat to …") and again by
  `CheckPeerCommand()` when the command applies, so a permission revoked earlier in the same tick wins; batches
  part by part.
- **Events**: `Permissions` (38, to every seat whenever they change, and to a joining seat when they are not the
  defaults): u8 seat count (1–16), then u8 bits per seat; seat 0 must have every bit, nothing may be left over.
  The presenter copies them into the mirror (`Game::SetAllSeatPermissions`).
- **Viewing sheets** is a client-side filter: the server still sends every party member's details (portraits,
  giving items and the party's HP bars need them). With the switch off, the record, inventory, spellbook and
  level-up windows only show the seat's own characters (`PartyControl.CanViewSheet`): opening one with another
  seat's character selected switches to an own character or says it is not allowed, and so does clicking another
  seat's portrait while one is open.
- **GUI** (`PartyControl.py`): a Permissions button beside Done in the Party control window opens a table, one row
  per joined seat and seven On/Off buttons (tooltips name the switch). The host toggles them (left click, or A in
  controller mode with the D-pad moving between buttons); a change shows "..." until the server's event confirms it.
  Other players open it from the same key (`Party_Control`) or the portrait menu and see their own row read-only.
  GUIScript: `GemRB.GetSeatPermissions(seat)`, `GemRB.SetSeatPermissions(seat, bits)` (host only, validated, sent
  as `SetPermissions`).

## 11. Inventory: direct reads of simulation objects

All of these read `core->GetGame()` and its maps and actors. With the presenter they read the **mirror**, so the
code stays; the table says what the mirror must hold for each to be right.

### GUIScript (`plugins/GUIScript/GUIScript.cpp`, 290 functions)

| group | functions | replaced by |
|---|---|---|
| GUI, tables, strings, sprites, sound, config, save listing | `Button_*`, `Control_*`, `View_*`, `Window_*`, `TextArea_*`, `Table_*`, `Symbol_*`, `Load*`, `Get/SetVar`, `GetString`, `GetSprite`, `PlaySound`, `PlayMovie`, `SaveGame_Get*`, `GetSaveGames`, `SetGamma`, `UpdateVolume`, … (~120) | local only, unchanged |
| party, selection, camera | `GetPartySize`, `GameGetFirstSelected*`, `GameIsPCSelected`, `GetSelected*`, `GameSelectPC*`, `GameControl*`, `GetCurrentArea`, `GetGameTime`, `GameGetPartyGold`, `GameGetReputation`, `GameGetFormation`, `GetPlayerPortrait`, `GetPlayerName`, `GetPlayerStates`, `GetModalState` | view (party, actor records, header) + details for names/portraits; selection is local seat state |
| stats, record screen | `GetPlayerStat`, `GetPCStats`, `GetPlayerLevel`, `GetAbilityBonus`, `GetCombatDetails`, `GetDamageReduction`, `GetSpellFailure`, `GetClassLevels5e`, `CheckClassLevel5e`, `HasFeat`, `GetMultiClassPenalty`, `CheckFeatCondition`, `GetEffects`, `CountEffects`, `GetPlayerString/Sound/Script`, `GetPlayerActionRow`, `IsDualWielding`, `GetMaxEncumbrance`, `VerbalConstant` | details kind 1 (CRE + modified stats + PC stats) |
| inventory | `GetSlotItem`, `GetSlots`, `GetSlotType`, `GetInventoryInfo`, `GetEquipmentInfo`, `GetEquippedQuickSlot`, `GetEquippedAmmunition`, `FindItem`, `HasSpecialItem`, `CanUseItemType`, `GetItem` (ITM: local), `IsDraggingItem` | details kind 1; the held item from the seat's details |
| spellbook | `GetKnownSpell(sCount)`, `GetMemorizedSpell(sCount)`, `GetMemorizableSpellsCount`, `CountSpells`, `GetSpelldata(Index)`, `GetSpell` (SPL: local), `CheckSpecialSpell`, `HasSpecialSpell`, `GetSpellCastOn` | details kind 1 |
| containers, stores | `GetContainer`, `GetContainerItem`, `GetStore*`, `FindStoreItem`, `IsValidStoreItem` | details kind 3/4 |
| journal, world, variables | `GetJournalEntry`, `GetJournalSize`, `GetGameVar`, `CheckVar`, `GetAreaInfo`, `WorldMap_GetDestinationArea`, `GetRumour`, `GameIsBeastKnown`, `GetMazeEntry/Header` | details kind 2 (journal, chapter); world map status and the GUI-read globals as kind 2 entries |
| mutators | everything marked *command* in ARCHITECTURE.md (S3) | commands over the link (§10) |
| session | `LoadGame`, `SaveGame`, `EnterGame`, `QuitGame`, `CreatePlayer`, `FillPlayerInfo`, chargen setters | the server owns the game: `SaveGame`/`LoadGame` are session commands (47/48); a new game, characters and the start are `NewGame`, `CreateCharacter`, `RollAbilities`, `StartGame` (49–52, VALHALLA.md "A new game"); chargen's setters work on a local scratch game whose character goes to the server as a description (`SessionSubmitCharacter`), after the portrait and voice set only this machine has (`CharacterAsset`, 54: VALHALLA.md "Portraits and voice sets") |
| remaining direct mutators | see *Windows, item by item* below | commands where a window needs them in a session; the rest are host-only or client-local |

### Windows, item by item (M4 audit)

Each window of the M4 list, with what it reads and what its actions do in a client. "Command" means the
action already goes through `RunPlayerCommand`/`SubmitPlayerCommand` (so a client sends it); "direct" means
it changes engine objects in place, which in a client changes only the mirror until the next view or detail
puts the server's state back. Found with a scan of every `GemRB_*` function for mutating calls without a
command, then the scripts that call them (`GUIScripts/`, `bg2/`, `demo/`).

| window | reads (all mirror data) | actions |
|---|---|---|
| portraits (`PortraitWindow.py`, `GUICommonWindows`) | party, HP, states, portraits (view + details) | selection (`GameSelectPC*`: client-local seat state), reorder (`SwapPCs`: command), `GameSetScreenFlags` (GUI-only flags) |
| action bar, radial menu (`ActionsWindow.py`, CONTROLLER.md) | quick slots, spells, modal state (details kind 1) | quick slots, modal states, item use, casting, attack/talk/move: commands; spontaneous cure/harm (`PrepareSpontaneousCast`: now a command, 39), bard song choice (`ApplyEffect ChangeBardSong`: now `ApplyEffect` 38), tracking (`ApplyEffect Reveal:Tracks`: now `ApplyEffect`), EE loot consolidation (`ConsolidateLoot`: now a command, 40) |
| inventory (`GUIINV.py`, `InventoryCommon.py`) | slots, items, gold (details) | pick up, drop, equip, use, give: commands; identify (`ChangeItemFlag`: now `InventoryItem` 36), identify with a scroll (`HasSpecialItem` use: now `UseItem`), bags (`EnterStore` of a bag: now `Bag` 41, the bag window as the current store) |
| spellbook (`GUIMG.py`, `GUIPR.py`, `Spellbook.py`) | known, memorised, slots (details) | memorise, unmemorise, learn, forget: commands; scribe a scroll (`LearnSpell` command, `RemoveItem`: now `InventoryItem` 36); slot counts (`SetMemorizableSpellsCount`: now `SetStat` with `MemorizableSlotsStat`); sequencers and contingencies (`ApplyEffect`/`DispelEffect`: now `ApplyEffect` 38, answering the server's sequencer offer) |
| record screen (`GUIREC.py`, `GUIRECCommon.py`) | stats, class levels, effects (details) | sound set and AI script (`SetPlayerSound`/`SetPlayerScript`: now `PlayerSetting` 37); dual-class (`DualClass.py`: `SetPlayerStat` commands within the peer bounds, `SetMemorizableSpellsCount` now a command, class abilities removed by `ApplyEffect` `RemoveBySource`) |
| level-up, 5e picker (`LevelUp.py`, `PerClassLevelUp.py`, `LU*.py`) | stats, class levels, XP, slots (details) | stats (`SetPlayerStat` batches), class level (`TakeClassLevel5e`: command), spells (`LearnSpell`: command), slot counts (now commands); proficiencies (`ApplyEffect`/`DispelEffect Proficiency`), HLAs (`ApplyEffect HLA`, `ApplySpell`), kit and class abilities (`GUICommon.AddClassAbilities`): now `ApplyEffect` 38 / `ApplySpell` with the entitlement checks |
| journal (`GUIJRNL.py`) | entries (details kind 2) | the player's own notes (`SetJournalEntry` with text: now `JournalEntry` 42, a server-side string every seat sees) |
| map, world map (`GUIMA.py`, `GUIWMAP.py`) | fog, notes, travel (view + details) | map notes (`MapNote`), travel (`Travel`): commands; `UpdateWorldMap`/`AddNewArea` (bg1/bg2 `Game.py`, chapter scripts): host-only |
| store (`GUISTORE.py`) | stock, prices (details kind 4) | selections: commands; buy, sell, identify, steal (`StoreTrade`), drinks and rooms (`StoreService`): `StoreItem` modes 5–7, priced and paid on the server; cures (`ApplySpell` of a store's cure: `StoreItem` mode 3) and donations (`IncreaseReputation`: mode 4), paid on the server; bags (`LoadRighthandStore`/`CloseRighthandStore`: now `Bag` 41, the seat's right-hand store) |
| container (`Container.py`) | contents (details kind 3) | take, put: commands; leave (`LeaveContainer`: now a command) |
| dialogue (`GUIWORLD.py`) | events 5–7 | choices and buttons (`DialogChoose`); skipping a cutscene (`EndCutSceneMode`: now `EndCutScene` 44, host only in a session) |
| party reform (`PartyReform.py`) | party | `LeaveParty`: now `LeaveParty` 43, host only in a session |
| 5e turn-based strip (`TurnBased5e.py`) | the fight (details kind 2) | End Turn (`EndTurn5e` 63); the mode itself is the host's option at the new game (`NewGame`'s options) for the whole run, and `SwitchTurnBased5e` 64 is retired: refused from every seat |

Client-local by design (GUI state, never simulation): selection, `GameControlSetTargetMode`, `GameSetScreenFlags`/
`GameControlSetScreenFlags`, the radial menu, `SetVar`/`GetVar` of GUI variables, timers of GUI windows
(`SetTimedEvent`), options and config, sounds, the console's own window. Session operations (`LoadGame`,
`SaveGame`, `CreatePlayer`, chargen setters, `SetMasterScript`, `GameSetExpansion`, `CreateItem` in chargen,
`ChargeSpells` at chargen end) do not change the session's game in a client: saving and loading are session
commands, and the session's start screen (`ValhallaStart.py`) runs bg2's chargen in a local scratch game, whose
end (`CharGenEnd.py`) sends the character's description (`CreateCharacter`) instead of finishing it; the server
checks it and makes the character from its own dice (VALHALLA.md, "A new game"). Chargen's *Import* reads a `.chr`
of the game's characters folder into that scratch game as a new character's identity (`SessionImportCharacter`);
the description names the file and the server checks it against its own copy. The scratch character is made at level 1
with no experience (GUICG2 in a session), as the server makes it; the campaign's experience comes with the start and
the levels with the in-game Level Up, one level per press (`LevelUp.OneLevelAtATime`, the server's `LevelUp`).

The start screen (`ValhallaStart.py`) always names the next step: its status line says what to press and what the
others wait for, the step's button is the first one (Shadows of Amn for a new game; Create your character; Start the
game, with Create another character beside it), slots without a choice are hidden, the server's refusals show as
such, and Start the game shows "Starting the game..." until the server's game arrives or is refused. In the game,
the message window tells each character's player that it can level up, again every half minute until it has (`ValhallaStart.LevelUpHint`).

The M4 left-overs (effects and spells from the GUI, `PrepareSpontaneousCast`, `ConsolidateLoot`, bags, the
journal's own notes, `LeaveParty`, `EndCutSceneMode`, and the store's gold) are commands now (§10). What
remains direct or partial: the death window's `EndCutSceneMode` is host
only; open bags are not saved (they close on load, which is correct: §10); the level-up arithmetic is recomputed on the
server (`LevelUp`, below) except for the dual-class window and the 5e per-class level-up, which stay bounded (§10). `LearnSpell` from a peer is limited to what the GUI teaches (§10).

Rumours (`GemRB.GetRumour` after a drink or a temple donation, `Interface::GetRumour`) are presentation: only
the picked state's strref is shown, its actions never run and nothing of it is game state, so the chance roll,
the state pick (`Dialog::FindRandomState`, used for nothing else) and the `RandomNumValue` the states'
`RandomNum` conditions read come from the cosmetic RNG, and `RandomNumValue` is put back afterwards: the
simulation's RNG and the state hash are untouched (before, the GUI drew from the simulation's RNG, so a
single-player replay of the commands diverged after a drink). Each client picks its own rumour.

The server-side level-up (VALHALLA.md "Level-ups"): `LevelUp.py` in a session (`ComputedBySession`) shows the
server's numbers (`GemRB.SessionLevelUpInfo`: levels, saves, THAC0, lore, proficiency and skill points, HLA count)
and sends only the choices (`GemRB.SessionLevelUp`: proficiency stars and skill points spent) as the `LevelUp`
command opening the level-up batch, the HLA and spell picks after it. The server rolls the HP with the
simulation's RNG, so the HP in networked play differ from a single-player game of the same commands (the "Maximum
HP" option aside); the HP gain is not previewed in the window. Still on the old path (bounded stats): the dual-class
window (`DualClass.py`, one batch now) and the 5e per-class level-up (`PerClassLevelUp.py`).
`client/session-levelup-check.py` compares single player `LevelUp.py` with the server's `LevelUp` on the real data.

### GameControl and other C++ GUI code

| reader | what it reads | source in a client |
|---|---|---|
| `GameControl::DrawSelf` → `Map::DrawMap` | map tiles, actors (pos, stance, anims), area animations, VVCs, projectiles, piles, fog bitmaps, overhead text, weather | mirror (view records, fog section, events); area geometry locally |
| `GameControl` hover/targeting (`GetHoverActor`, cursors, `ValidTarget`, highlight) | actor positions, EA, state, door/container/info point shapes, trap flags | view records; geometry locally |
| `GameControl` click paths | build commands (S3) | unchanged; sent over the link |
| `DialogHandler` (dialogue) | runs the DLG in the simulation | not on the client: events 5–7 drive a client dialogue view |
| `PortraitIcons`/portrait window | effects' portrait icons, state flags | details (effects) + view state |
| `Interface::DraggedItem` | the seat's held item | details (held item) |
| `MapControl`, `WorldMapControl` | map notes, explored bits, world map | view fog + details kind 2 |
| `TextArea` (message window) | text events | events 3 |

### Python scripts (`gemrb/GUIScripts`)

The scripts never touch engine objects: every read goes through a `GemRB.*` function above, so their
classification is the table above. Hot paths to watch: `GUICommonWindows.UpdatePortraitWindow` (per update of every
portrait), `ActionsWindow.UpdateActionsWindow` (per selection change) and `CommandsApplied` (per applied command).

## 12. Efficiency

Measured before and after in Status. Targets, all equivalent in behaviour:
- **Client frame**: decode views once per tick (not per frame), interpolate per frame (a few multiplies per
  visible actor); no per-frame allocation in the presenter (records update existing objects); off-screen actors are
  not animated beyond their bookkeeping; area loads happen once per area.
- **Renderer**: profile `Map::DrawMap` and the software blitters; candidates are palette conversions cached per
  sprite, the common blit (no flags, opaque) as a straight copy, skipping fully fogged tiles, and `-O2`/`-O3`,
  `wasm-opt -O3` and `-msimd128` for the wasm client.
- **Server**: view v2 encoding with reserved buffers; one CRE export per tick for details.
- **Wire**: XOR deltas (native `ViewDelta`, Valhalla's LZ4) on stable fixed-size records.

## Status

- **M1** (this document): done.
- **M2, server side** (done): `ViewVersion2` built by `Server::BuildViewV2()` (`gemrb/sim/ValhallaView2.cpp`),
  decoded by `DecodeView()` next to version 1 (`ValhallaViewVersion=1` keeps the old format); the detail channel
  (`Detail` events, `DetailAssembler`, `DecodeActorDetail`, `DecodeGameDetail`); `EncodeViewDelta`/
  `ApplyViewDelta`. Tests (`Test_ValhallaViewV2.cpp`): every actor field and the fog against the game over 60 ticks
  of combat, version 1 still built, deltas against key/1/2/5/32 views back rebuild all 150 views exactly, details
  complete on the first tick, none while idle, one (version 2) on the tick of a `SetStat`, and the CHR imports into
  an `Actor` with the same sheet; 30 000 fuzzed views, deltas and detail chunks decode safely. The existing server
  tests (golden hashes through seat commands, two instances giving identical bytes for views *and* events,
  which now include details) pass unchanged with version 2 and details on.
  Measured (demo, combat scenario, 2 seats): views 793 bytes on average (camera area with fog), deltas against
  the previous view 75 bytes (~1.1 KB/s per seat at 15 Hz); first details ≈ 5 KB per protagonist. Server time:
  the whole smoke run (engine start + 450 ticks) takes 185 ± 8 ms with v1 and no details, with v2, and with v2
  and details alike (within noise: the detail export is one CHR per tick at most and only on a turn).
- **M3, native client prototype** (`gemrb/client/`):
  - `gemrb_client_link` (engine-free apart from the view decoders): `ClientProtocol` (the §3 messages, exact and
    bounds-checked), `ClientWorld` (§6), `LinkServer`/`LinkClient` (views as deltas against the view each client
    acknowledged, a key view when it has none; command lists to `Server::Submit()`; malformed input ends the
    connection with a `Bye`).
  - `ClientPresenter` and `ClientPlay` (the engine's `PresentationClient`, `core/PresentationClient.h`): the
    Interface calls `Frame()` every frame and, with a client set, never runs `Game::SimulationTick()` (it still
    follows the party with the camera). The game the GUI entered becomes the mirror: its own party and the ARE's
    actors are dropped, actors are made from view records with the server's global IDs (`Scriptable::
    AssignGlobalID`; local IDs from `0x40000000`, `Scriptable::ReserveLocalIDs`), party members join in slot
    order and the seat's own are selected; doors toggle tiles only (their sounds are events), fog bitmaps,
    pause and game time come from the view. Positions are interpolated every frame (§7). The GUI's queued
    commands (`CommandQueue::networked`, so GUI-synchronous verbs are queued too) are sent every frame, then the
    view is acknowledged, so a lockstep server has a view's commands before its next tick.
  - `gemrb-server` (real time at 15 Hz, or `--lockstep`; `--record`, `--replay`, `--hashes`) and `gemrb-client`
    (`--connect host:port [--seat N] [--check] [--script combat] [--ticks N]` plus the usual GemRB options).
  - Not yet mirrored (M4 and later): details imported into party members (inventory, spellbook, portraits from
    the CHR), containers and piles, projectiles and visual effects, area animation flags, party members in other
    areas than the camera's, events to sound and text (they reach `ClientWorld::TakeEvents()`).
  - Tests: `Test_ClientLink.cpp` (over loopback, two seats, 120 ticks: both client worlds hold the server's view
    bytes every tick; the commands sent over the link give the same state hashes as the direct feed; deltas carry
    all but the first two views per client; details arrive and decode; lost views recover; malformed messages
    and seats are refused; 20 000 fuzzed messages decode safely and re-encode exactly). ctest
    `gemrb-client-server` (`client/client-server-check.sh`): a lockstep `gemrb-server` and a headless
    `gemrb-client` (no video, the demo's own GUI scripts start a new game) in separate processes; the client
    unpauses, attacks, walks, attacks again, pauses and unpauses through `GameControl::TryToAttack`,
    `CreateMovement` and `Interface::RequestPause` and compares its mirror with every view (actors, positions,
    stances and their clocks, orientation, hit points, state, animation, party, pause); the server records the
    lists it received, a second server fed them directly gives identical state hashes for all 120 ticks.
  - Drawing: the mirror's actors are queued for drawing by `Map::QueueForPresentation()` (the tick's
    `GenerateQueues()` would activate, schedule and delete dead actors), sorted again after interpolation.
    Checked with SDL under Xvfb: the demo area with the party and the rabbit, the actors walking smoothly.
- **M4, the UI on the client world** (done; the window audit's left-overs are listed in §11). Single player keeps its direct path: without a
  `PresentationClient` nothing changes (two Games per process are not safe: `core`, `gamedata` and the global ID
  counter are process-wide), and the client is a separate process. In the client the GUI windows keep their code
  and read the mirror, which is client-side data filled from views and details:
  - portraits, hit points, selection: the mirror party (made from the details' CHR, hit points and state from
    every view; selection is local, the seat's own members selected at the start);
  - action bar and radial menu, inventory, spellbook, record screen, level-up: the party member's mirror actor,
    a complete actor imported from its CHR with the server's modified stats; a command that touches a party member
    makes the server send its detail again (only when its bytes changed), so the window refreshes from the new
    sheet; until then, the GUI-synchronous verbs show `PredictCommand()`'s answer, as in a lockstep session;
  - reputation, formation, journal: the game's detail;
  - message window, overhead text, sounds and speech: events (`ClientPresenter::PresentEvents`; resource names
    must be plain 1–8 character names, so a server cannot point the client at a path);
  - every action: the GUI's own code queues commands (`CommandQueue::networked`), which the client sends.
  - dialogue (§8): the server sends the state with its options already evaluated, the choice strrefs and the
    continue/end button; the client's message window and continue/end window show them and send `DialogChoose`;
    the server opens a started dialogue itself (`Server::OpenDialogue`, a `ServerSeat` command);
  - containers and stores (§5, kinds 3 and 4): the contents to the seat that opened the container, the store's
    STO with availability and the prepared trade to the trading seat; `Interface::PresentContainer`/
    `PresentStore` set them on the client without the game's rules (the presented store is never saved to the
    cache); taking, putting, buying and selling were already commands, leaving the windows now are too;
  - projectiles (with their phase), visual effects and area animation flags on the mirror (§6);
  - party members in other areas: every area of the view is loaded and mirrored, actors live on their record's
    map (`ClientPresenter::Check` verifies every area).
  Tests: `ClientLinkTest.DialogueReachesTheClientAndItsChoicesMatchTheDirectFeed` (the riddler: eight states,
  six answers chosen by strref from what the client world shows, a continue and an end button, `Riddles` = 2,
  and the same lists fed directly give the same hashes every tick), `ContainerContentsReachTheOpenerAnd…`
  (Container001: the opener's seat gets the items, the other seat nothing; taking the item and leaving are
  commands; same hashes), `StoreStockReachesTheTraderAnd…` (a cached STO opened by `SetCurrentStore`: the
  imported copy matches the server's store item for item, a selection comes back as a new detail; same hashes),
  `FuzzedDialoguesContainersAndStoresDecodeSafely` (9 000 mutated dialogue states, container and store details,
  then 3 000 mutated STOs through the importer). ctest `gemrb-client-dialogue`: a separate `gemrb-client`
  process talks to the riddler through `GameControl::TryToTalk`, answers three times through the message
  window's options and the GUI's continue/end button, sees the dialogue close; the recorded lists replayed
  directly give identical hashes. ctest `gemrb-client-split-party` (`gemrb-server --split`: the second party
  member starts in ar0110): every view carries both areas and the mirror holds each actor on its own map.
  Found and fixed on the way: the STO importer trusted its counts (a hostile store allocated gigabytes; it now
  refuses counts larger than the file), `GameControl::SetCutSceneMode` and `Interface::SetCutSceneMode`
  needed windows (a headless server crashed starting any dialogue), `Interface::GetWorldMap` and
  `MoveBetweenAreasCore` needed a world map (a headless server crashed moving a party member between areas),
  and the dialogue serial and `DialogChoose` variable leaked from one server to the next in a process.
  Limits: one container and one store open per server (the engine's `CurrentContainer`/`CurrentStore`); the
  store goes to the seat of the dialogue's initiator, else seat 0; bags (right-hand stores) and piles' full
  contents at a party member's feet are not mirrored (the view lists a pile's first three items); projectile
  explosions, lines and walls are not drawn; mirror NPCs show no portrait in dialogue; the spatial/voice preset
  per sound is not chosen (events do not carry the channel).
  Window audit (§11, *Windows, item by item*): every window reads the mirror; the actions a window needs that
  were still direct now go through commands (identify, remove a scribed scroll, spell slot counts, sound set
  and class script, store cures and donations, identify scrolls). `Test_Commands` covers each with the
  peer's malicious cases (slot counts over 255 or with extra bits, a cure without a store, free charges, a flag
  on an empty slot, another script slot, a sound set named `../../etc`) and a scenario tick that applies them
  through the networked path with matching predictions. Left direct (§11): GUI effects (proficiencies, HLAs,
  bard song, tracking, sequencers), spontaneous casting, loot consolidation, bags, the journal's own notes,
  and the host-only `LeaveParty`/`EndCutSceneMode`.
  The CHR import is hardened against hostile sheets (counts fitted to the file, invalid spell pages skipped, at
  least the game's inventory slots), found by fuzzing the import (`FuzzedPartySheetsImportSafely`).
- **M5, the WebAssembly client** (playable demo GUI on Valhalla; what is left is listed at the end).
  - `client.wasm` (`gemrb-valhalla-client`, `client/ValhallaClientExports.cpp`): GemRB with its GUI scripts as a
    reactor exporting `valhalla_init`, `valhalla_update`, `valhalla_render`. `valhalla_init` starts the engine
    from the ROM (`client/gemrb.cfg`, the game under `/server/game`, CPython's home at `/python`), with the `fb`
    video driver on a framebuffer in declared scratch memory sized for the display; `valhalla_update` (tick_hz
    15) takes the tick's events, a new view when `view_tick` changed (a view longer than the buffer is never
    applied), the seat's input, sends the GUI's queued commands as one list of at most `command_max` bytes and
    streams the tick's audio; `valhalla_render` runs one `Interface::RunFrame()` at the presentation clock and
    presents it. No Asyncify, no `main`.
  - Per-frame loop: `Interface::RunFrame()` (native `Main()` loops around it), frame-driven movies
    (`MoviePlayer`), loading screens and modal waits drawn through the same frame.
  - Drivers: `plugins/FBVideo` (§2), `core/Input/HostInput` (pointer, keys, pad → controller mode, touch),
    `plugins/MixerAudio` with `core/Audio/MixerOutput.h` (GemRB's mixer, streamed per tick). FBVideo and
    MixerAudio are also built natively (`VideoDriver = fb`, `AudioDriver = mixer`), tested by
    `Test_HostInput` and the `FBBlitter` tests (vector blits equal to scalar).
  - Libraries for wasm (`platforms/wasm/build-client-libs.sh`, pinned and sha256-checked in `fetch-tools.sh`):
    libpng 1.6.44, FreeType 2.13.3, libogg 1.3.5, libvorbis 1.3.7, built with `-mllvm -wasm-enable-sjlj`
    (their `setjmp` error paths over wasm exceptions) and `-msimd128`; CPython 3.13.18
    (`build-cpython.sh`, upstream's wasm32-wasip1 configuration: no threads, no dynamic loading, the C modules
    built in) as `libpython3.13.a`.
  - ROM: `platforms/wasm/valhalla/` holds the session manifest (`manifest.toml`: abi "0.1", tick_hz 15,
    real_time false, `command_max` 1024, `view_max` 65536, 256 MiB, adaptive display, two audio tracks), the
    configs and `pack-rom.sh`, which assembles a ROM folder from the demo (modules, `server/game`,
    `server/gemrb`, the GUI scripts, the stdlib subset) and binds it with the `valhalla` CLI when given one
    (built from the read-only clone into a separate target dir). `valhalla check` passes server replay and
    rollback with the demo ROM; `valhalla run --screenshot` shows the area, the party and the GUI, and a tap on
    the map button opens the area map.
  - Shared with the native build: `ValhallaClient` (engine, `ClientWorld`, `ClientPresenter`) and
    `gemrb-valhalla-client-smoke`, which plays a recorded session (`gemrb-server --dump-views`) headlessly and
    checks the mirror against every view; ctest `gemrb-client-server` runs it natively; under wasmtime it
    mirrors all 450 views of the combat run exactly as natively.
  - A walk command from a tap was sent and accepted by the server, but the party never moved in the demo run:
    the demo's first script (`IncrementChapter`) paused the game for its chapter screen, which only a GUI
    closes, and a headless server has none. The server now tells its clients (event 8, §8a), whose GUI shows
    the screen and unpauses on closing it; ctest `gemrb-client-walk` and
    `ClientLinkTest.AWalkFromAClientSeatMovesThePartyMemberTheClientSees` cover it; under `valhalla run` the
    demo now shows its chapter screen, Done resumes the game and a tap walks the party there.
  - Left: the display size is chosen at init (no resize at run time); controller mode through the host's pad is
    tested natively but not yet under the CLI; CPython's built-in module table is not trimmed (only the stdlib
    files are); a full BG2:EE ROM needs Valhalla's limits raised (VALHALLA.md).

### Measurements (M3–M5)

Demo game, combat scenario with the client's commands, x86-64 (4 shared cores, so ±10%):

| | native | wasm (wasmtime 51) | wasm after `wasm-opt -O3` |
|---|---|---|---|
| view update (decode, mirror, details, events), median / mean | 0.002 / 0.116 ms | 0.003 / 0.10 ms | 0.003 / 0.083 ms |
| render without pixels (interpolation, `Map::DrawMap` through NullVideo), median / mean | 0.025 / 0.027 ms | 0.037 / 0.050 ms | 0.030 / 0.040 ms |
| 60 Hz frame (render + a view update every 4th), mean / p95 | 0.056 / 0.040 ms | 0.074 / 0.157 ms | 0.061 / 0.137 ms |
| module size | | 9.5 MB (3.9 MB stripped) | 3.2 MB |

The means include the first view (area load) and the two party sheet imports (a few ms each, once). The native
SDL client with the GUI (1024×768, SDL's offscreen driver on Mesa llvmpipe, uncapped) takes 13.0 ms per frame
(median 13.0, p95 16.7); a callgrind profile puts most of it in the software OpenGL rasteriser, the rest in the
GUI (text layout of the message window, the cursor) and blits, not in the client: the client's own work per frame
is the 0.03–0.06 ms above. Bandwidth (lockstep run, 120 ticks, one seat): 9.5 KB of views for 103 KB raw
(78 bytes per view, 1.2 KB/s at 15 Hz) plus 9.1 KB of events, details included; real time over 200 ticks:
24.9 KB of views (10 key views while the client sat in the start screens and did not acknowledge) and 24.4 KB
of events.

Efficiency taken: views are deltas against the acknowledged view (M2); the mirror never ticks (no scripts,
pathfinding or effects on the client); drawing order is the presentation queue, sorted once per frame
(`Map::QueueForPresentation`); `wasm-opt -O3` (18% less frame time in wasm, a third of the size). 

**With pixels (M5).** `client.wasm` with the GUI, the demo's start area, an 800×600 screen presented on a
1280×720 display, `valhalla check` (wasmtime under the runtime, `wasm-opt -O3`). `check` renders only after its
updates, so its mean includes the game's start (about 156 ms in the first render); the steady frame was measured
with `ValhallaBenchRenders = N` (each render runs `RunFrame()` N times) as (mean at 11 − mean at 1) / 10.
Natively the same frame is timed by a harness running `RunFrame()` with `VideoDriver = fb`.

| render, steady frame | native (`fb`) | wasm |
|---|---|---|
| first working driver (correctness fixes only) | 2.1 ms | 4.02 ms |
| after the optimisations below | 0.75 ms | 1.46 ms |
| for comparison: native SDL2 driver on llvmpipe | ≈ 10 ms (800×600), 13 ms (1024×768) | |

Screenshots of frame 90 before and after the optimisations are identical pixel for pixel. Other numbers:
`valhalla_update` ≈ 22 µs, the server tick ≈ 99 µs (`valhalla check`); session start ≈ 4.5 s on this machine,
of which about 2.9 s is wasmtime compiling `client.wasm`; the client's linear memory is 64 MiB once the game has
started (the server's 25 MiB); `client.wasm` is 10.7 MB after `wasm-opt -O3` (38.9 MB with debug sections),
`server.wasm` 4.1 MB, the demo ROM (`demo.hall`) 17.8 MB, of which the stdlib subset is 3.4 MB.

Efficiency taken in M5, all keeping the pixels the same:
- `fb` writes RGBA8, `fb_present`'s format, so presenting is one call on the screen buffer, no conversion;
- per-palette RGBA colour tables cached per flag combination; an opaque table takes a 4×-unrolled copy;
  half-transparent paletted blits (the fog of war) have their own loop;
- RGBA sprites converted once, lazily, and the copy dropped when the sprite is unlocked;
- blending 4 pixels at a time with vector extensions (`simd128` in wasm, SSE2 natively), equal to the scalar
  code bit for bit (tested);
- buffers cleared only where they were drawn, the screen composed only from dirty regions;
- the TrueType font converts single-byte TLK characters to Unicode once per font (a 256-entry table) instead of
  with iconv per glyph (a hot spot of the message window in the callgrind profile);
- `-O3` and `wasm-opt -O3` for the module and the libraries. LTO for the wasm module was not tried
  yet.
Not taken yet (the next wins, in order): caching the area's tiles composed with their lighting, skipping fully
fogged tiles, and caching the message window's text layout across frames.

**BG2:EE (real data).** The steady frame is ≈ 3.1 ms in wasm under `valhalla check` and 2–6 ms natively from
1366×768 to 1920×1080 (fork/VALHALLA.md, "On the real game"); the 50 ms that `valhalla check` reports is the
game's start in its first render, and `valhalla run --hashes` hashes each client's memory every frame. A
callgrind profile of the steady frame at 1920×1080 (two runs, 240 and 480 renders, subtracted) puts ≈ 22.5 M
instructions in a frame, mostly in full-screen passes: composing the game buffer into the screen
(`ComposeOpaque`), the fog's rectangles (`FillShaded`), the tile and sprite blits, the GUI windows'
composition (`ComposeBlended`). Tile caching would not remove those passes; drawing the game window straight
into the screen and skipping tiles under opaque fog would, and are the next wins if a slower device needs them.
Valhalla's optional GPU path (`webgpu-optional`) would move the composition and scaling to the GPU; it is not
needed at these frame times.

**gfx2d** (drawing through the host's 2D service, §2). Measured on this machine, with no real GPU (the GPU
numbers are Mesa's lavapipe, a CPU Vulkan driver):
- *Natively* (the client host, BG2:EE-5e real data, 1366×768, `--fixed-clock`, start screen, character creation,
  an area with fog and a modal, the inventory): the module's own work per frame falls from 5.8 ms mean (5.3
  median) composing the frame to 0.77 ms (0.72) recording and translating the batches, with 435 textures
  (33 MiB) and 495 palettes cached at the end. The host's drawing is not counted (the reference renderer is a
  slow checker, not a real host).
- *Static screens in wasm* (the demo's start screen, `valhalla run`, 900 frames): 1063 µs a frame with
  `fb_present` on the CPU renderer, 1100 µs on lavapipe; 3.4 µs through gfx2d on the CPU renderer (the
  unchanged frame is not drawn again) and 920 µs on lavapipe (the host's own present).
- *In a game in wasm* (EET-5e with a save: an area with actors, fog and a dialogue window, 1366×768, 600 frames):
  `fb_present` 8.6 ms a frame on either renderer; gfx2d 32 ms on Valhalla's CPU renderer and 37 ms on lavapipe.
  Valhalla's CPU renderer blended each quad per pixel in floating point outside its plain alpha/none path, and
  the game frame is hundreds of quads, so on a CPU the module's integer blitters won by 4×. Hence `auto`: gfx2d
  only where the host reports a GPU (`feature_available(2)`). A real GPU was not available to measure; the
  module's side (under 1 ms) is what gfx2d leaves on the device's CPU there.
- *Again with Valhalla `9364cb4`* (its integer paths for alpha, additive and multiplied nearest quads, request 45;
  `gfx2d_gpu` answering 0 on CPU adapters, 46; wall masks, 44), the same scene converted from the EET-5e install,
  `valhalla run --timing`, render mean of 600 frames (two runs on the CPU renderer): `fb_present` 7.8 ms
  (7.77, 7.78) and gfx2d 21.4 ms (21.4, 22.0) with `--no-gpu`; on lavapipe `fb_present` 8.2 ms and gfx2d
  (`ValhallaGfx2d = 1`) 37.5 ms. gfx2d on the CPU renderer is now 2.8× the framebuffer path, not 4×, but still
  slower, so `auto` stays: gfx2d only where the host reports a real GPU. On lavapipe `auto` now keeps the
  framebuffer by itself (the host reports no GPU there). The screenshots after 600 frames are identical
  between `fb_present` and gfx2d on the CPU renderer (every pixel), and within 2 of 255 on lavapipe (14 123
  pixels, none beyond), masked actors included. Natively (the client host, BG2:EE-5e's area above): the module's
  own work per frame is 5.2 ms composing the frame against 2.9 ms recording the batches with wall masks (3.1 ms
  when the walls are shaded here); 9 sprites a frame are masked there. The actors' palettes change version every
  frame in that scene, so each masked actor makes a palette (1 KiB) each frame, in the bounded palette cache;
  before, each was shaded and uploaded as an image.
