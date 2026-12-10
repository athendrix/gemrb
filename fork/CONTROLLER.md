# Controller mode

Goal 3 of [ARCHITECTURE.md](ARCHITECTURE.md): Baldur's Gate (real time with pause, mouse driven) fully playable with a
pad, with one seat per pad for split-screen later.

## What upstream GemRB already had (master `56871aa`)

Enabled by default (`GamepadSupport=1`), SDL2 GameController API, **one** pad (the first found, or the first plugged in):

- `plugins/SDLVideo/GamepadControl.*` + `SDLVideoDriver::ProcessAxisMotion()`: the left stick moves the mouse pointer
  (`pow(|axis|, GamepadPointerAccel/100)` × speed, per-axis dead zone, no snapping); the right stick sends arrow-key
  down/up events, i.e. digital map scrolling at "Keyboard Scroll Speed".
- Buttons become `Event::ControllerButton*` events, hit-tested at the pointer (`Window::DispatchEvent`) and turned into
  mouse/key input by `View::OnControllerButtonDown/Up`: A = left click, B = right click, L3 = middle click,
  D-pad = arrow keys, Start = pause, Guide = soft keyboard, R3 = Alt (highlight). `GameControl` adds Y = inventory,
  X = map, Back = reset action mode.
- While text input is active the D-pad and bumpers drive `DPadSoftKeyboard` (letter picker).
- GUI windows: no focus model beyond arrow keys to the focused view; the pointer has to be steered onto each button.
- Missing: party selection, target cycling, quick access to spells/abilities/items, analog camera, configurable
  bindings, several pads.

## Design

```
SDL2 driver ──raw pad events (device id)──► ControllerMode ──► SeatMap: device → seat
 (SDL20Video)    + per-frame Update()            │               (seat 0 = local player)
                                                 ├─ ControllerBindings: button (+modifier) → action
                                                 ├─ VirtualCursor per seat (stick, accel, snap)
                                                 └─ actions: mouse/key Events into EventMgr (GUI works unchanged)
                                                             or engine calls (selection, pause, camera, keymap)
```

All of it lives in `gemrb/core/Input/` (new files). `ControllerBindings`, `SeatMap` and `PadNavigation` are pure logic;
`ControllerMode` is the engine glue. It is presentation-side input: it produces clicks and GUI calls, so when the
simulation moves to commands (stage S3) it will produce commands through the same paths as the mouse.

**Seats.** Every input device (SDL joystick instance id) is attached to a seat by `SeatMap`. With one seat (today) all
pads share it. With N seats each new pad takes the lowest free seat, a reconnecting pad gets its old seat back (by
GUID), and `Assign()` supports a "press A to join" screen. Per-device state (held buttons, the binding each button was
pressed with, axes) and per-seat state (cursor, modifier, camera) are kept separately; only seat 0 drives the engine
until GemRB has per-seat views/selections (split-screen, Valhalla seats).

**Bindings** come from `unhardcoded/shared/ctlbind.2da` (a game or mod can override it), falling back to identical
built-in defaults. Each button has an `ACTION` and a `MODIFIED` action used while a `modifier` button is held (`*` =
same as ACTION). Button names are SDL's (`a`, `dpup`, `leftshoulder`, `lefttrigger`, ...; aliases such as `cross`, `r1`,
`l2` are accepted). Triggers count as pressed above ~37 % travel (with hysteresis).

Actions: `click`, `click_add` (shift-click), `cancel` (right click), `escape`, `pause`, `party_next`, `party_prev`,
`select_all`, `center_camera`, `nav_up/down/left/right`, `highlight`, `modifier`, `text_input`, `none`, and
`keymap:<row of keymap.2da>` which runs that GUI function (the game's `keymap.ini` wins if it maps the name), so every
action-bar function, quick slot, window toggle and quick save is bindable.

### Default layout (Xbox labels / PlayStation)

| Button | Action | With LT/L2 held |
|---|---|---|
| A / Cross | click (hold + stick = drag, selection rectangle) | shift-click (add to selection) |
| B / Circle | cancel (right click) | Escape (close window / game menu) |
| X / Square | Cast Spell (action bar) | Use Item |
| Y / Triangle | Inventory | Character record |
| Back / Share | Map | Journal |
| Start / Options | Pause | Options |
| Guide | soft keyboard | |
| LB / L1, RB / R1 | previous / next party member (alone; view follows) | Special Abilities / Group Attack |
| L3 | select all | |
| R3 | centre view on selection | |
| D-pad | jump cursor to the next object (world) or control (GUI window) in that direction | quick spell 1 / quick item 1 / quick weapon 1 / 2 |
| LT / L2 | modifier (hold) | |
| RT / R2 | highlight interactive objects (hold, like Alt) | |
| Left stick | virtual cursor | |
| Right stick | camera (analog) | |

**Cursor.** Radial dead zone (`GamepadLDeadZone`), quadratic response curve, up to 2× acceleration after 0.6 s at full
deflection, `ControllerCursorSpeed` px/s. Within ~36 px (or an object's own size) of an interactive object (visible
actors, visible doors, enabled containers and non-empty ground piles, travel and info regions; in a GUI window its
buttons, sliders, edits, text areas, maps) the cursor slows to 40 % and, when the stick is released, settles onto the
object's centre (exponential pull, 400 ms).

**D-pad navigation** picks the nearest candidate ahead in that direction, penalising perpendicular offset 2:1. In the
world it wraps around, so the D-pad doubles as target cycling over everything on screen; in GUI windows it stops at the
edge and sends the arrow key instead (lists, text areas, scrolling).

**Camera.** The right stick scrolls the viewport at `ControllerCameraSpeed` px/s (linear past the dead zone, sub-pixel
remainder kept). Cycling party members centres the view on them (`ControllerFollowSelection`).

## Configuration

```
ControllerMode=1              # off by default; replaces the legacy gamepad handling (GamepadSupport must stay 1)
ControllerCursorSpeed=900
ControllerCameraSpeed=1200
ControllerSnap=1
ControllerFollowSelection=1
GamepadLDeadZone=5000         # still used, as fractions of 32767
GamepadRDeadZone=5000
```

Rebinding: copy `gemrb/unhardcoded/shared/ctlbind.2da` into the game's override directory and edit it.

## Status and next steps

Done: seat/device layer, configurable two-layer bindings, virtual cursor with snapping, party cycling, select all,
pause, analog camera, D-pad world/GUI navigation, keymap actions, hot-plugging several pads (unit tests and headless
demo-game tests; the demo starts under Xvfb with controller mode on). Not yet verified with a physical pad.

Next:
1. **Radial quick menu** (X held): a Python window under `GUIScripts/` (shared by the BG games) laid out around the
   cursor with attack / spells / abilities / items / quick slots, selected with the right stick, built from the
   existing `ActionsWindow` functions; the `keymap:` bindings are the stopgap.
2. **Button prompts** in tooltips and on the action bar (needs glyph art and a per-layout table: Xbox/PlayStation from
   `SDL_GameControllerGetType`).
3. **Dialogue and text areas:** D-pad to step through dialogue options in `TextArea` instead of arrow-key scrolling.
4. **Target cycling filters:** hostiles first while in attack/spell target mode (`GameControl::GetTargetMode()`).
5. **Seats > 1:** per-seat cursor rendering and a "press A to join" screen, then per-seat selection and viewport
   once the simulation/presentation split (stage S5) allows several views.
