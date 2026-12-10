// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "GlobalTimer.h"

#include "Game.h"
#include "Interface.h"
#include "Map.h"
#include "RNG.h"

#include "GUI/GameControl.h"
#include "GUI/WindowManager.h"

namespace GemRB {

bool GlobalTimer::IsFading() const
{
	return fadeToCounter || fadeFromCounter != fadeFromMax; // add fadeOutFallback if needed, doesn't seem outright right
}

bool GlobalTimer::ViewportIsMoving() const
{
	return shakeCounter || (!goal.IsInvalid() && goal != currentVP.origin);
}

void GlobalTimer::SetMoveViewPort(Point p, int spd, bool center)
{
	GameControl* gc = core->GetGameControl();
	currentVP = gc->Viewport();

	if (center) {
		p.x -= currentVP.w / 2;
		p.y -= currentVP.h / 2;
	}
	if (goal == p) return;
	goal = p;

	speed = spd;
	if (speed == 0) {
		// do this instantly, even if paused
		gc->MoveViewportTo(goal, false);
		currentVP = gc->Viewport();
	}
}

void GlobalTimer::DoStep(int count)
{
	if (!ViewportIsMoving()) {
		goal.Invalidate();
		return;
	}

	GameControl* gc = core->GetGameControl();
	if (!gc) return;

	Point p = currentVP.origin;
	if (p != goal && !goal.IsInvalid()) {
		int d = Distance(goal, p);
		int magnitude = count * speed;

		if (d <= magnitude) {
			p = goal;
		} else {
			float r = magnitude / float(d);
			p.x = (1 - r) * p.x + r * goal.x;
			p.y = (1 - r) * p.y + r * goal.y;
		}
	}

	if (!gc->MoveViewportTo(p, false)) {
		// we have moved as close to the goal as possible
		// something must have set a goal beyond the map
		// update the goal just in case we are in a shake
		goal = gc->Viewport().origin;
	}

	// do a possible shake in addition to the standard pan
	// this is separate because it is unbounded by the map boundaries
	// and we assume it is possible to get a shake and pan simultaneously
	// (the shake's duration is counted in simulation ticks, see SimTick())
	if (shakeCounter > 0) {
		Point shakeP = gc->Viewport().origin;
		shakeP += CosmeticRandomPoint(-shakeVec.x, shakeVec.x, -shakeVec.y, shakeVec.y);
		gc->MoveViewportUnlockedTo(shakeP, false);
	}

	currentVP = gc->Viewport();
}

void GlobalTimer::UpdatePresentation()
{
	tick_t thisTime = GetMilliseconds();
	if (!startTime) {
		startTime = thisTime;
		return;
	}

	tick_t advance = thisTime - startTime;
	tick_t interval = 1000 / core->Time.ticksPerSec; // length of a tick in ms
	if (advance < interval) {
		return;
	}

	startTime = thisTime;
	DoStep(int(advance / interval));
}

GlobalTimer::SimState GlobalTimer::GetSimState() const noexcept
{
	const tick_t fadeDuration = lastFadeDuration ? lastFadeDuration : tick_t(core->Time.fade_default);
	return { fadeDuration, fadeToCounter, fadeToMax, fadeOutFallback, fadeFromCounter, fadeFromMax, fadeToFactor, fadeFromFactor, shakeCounter, shakeVec };
}

void GlobalTimer::SimTick()
{
	// init fallback duration here, since it's not known in the ctor
	if (lastFadeDuration == 0) {
		lastFadeDuration = core->Time.fade_default;
	}

	if (shakeCounter > 0) {
		--shakeCounter;
	}
	DoFadeStep(1);
}

void GlobalTimer::DoFadeStep(ieDword count)
{
	// the counters are simulation state (they hold the scripts), the colour is presentation
	WindowManager* wm = core->GetWindowManager();
	Color unused;
	Color& fadeColor = wm ? wm->FadeColor : unused;
	if (fadeOutFallback > 0) {
		--fadeOutFallback;
		// activate fallback if no fade out was scheduled
		if (fadeOutFallback == 0) {
			fadeColor.a = 0;
			return;
		}
	}

	if (fadeToCounter) {
		if (fadeOutFallback > 0) ++fadeOutFallback;

		if (count > fadeToCounter) {
			fadeToCounter = 0;
			fadeToFactor = 1;
		} else {
			fadeToCounter -= count;
		}

		fadeColor.a = 255 * (double(fadeToMax - fadeToCounter) / fadeToMax / fadeToFactor);
	}
	//i think this 'else' is needed now because of the 'goto' cut above
	else if (fadeFromCounter != fadeFromMax) {
		if (fadeFromCounter > fadeFromMax) {
			fadeFromCounter -= count;
			if (fadeFromCounter < fadeFromMax) {
				fadeFromCounter = fadeFromMax;
				fadeFromFactor = 1;
			}
		} else {
			fadeFromCounter += count;
			if (fadeToCounter > fadeFromMax) {
				fadeToCounter = fadeFromMax;
				fadeToFactor = 1;
			}
		}
		fadeColor.a = 255 * (double(fadeFromMax - fadeFromCounter) / fadeFromMax / fadeFromFactor);
	}
}

void GlobalTimer::SetFadeToColor(tick_t Count, unsigned short factor)
{
	// oddly, if a 0 is passed, the last used duration is used (first time the engine default)
	if (Count) {
		lastFadeDuration = Count;
	} else {
		Count = lastFadeDuration;
	}
	fadeToCounter = Count;
	fadeToMax = fadeToCounter;
	// set up a fallback in case FadeFromColor was not called
	fadeOutFallback = core->Time.fade_reset;
	fadeFromCounter = 0;
	fadeFromMax = 0;
	fadeToFactor = factor;
}

void GlobalTimer::SetFadeFromColor(tick_t Count, unsigned short factor)
{
	if (Count) {
		lastFadeDuration = Count;
	} else {
		Count = lastFadeDuration;
	}
	fadeOutFallback = 0;
	fadeFromCounter = 0;
	fadeFromMax = Count;
	fadeFromFactor = factor;
}

void GlobalTimer::SetScreenShake(const Point& shake, int count)
{
	shakeVec.x = std::abs(shake.x);
	shakeVec.y = std::abs(shake.y);
	shakeCounter = std::max(0, count + 1);

	const GameControl* gc = core->GetGameControl();
	if (goal.IsInvalid() && gc) {
		currentVP = gc->Viewport();
		goal = currentVP.origin;
		speed = 1000;
	}
}

}
