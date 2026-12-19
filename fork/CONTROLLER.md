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
`select_all`, `center_camera`, `nav_up/down/left/right`, `highlight`, `modifier`, `text_input`, `radial_menu`, `none`,
and `keymap:<row of keymap.2da>` which runs that GUI function (the game's `keymap.ini` wins if it maps the name), so every
action-bar function, quick slot, window toggle and quick save is bindable.

### Default layout (Xbox labels / PlayStation)

| Button | Action | With LT/L2 held |
|---|---|---|
| A / Cross | click (hold + stick = drag, selection rectangle) | shift-click (add to selection) |
| B / Circle | cancel (right click) | Escape (close window / game menu) |
| X / Square | radial quick menu (hold; see below) | Cast Spell (action bar row) |
| Y / Triangle | Inventory | Character record |
| Back / Share | Map | Journal |
| Start / Options | Pause | Options |
| Guide | soft keyboard | |
| LB / L1, RB / R1 | previous / next party member (alone; view follows) | Special Abilities / Group Attack |
| L3 | select all | |
| R3 | centre view on selection | End Turn (5e turn-based mode, `keymap:End_Turn`) |
| D-pad | jump cursor to the next object (world) or control (GUI window) in that direction | quick spell 1 / quick item 1 / quick weapon 1 / 2 |
| LT / L2 | modifier (hold) | |
| RT / R2 | highlight interactive objects (hold, like Alt) | |
| Left stick | virtual cursor | |
| Right stick | camera (analog) | |

**Turn-based mode** (5e, [5e/README.md](5e/README.md) "Turn-based mode"): the initiative strip at the top of the
screen (`TurnBased5e.py`) is a window like the others (the cursor on its End Turn button and A press it). LT + R3
ends the turn directly (the `End_Turn` row of `keymap.2da`, also Ctrl+E on the keyboard and the radial menu's last
wedge on the player's turn). The mode itself is chosen once, with the host's game options at a new game, and is not
switched during the game.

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

## Radial quick menu

`GUIScripts/RadialMenu.py` (shared by all games; written against bg1/bgee/bg2/bg2ee) with the pad side in
`core/Input/ControllerMode` and the geometry in `core/Input/RadialMenu.*`.

```
 hold X ──► ControllerMode: RadialEvent::Open ──► RadialMenu.OpenRadialMenu()
                                                   builds the top ring, creates the window,
            ◄── GemRB.SetRadialMenu(n wedges) ──── pauses (RadialMenuPause)
 sticks / D-pad ─► RadialSelector ─► RadialHighlight(i)
 A / release X ─► RadialActivate / RadialButtonReleased ─► sub-ring, or the ActionsWindow function, then close
 B ─► RadialBack     LB / RB ─► RadialPage(±1)     X again / LT+B ─► CloseRadialMenu
```

- **Opening:** hold X. The menu is centred on the first selected party member (or the middle of the game view)
  and acts on that member; with several selected it shows the group bar's actions (Attack, Stop, Talk/Guard).
  Keyboard and mouse: the `Radial_Menu` row of `keymap.2da` (`RadialMenu.ToggleRadialMenu`); add
  `Radial Menu=R` (any free key) to the game's `keymap.ini` (the demo has it). Wedges can be clicked, number keys
  1–8 pick wedges, right-click or the centre goes back.
- **Top ring:** Attack (attack target mode, as Group Attack), Spells, Abilities (innates), Items (the Use Item
  list: equipped and quick-slot items with usable abilities, `GemRB.GetEquipmentInfo`), Modal (the stealth, detect
  traps, thieving, turn undead, bard song, … buttons of the character's action bar row) and Quick slots (the quick
  weapon / spell / item buttons of that row). Categories without anything usable are greyed out.
- **Sub-rings:** spells are grouped by level (a single level goes straight to its spells); a ring with more than 8
  entries shows 7 plus a "more" wedge per page, LB/RB also turn pages.
- **Choosing:** either stick picks the wedge it points at (wedge 0 is up, clockwise; past half deflection, with
  6° of hysteresis at borders; after a ring change the stick has to return to the centre once). The highlight
  stays when the stick springs back. Releasing X picks the highlighted entry; on a category it opens the next ring
  and the menu stays open (then A / B). A quick tap of X with nothing highlighted leaves the menu open (tap to open,
  then stick + A). D-pad steps around the ring. While the menu is open the sticks do not move the cursor or camera
  and the face buttons, bumpers and D-pad do not click.
- **Actions:** every entry calls what the action bar button calls: `ActionsWindow.SpellPressed` (after setting
  `ActionLevel`, `Type`, `Spell` as `Spellbook.SetupSpellIcons` does), `ActionsWindow.EquipmentPressed`, and the
  `Action<row>Pressed` function `guibtact.2da` names for action-row buttons (states and icons come from the same
  `ActionsWindow.SetupActionBarButton` the bar uses). The menu closes first, then targeting continues with the
  controller cursor as usual. The menu changes no game state itself (goal 2), apart from pausing.
- **Pausing:** `RadialMenuPause=1` (GemRB.cfg, default) pauses quietly while the menu is open and unpauses on close
  only if the menu paused the game.

Tests: `Test_RadialMenu.cpp` (wedge geometry, dead zone, hysteresis, pagination, selection re-arming, D-pad
stepping), two `Test_ControllerMode` cases (the pad drives the menu with a stand-in script: sticks highlight
instead of moving cursor/camera, A/B/LB/RB/D-pad map to menu events, release hands over the highlight, buttons
held before opening still release, a script that fails to open leaves the pad alone). The Python model and window
cannot run in the gtest fixture (`UseAsLibrary` loads no GUI script engine), so the demo's in-game test suite
(`GUIScripts/demo/Tests.py`, shown in the message window at start) checks the model for the demo protagonist,
pagination via `GemRB.GetRadialPage`, opening, entering/leaving rings, closing and the restored pause state
(`RadialMenuDemo=<wedge+1>` in the config leaves the menu open for screenshots).

**Untested** (no real pad and no BG data here): the spell / ability / item / modal / quick-slot rings with real
content (the demo protagonist has no spells, usable items or action bar art, so those wedges are disabled and the
demo shows text wedges), action bar icons and states in the wedges, the actual casting/targeting after a pick in
BG1/BG2, the IWD2 book layout, feel of the stick thresholds on hardware.

## Configuration

```
ControllerMode=1              # off by default; replaces the legacy gamepad handling (GamepadSupport must stay 1)
ControllerCursorSpeed=900
ControllerCameraSpeed=1200
ControllerSnap=1
ControllerFollowSelection=1
RadialMenuPause=1             # pause while the radial menu is open
GamepadLDeadZone=5000         # still used, as fractions of 32767
GamepadRDeadZone=5000
```

Rebinding: copy `gemrb/unhardcoded/shared/ctlbind.2da` into the game's override directory and edit it.

## Status and next steps

Done: seat/device layer, configurable two-layer bindings, virtual cursor with snapping, party cycling, select all,
pause, analog camera, D-pad world/GUI navigation, keymap actions, hot-plugging several pads, radial quick menu
(unit tests and headless demo-game tests; the demo starts under Xvfb with controller mode on). Not yet verified with a physical pad.

Next:
1. **Radial menu on real data:** try it in BG1/BG2 with a pad (icons, states, casting flow, stick thresholds);
   remember the last ring/page per character; a ring for weapon abilities/ammo (`UAW_QWEAPONS`); IWD2 books.
2. **Button prompts** in tooltips and on the action bar (needs glyph art and a per-layout table: Xbox/PlayStation from
   `SDL_GameControllerGetType`).
3. **Dialogue and text areas:** D-pad to step through dialogue options in `TextArea` instead of arrow-key scrolling.
4. **Target cycling filters:** hostiles first while in attack/spell target mode (`GameControl::GetTargetMode()`).
5. **Seats > 1:** per-seat cursor rendering and a "press A to join" screen, then per-seat selection and viewport
   once the simulation/presentation split (stage S5) allows several views.
