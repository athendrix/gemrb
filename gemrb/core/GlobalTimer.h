// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef GLOBALTIMER_H
#define GLOBALTIMER_H

#include "exports.h"
#include "globals.h"

#include "Region.h"

namespace GemRB {

class GEM_EXPORT GlobalTimer {
private:
	tick_t startTime = 0; //forcing an update;
	tick_t lastFadeDuration = 0;

	tick_t fadeToCounter = 0;
	tick_t fadeToMax = 0;
	tick_t fadeOutFallback = 0;
	tick_t fadeFromCounter = 0;
	tick_t fadeFromMax = 0;
	unsigned short fadeToFactor = 1; // divisor to limit maximum target opacity by
	unsigned short fadeFromFactor = 1; // divisor to limit starting opacity by
	int shakeCounter = 0;
	Point shakeVec;

	//move viewport to this coordinate
	Point goal = Point(-1, -1);
	int speed = 0;
	Region currentVP;

	void DoFadeStep(ieDword count);

public:
	/** The simulation side of the timer: fade and shake counters (state hash, SimulationSave). */
	struct SimState {
		tick_t lastFadeDuration = 0;
		tick_t fadeToCounter = 0;
		tick_t fadeToMax = 0;
		tick_t fadeOutFallback = 0;
		tick_t fadeFromCounter = 0;
		tick_t fadeFromMax = 0;
		unsigned short fadeToFactor = 1;
		unsigned short fadeFromFactor = 1;
		int shakeCounter = 0;
		Point shakeVec;
	};

	GlobalTimer() noexcept = default;

	/** The fallback fade duration is reported as in effect (it is initialised on the first tick). */
	SimState GetSimState() const noexcept;
	void SetSimState(const SimState& state) noexcept
	{
		lastFadeDuration = state.lastFadeDuration;
		fadeToCounter = state.fadeToCounter;
		fadeToMax = state.fadeToMax;
		fadeOutFallback = state.fadeOutFallback;
		fadeFromCounter = state.fadeFromCounter;
		fadeFromMax = state.fadeFromMax;
		fadeToFactor = state.fadeToFactor;
		fadeFromFactor = state.fadeFromFactor;
		shakeCounter = state.shakeCounter;
		shakeVec = state.shakeVec;
	}

	GlobalTimer(GlobalTimer&&) noexcept = default;
	GlobalTimer& operator=(GlobalTimer&&) noexcept = default;

	/**
	 * Presentation: pans the viewport towards its goal and applies the screen shake offset, by
	 * the wall-clock time since the last call. Changes nothing the rules read.
	 */
	void UpdatePresentation();
	/**
	 * Simulation (fork/ARCHITECTURE.md, S2): advances the fade and shake counters by one tick.
	 * Called by Game::SimulationTick(), also while paused. Fades and shakes hold the scripts.
	 */
	void SimTick();
	/** Whether a fade or shake holds the scripts this tick. */
	bool HoldsScripts() const { return IsFading() || shakeCounter; }
	bool IsFadingTo() const { return fadeToCounter; }
	bool IsShaking() const { return shakeCounter; }
	bool IsFading() const;
	bool ViewportIsMoving() const;
	void DoStep(int count);
	void SetMoveViewPort(Point p, int spd, bool center);
	void SetFadeToColor(tick_t Count, unsigned short factor = 1);
	void SetFadeFromColor(tick_t Count, unsigned short factor = 1);
	void SetScreenShake(const Point&, int Count);
};

}

#endif
