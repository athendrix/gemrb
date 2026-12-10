// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Input/ControllerMode.h"

#include "Game.h"
#include "GameData.h"
#include "Interface.h"
#include "InterfaceConfig.h"
#include "KeyMap.h"
#include "Map.h"
#include "ScriptEngine.h"
#include "TableMgr.h"
#include "TileMap.h"

#include "GUI/Control.h"
#include "GUI/EventMgr.h"
#include "GUI/GameControl.h"
#include "GUI/Window.h"
#include "GUI/WindowManager.h"
#include "Logging/Logging.h"
#include "Scriptable/Actor.h"
#include "Scriptable/Container.h"
#include "Scriptable/Door.h"
#include "Scriptable/InfoPoint.h"
#include "Video/Video.h"

#include <algorithm>
#include <cmath>

namespace GemRB {

static std::unique_ptr<ControllerMode> instance;

// trigger travel (0..32767) at which it counts as pressed / released again
static constexpr int16_t TriggerPress = 12000;
static constexpr int16_t TriggerRelease = 8000;
// how long the cursor keeps settling onto a target after the stick is released
static constexpr tick_t SettleTime = 400;

ControllerMode::Settings ControllerMode::SettingsFromConfig(const CoreSettings& config)
{
	Settings s;
	s.deadZoneL = Clamp(config.GamepadLDeadZone / 32767.0f, 0.0f, 0.9f);
	s.deadZoneR = Clamp(config.GamepadRDeadZone / 32767.0f, 0.0f, 0.9f);
	s.cursorSpeed = static_cast<float>(std::max(config.ControllerCursorSpeed, 50));
	s.cameraSpeed = static_cast<float>(std::max(config.ControllerCameraSpeed, 0));
	s.snap = config.ControllerSnap != 0;
	s.followSelection = config.ControllerFollowSelection != 0;
	return s;
}

ControllerMode* ControllerMode::Get()
{
	return instance.get();
}

ControllerMode* ControllerMode::Create(const Settings& s, Dispatcher d)
{
	instance = std::make_unique<ControllerMode>(s, std::move(d));
	return instance.get();
}

void ControllerMode::Destroy()
{
	instance.reset();
}

static void RunRadialScript(RadialEvent event, int arg)
{
	if (!core) return;
	auto script = core->GetGUIScriptEngine();
	if (!script) return;
	static const char* const functions[] = { "OpenRadialMenu", "RadialButtonReleased", "RadialHighlight", "RadialActivate",
						 "RadialBack", "RadialPage", "CloseRadialMenu" };
	const char* fn = functions[static_cast<size_t>(event)];
	switch (event) {
		case RadialEvent::Release:
		case RadialEvent::Highlight:
		case RadialEvent::Page:
			script->RunFunction("RadialMenu", fn, static_cast<long>(arg));
			break;
		default:
			script->RunFunction("RadialMenu", fn);
			break;
	}
}

ControllerMode::ControllerMode(const Settings& s, Dispatcher d)
	: settings(s), dispatcher(std::move(d)), seatMap(s.seats), radialHandler(RunRadialScript)
{
	seats.resize(static_cast<size_t>(seatMap.SeatCount()));
	for (auto& seat : seats) {
		seat.cursor.params.maxSpeed = settings.cursorSpeed;
	}
}

ControllerMode::SeatState& ControllerMode::SeatAt(SeatId seat)
{
	return seats[static_cast<size_t>(Clamp(seat, 0, static_cast<int>(seats.size()) - 1))];
}

void ControllerMode::EnsureCursor(SeatState& seat) const
{
	if (seat.cursorInitialised) return;
	Point p = EventMgr::MousePos();
	seat.cursor.SetPosition(Vec2f(static_cast<float>(p.x), static_cast<float>(p.y)));
	seat.cursorInitialised = true;
}

Point ControllerMode::CursorPosition(SeatId seat) const
{
	if (seat < 0 || seat >= static_cast<int>(seats.size())) return Point();
	Vec2f p = seats[static_cast<size_t>(seat)].cursor.Position();
	return Point(static_cast<int>(std::lround(p.x)), static_cast<int>(std::lround(p.y)));
}

void ControllerMode::SetCursorPosition(SeatId seat, const Point& p)
{
	if (seat < 0 || seat >= static_cast<int>(seats.size())) return;
	auto& state = SeatAt(seat);
	state.cursor.SetPosition(Vec2f(static_cast<float>(p.x), static_cast<float>(p.y)));
	state.cursorInitialised = true;
}

bool ControllerMode::ModifierHeld(SeatId seat) const
{
	if (seat < 0 || seat >= static_cast<int>(seats.size())) return false;
	return seats[static_cast<size_t>(seat)].modifierCount > 0;
}

bool ControllerMode::LoadBindingsTable()
{
	bindingsLoaded = true;
	if (!gamedata) return false;
	AutoTable table = gamedata->LoadTable("ctlbind", true);
	if (!table) {
		Log(MESSAGE, "Controller", "No ctlbind.2da, using the built-in bindings.");
		return false;
	}

	ControllerBindings loaded;
	TableMgr::index_t actionCol = table->GetColumnIndex("ACTION");
	TableMgr::index_t modCol = table->GetColumnIndex("MODIFIED");
	for (TableMgr::index_t row = 0; row < table->GetRowCount(); ++row) {
		const std::string& button = table->GetRowName(row);
		const std::string& action = table->QueryField(row, actionCol);
		const std::string& modified = table->QueryField(row, modCol);
		if (!loaded.SetFromRow(button, action, modified)) {
			Log(WARNING, "Controller", "ctlbind.2da: ignoring invalid row '{}' ({} / {})", button, action, modified);
		}
	}
	bindings = std::move(loaded);
	return true;
}

void ControllerMode::DeviceAdded(InputDeviceId id, const std::string& guid)
{
	SeatId seat = seatMap.Attach(id, guid);
	devices[id].seat = seat;
	Log(MESSAGE, "Controller", "Pad {} attached to seat {}", id, seat);
}

void ControllerMode::DeviceRemoved(InputDeviceId id)
{
	auto it = devices.find(id);
	if (it != devices.end()) {
		// release whatever it was holding, so no click or modifier stays stuck
		for (size_t b = 0; b < PadButtonCount; ++b) {
			if (it->second.held[b]) {
				ButtonEvent(id, static_cast<PadButton>(b), false);
			}
		}
		devices.erase(id);
	}
	seatMap.Detach(id);
}

void ControllerMode::AxisMotion(InputDeviceId id, PadAxis axis, int16_t value)
{
	if (axis >= PadAxis::count) return;
	if (devices.find(id) == devices.end()) {
		DeviceAdded(id);
	}
	DeviceState& dev = devices[id];
	dev.axes[static_cast<size_t>(axis)] = value;

	if (axis == PadAxis::TriggerLeft || axis == PadAxis::TriggerRight) {
		PadButton btn = axis == PadAxis::TriggerLeft ? PadButton::LeftTrigger : PadButton::RightTrigger;
		bool held = dev.held[static_cast<size_t>(btn)];
		if (!held && value >= TriggerPress) {
			ButtonEvent(id, btn, true);
		} else if (held && value <= TriggerRelease) {
			ButtonEvent(id, btn, false);
		}
	}
}

void ControllerMode::ButtonEvent(InputDeviceId id, PadButton btn, bool down)
{
	if (btn >= PadButton::count) return;
	if (devices.find(id) == devices.end()) {
		DeviceAdded(id);
	}
	DeviceState& dev = devices[id];
	size_t idx = static_cast<size_t>(btn);
	if (dev.seat == NoSeat) return;
	if (dev.held[idx] == down) return; // no repeats, no stray releases

	dev.held[idx] = down;
	PadBinding binding;
	if (down) {
		binding = bindings.Lookup(btn, ModifierHeld(dev.seat));
		if (dev.seat == 0 && radial.IsOpen() && binding.action != PadAction::RadialMenu && binding.action != PadAction::Modifier) {
			// the open menu takes the face buttons, bumpers and D-pad; their release then does nothing
			dev.pressedWith[idx] = PadBinding();
			RadialButton(bindings.Lookup(btn, false), binding);
			return;
		}
		dev.pressedWith[idx] = binding;
	} else {
		binding = std::move(dev.pressedWith[idx]);
		dev.pressedWith[idx] = PadBinding();
	}
	RunAction(dev.seat, binding, down);
}

void ControllerMode::MouseMoved(const Point& p)
{
	if (seats.empty()) return;
	SetCursorPosition(0, p);
}

void ControllerMode::Dispatch(Event&& e) const
{
	if (dispatcher) dispatcher(std::move(e));
}

void ControllerMode::DispatchClick(SeatId seat, unsigned char mouseButton, bool down, int mod) const
{
	Dispatch(EventMgr::CreateMouseBtnEvent(CursorPosition(seat), mouseButton, down, mod));
}

void ControllerMode::DispatchKey(unsigned short key, bool down) const
{
	Dispatch(EventMgr::CreateKeyEvent(key, down));
}

void ControllerMode::RunAction(SeatId seat, const PadBinding& binding, bool down)
{
	// Only seat 0 drives the engine: GemRB has one local player. Other seats keep their own state so a
	// split-screen front end can route them once the engine has per-seat views and selections.
	if (seat != 0) return;
	SeatState& state = SeatAt(seat);

	switch (binding.action) {
		case PadAction::Modifier:
			state.modifierCount = std::max(0, state.modifierCount + (down ? 1 : -1));
			return;
		case PadAction::Click:
		case PadAction::ClickAdd:
			EnsureCursor(state);
			DispatchClick(seat, GEM_MB_ACTION, down, binding.action == PadAction::ClickAdd ? GEM_MOD_SHIFT : 0);
			return;
		case PadAction::Cancel:
			EnsureCursor(state);
			DispatchClick(seat, GEM_MB_MENU, down, 0);
			return;
		case PadAction::Escape:
			DispatchKey(GEM_ESCAPE, down);
			return;
		case PadAction::Highlight:
			EventMgr::SetModState(GEM_MOD_ALT, down);
			return;
		case PadAction::RadialMenu:
			if (down) {
				if (radial.IsOpen()) {
					radialPressOpened = false;
					NotifyRadial(RadialEvent::Close);
				} else {
					radialPressOpened = true;
					NotifyRadial(RadialEvent::Open);
					// the script answers with SetRadialWedges(); if it could not open, there is nothing to release
					radialPressOpened = radial.IsOpen();
				}
			} else if (radialPressOpened) {
				radialPressOpened = false;
				if (radial.IsOpen()) NotifyRadial(RadialEvent::Release, radial.Selected());
			}
			return;
		default:
			break;
	}

	if (!down) return; // the rest fire on press

	switch (binding.action) {
		case PadAction::Pause:
			if (core && core->GetGame()) core->TogglePause();
			break;
		case PadAction::PartyNext:
			CycleSelection(1);
			break;
		case PadAction::PartyPrev:
			CycleSelection(-1);
			break;
		case PadAction::SelectAll:
			if (GameControl* gc = core ? core->GetGameControl() : nullptr) {
				if (core->GetGame()->GetCurrentArea()) gc->SelectActor(-1);
			}
			break;
		case PadAction::CenterCamera:
			if (GameControl* gc = core ? core->GetGameControl() : nullptr) {
				if (const Actor* pc = core->GetFirstSelectedPC(false)) {
					gc->MoveViewportTo(pc->Pos, true);
				}
			}
			break;
		case PadAction::NavUp:
			Navigate(seat, NavDirection::Up);
			break;
		case PadAction::NavDown:
			Navigate(seat, NavDirection::Down);
			break;
		case PadAction::NavLeft:
			Navigate(seat, NavDirection::Left);
			break;
		case PadAction::NavRight:
			Navigate(seat, NavDirection::Right);
			break;
		case PadAction::TextInput:
			if (VideoDriver) VideoDriver->StartTextInput();
			break;
		case PadAction::KeyMap:
			RunKeyMapFunction(binding.arg);
			break;
		default:
			break;
	}
}

void ControllerMode::NotifyRadial(RadialEvent event, int arg)
{
	if (radialHandler) radialHandler(event, arg);
}

void ControllerMode::SetRadialWedges(int count)
{
	radial.SetCount(count);
	if (!radial.IsOpen()) radialPressOpened = false;
}

void ControllerMode::SetRadialSelection(int index)
{
	radial.SetSelected(index);
}

void ControllerMode::RadialButton(const PadBinding& base, const PadBinding& pressed)
{
	if (pressed.action == PadAction::Escape) {
		NotifyRadial(RadialEvent::Close);
		return;
	}

	int step = 0;
	switch (base.action) {
		case PadAction::Click:
		case PadAction::ClickAdd:
			NotifyRadial(RadialEvent::Activate);
			break;
		case PadAction::Cancel:
		case PadAction::Escape:
			NotifyRadial(RadialEvent::Back);
			break;
		case PadAction::PartyPrev:
			NotifyRadial(RadialEvent::Page, -1);
			break;
		case PadAction::PartyNext:
			NotifyRadial(RadialEvent::Page, 1);
			break;
		case PadAction::NavUp:
		case PadAction::NavLeft:
			step = -1; // counter-clockwise
			break;
		case PadAction::NavDown:
		case PadAction::NavRight:
			step = 1;
			break;
		default:
			break; // everything else is ignored while the menu is open
	}
	if (step && radial.Step(step)) {
		NotifyRadial(RadialEvent::Highlight, radial.Selected());
	}
}

std::vector<bool> ControllerMode::SelectableParty()
{
	std::vector<bool> selectable;
	const Game* game = core ? core->GetGame() : nullptr;
	if (!game) return selectable;

	const Map* area = game->GetCurrentArea();
	int size = game->GetPartySize(false);
	for (int i = 0; i < size; ++i) {
		const Actor* pc = game->GetPC(static_cast<size_t>(i), false);
		selectable.push_back(pc && pc->GetCurrentArea() == area && pc->ValidTarget(GA_SELECT | GA_NO_DEAD));
	}
	return selectable;
}

void ControllerMode::CycleSelection(int dir) const
{
	GameControl* gc = core ? core->GetGameControl() : nullptr;
	if (!gc) return;
	const Game* game = core->GetGame();
	if (!game->GetCurrentArea()) return; // selection works on the current area's actors

	std::vector<bool> selectable = SelectableParty();
	std::vector<bool> selected;
	for (size_t i = 0; i < selectable.size(); ++i) {
		const Actor* pc = game->GetPC(i, false);
		selected.push_back(pc && pc->IsSelected());
	}

	int slot = CycleParty(selectable, selected, dir);
	if (slot < 0) return;
	const Actor* pc = game->GetPC(static_cast<size_t>(slot), false);
	gc->SelectActor(pc->InParty, -1);
	if (settings.followSelection) {
		gc->MoveViewportTo(pc->Pos, true);
	}
}

void ControllerMode::RunKeyMapFunction(const std::string& name) const
{
	if (!core) return;
	auto script = core->GetGUIScriptEngine();
	if (!script) return;

	// the game's keymap.ini (if any) decides; otherwise keymap.2da names the function directly
	std::string lower = name;
	std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	const auto& keyMap = core->GetKeyMap();
	if (keyMap) {
		if (const KeyMap::Function* fn = keyMap->LookupFunction(lower)) {
			script->RunFunction(fn->moduleName.c_str(), fn->function.c_str());
			return;
		}
	}

	AutoTable table = gamedata ? gamedata->LoadTable("keymap", true) : AutoTable();
	if (!table || table->GetRowIndex(name) == TableMgr::npos) {
		Log(WARNING, "Controller", "Unknown keymap function '{}'", name);
		return;
	}
	const std::string& module = table->QueryField(name, "MODULE");
	const std::string& function = table->QueryField(name, "FUNCTION");
	if (module == "*" || function == "*") return;
	script->RunFunction(module.c_str(), function.c_str());
}

static bool IsWorldFocused(GameControl*& gc)
{
	gc = core ? core->GetGameControl() : nullptr;
	if (!gc) return false;
	const WindowManager* wm = core->GetWindowManager();
	const Window* focus = wm ? wm->GetFocusWindow() : nullptr;
	return focus == nullptr || focus == gc->GetWindow();
}

static Vec2f WorldToScreen(const GameControl& gc, const Point& p)
{
	Region vp = gc.Viewport();
	int scale = static_cast<int>(gc.GetScalePercent());
	Point rel = p - vp.origin;
	rel.x = rel.x * 100 / scale;
	rel.y = rel.y * 100 / scale;
	Point screen = gc.ConvertPointToScreen(rel);
	return Vec2f(static_cast<float>(screen.x), static_cast<float>(screen.y));
}

std::vector<SnapTarget> ControllerMode::CollectWorldTargets(const GameControl& gc)
{
	std::vector<SnapTarget> targets;
	const Game* game = core ? core->GetGame() : nullptr;
	const Map* area = game ? game->GetCurrentArea() : nullptr;
	if (!area) return targets;

	Region screen = gc.ConvertRegionToScreen(Region(Point(), gc.Frame().size));
	float scale = 100.0f / static_cast<float>(gc.GetScalePercent());
	auto add = [&](const Point& worldPos, float radius) {
		Vec2f s = WorldToScreen(gc, worldPos);
		if (!screen.PointInside(Point(static_cast<int>(s.x), static_cast<int>(s.y)))) return;
		targets.push_back(SnapTarget { s, radius * scale });
	};
	auto addOutlined = [&](const Highlightable& h) {
		if (h.outline) {
			const Region& bb = h.outline->BBox;
			Point centre = bb.Center();
			// clicks hit-test the polygon, so only snap to the box centre if it lies inside
			if (!h.outline->PointIn(centre)) return;
			add(centre, static_cast<float>(std::min(bb.w, bb.h)) / 2.0f);
		}
	};

	int actorCount = area->GetActorCount(true);
	for (int i = 0; i < actorCount; ++i) {
		const Actor* actor = area->GetActor(i, true);
		if (!actor || !actor->ValidTarget(GA_NO_DEAD | GA_NO_HIDDEN | GA_NO_UNSCHEDULED)) continue;
		if (!area->IsVisible(actor->Pos)) continue;
		add(actor->SMPos.ToNavmapCenter(), 12.0f);
	}

	const TileMap* tmap = area->GetTileMap();
	if (!tmap) return targets;
	for (const auto& door : tmap->GetDoors()) {
		if (door && door->Visible()) addOutlined(*door);
	}
	for (size_t i = 0; i < tmap->GetContainerCount(); ++i) {
		const Container* cont = tmap->GetContainer(i);
		if (!cont || (cont->Flags & CONT_DISABLED)) continue;
		if (cont->containerType == IE_CONTAINER_PILE) {
			if (cont->inventory.GetSlotCount() == 0) continue;
			add(cont->Pos, 10.0f);
		} else {
			addOutlined(*cont);
		}
	}
	for (const auto& ip : tmap->GetInfoPoints()) {
		if (!ip || (ip->Type != ST_TRAVEL && ip->Type != ST_TRIGGER)) continue;
		if (ip->Flags & TRAP_DEACTIVATED) continue;
		addOutlined(*ip);
	}
	return targets;
}

Point ControllerMode::RadialAnchor()
{
	const GameControl* gc = core ? core->GetGameControl() : nullptr;
	if (!gc) {
		return core ? Point(core->config.Width / 2, core->config.Height / 2) : Point();
	}
	Region view = gc->ConvertRegionToScreen(Region(Point(), gc->Frame().size));
	const Actor* pc = core->GetFirstSelectedPC(false);
	const Game* game = core->GetGame();
	if (pc && game && pc->GetCurrentArea() == game->GetCurrentArea()) {
		Vec2f s = WorldToScreen(*gc, pc->Pos);
		Point p(static_cast<int>(s.x), static_cast<int>(s.y));
		if (view.PointInside(p)) return p;
	}
	return view.Center();
}

static void CollectControls(const View& view, std::vector<const Control*>& out)
{
	for (const View* sub : view.Subviews()) {
		if (!sub->IsVisible() || sub->IsDisabled() || !sub->IsReceivingEvents()) continue;
		if (const auto* ctrl = dynamic_cast<const Control*>(sub)) {
			if (ctrl->ControlType != IE_GUI_LABEL && ctrl->ControlType != IE_GUI_PROGRESSBAR && ctrl->ControlType != IE_GUI_SCROLLBAR) {
				out.push_back(ctrl);
			}
		}
		CollectControls(*sub, out);
	}
}

static std::vector<SnapTarget> CollectWindowTargets(const Window& win)
{
	std::vector<const Control*> controls;
	CollectControls(win, controls);
	std::vector<SnapTarget> targets;
	for (const Control* ctrl : controls) {
		Region r(ctrl->ConvertPointToScreen(Point()), ctrl->Frame().size);
		Point c = r.Center();
		targets.push_back(SnapTarget { Vec2f(static_cast<float>(c.x), static_cast<float>(c.y)), static_cast<float>(std::min(r.w, r.h)) / 2.0f });
	}
	return targets;
}

void ControllerMode::Navigate(SeatId seat, NavDirection dir)
{
	SeatState& state = SeatAt(seat);
	EnsureCursor(state);

	GameControl* gc = nullptr;
	bool world = IsWorldFocused(gc);
	std::vector<SnapTarget> targets;
	if (world && gc) {
		targets = CollectWorldTargets(*gc);
	} else if (core && core->GetWindowManager()) {
		if (const Window* focus = core->GetWindowManager()->GetFocusWindow()) {
			targets = CollectWindowTargets(*focus);
		}
	}

	std::vector<Vec2f> points;
	points.reserve(targets.size());
	for (const auto& t : targets) {
		points.push_back(t.pos);
	}
	// world: wrap around so the D-pad cycles through everything on screen;
	// GUI: no wrap, an edge falls back to the arrow key (lists, text areas)
	int pick = PickInDirection(state.cursor.Position(), dir, points, world);
	if (pick < 0) {
		if (!world) {
			static const unsigned short keys[] = { GEM_UP, GEM_DOWN, GEM_LEFT, GEM_RIGHT };
			unsigned short key = keys[static_cast<size_t>(dir)];
			DispatchKey(key, true);
			DispatchKey(key, false);
		}
		return;
	}

	state.cursor.SetPosition(points[static_cast<size_t>(pick)]);
	Dispatch(EventMgr::CreateMouseMotionEvent(CursorPosition(seat)));
}

Vec2f ControllerMode::SeatStick(SeatId seat, PadAxis xAxis, PadAxis yAxis, float deadZone) const
{
	// several pads on one seat: the most deflected stick wins
	Vec2f best;
	for (const auto& dev : devices) {
		if (dev.second.seat != seat) continue;
		Vec2f v = NormalizeStick(dev.second.axes[static_cast<size_t>(xAxis)], dev.second.axes[static_cast<size_t>(yAxis)], deadZone);
		if (v.Length() > best.Length()) best = v;
	}
	return best;
}

void ControllerMode::Update(tick_t now, const Size& screen)
{
	if (!bindingsLoaded) {
		LoadBindingsTable();
	}
	float dt = lastUpdate ? static_cast<float>(now - lastUpdate) / 1000.0f : 0.0f;
	lastUpdate = now;
	if (seats.empty()) return;

	// only seat 0 has a cursor and camera on screen for now
	const SeatId seat = 0;
	SeatState& state = SeatAt(seat);

	if (radial.IsOpen()) {
		// both sticks pick a wedge (the more deflected one wins); no cursor or camera meanwhile
		state.cameraRemainder = Vec2f();
		Vec2f left = SeatStick(seat, PadAxis::LeftX, PadAxis::LeftY, settings.deadZoneL);
		Vec2f right = SeatStick(seat, PadAxis::RightX, PadAxis::RightY, settings.deadZoneR);
		if (radial.Update(right.Length() >= left.Length() ? right : left)) {
			NotifyRadial(RadialEvent::Highlight, radial.Selected());
		}
		return;
	}
	if (dt <= 0) return;

	GameControl* gc = nullptr;
	bool world = IsWorldFocused(gc);

	Vec2f stick = SeatStick(seat, PadAxis::LeftX, PadAxis::LeftY, settings.deadZoneL);
	if (stick.Length() > 0) {
		state.settleUntil = now + SettleTime;
	}
	if (stick.Length() > 0 || now < state.settleUntil) {
		EnsureCursor(state);
		std::vector<SnapTarget> targets;
		if (settings.snap) {
			if (world && gc) {
				targets = CollectWorldTargets(*gc);
			} else if (core && core->GetWindowManager()) {
				if (const Window* focus = core->GetWindowManager()->GetFocusWindow()) {
					targets = CollectWindowTargets(*focus);
				}
			}
		}
		Point before = CursorPosition(seat);
		state.cursor.Update(stick, dt, targets, Vec2f(static_cast<float>(screen.w), static_cast<float>(screen.h)));
		Point after = CursorPosition(seat);
		if (after != before) {
			Dispatch(EventMgr::CreateMouseMotionEvent(after));
		}
	}

	Vec2f cam = SeatStick(seat, PadAxis::RightX, PadAxis::RightY, settings.deadZoneR);
	if (cam.Length() > 0 && gc && world) {
		float mag = cam.Length();
		float speed = settings.cameraSpeed * mag; // linear past the dead zone: the camera wants fast response
		state.cameraRemainder = state.cameraRemainder + cam * (speed * dt / mag);
		Point step(static_cast<int>(state.cameraRemainder.x), static_cast<int>(state.cameraRemainder.y));
		state.cameraRemainder = state.cameraRemainder - Vec2f(static_cast<float>(step.x), static_cast<float>(step.y));
		if (!step.IsZero()) {
			gc->MoveViewportTo(gc->Viewport().origin + step, false);
		}
	} else {
		state.cameraRemainder = Vec2f();
	}
}

}
