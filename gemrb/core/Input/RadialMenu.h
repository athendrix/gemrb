// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// Controller mode: geometry and selection state of the radial quick menu (GUIScripts/RadialMenu.py).
// Pure logic, no engine state, unit tested. See fork/CONTROLLER.md.
//
// Layout convention, shared with the Python window: wedge 0 is centred straight up (12 o'clock) and the
// indices grow clockwise, in screen coordinates (y grows downwards, like SDL's stick axes). With n wedges,
// wedge i is centred at the angle i * 360 / n degrees clockwise from up and spans half a wedge on each side.

#ifndef RADIALMENU_H
#define RADIALMENU_H

#include "exports.h"

#include "Input/PadNavigation.h"

namespace GemRB {

/** Unit vector from the menu centre towards the centre of wedge `index` of `count` (screen coordinates). */
GEM_EXPORT Vec2f RadialWedgeDirection(int index, int count);

/**
 * The wedge a stick (or pointer offset) points at, or -1 if the vector is shorter than minLength or there
 * are no wedges. `stick` need not be normalised.
 * With `current` >= 0, that wedge is kept while the vector is within `hysteresis` degrees beyond its
 * edges, so a stick resting on a border does not flicker between two wedges.
 */
GEM_EXPORT int RadialWedgeAt(Vec2f stick, int count, float minLength, int current = -1, float hysteresis = 0.0f);

/** One page of a ring with more entries than fit. */
struct GEM_EXPORT RadialPage {
	int page = 0; // the page shown (wrapped into range)
	int pages = 1;
	int first = 0; // index of the first entry on this page
	int count = 0; // entries on this page
	bool more = false; // whether a "more" wedge follows the entries (at wedge index `count`)

	int Wedges() const { return count + (more ? 1 : 0); }
};

/**
 * Splits `total` entries into pages of at most `perPage` wedges. If everything fits there is one page and
 * no "more" wedge; otherwise each page shows perPage - 1 entries plus a "more" wedge that turns the page.
 * `page` wraps around (negative pages count from the end). perPage is clamped to at least 2.
 */
GEM_EXPORT RadialPage RadialPaginate(int total, int page, int perPage = 8);

/**
 * Pad selection state of the open ring: which wedge the stick or D-pad has highlighted.
 * The highlight stays when the stick springs back, so releasing the menu button picks it. After the ring
 * changes, the stick must return to the centre once before it selects again (re-arm), so a stick still
 * held from the previous ring does not immediately highlight a wedge of the new one.
 */
class GEM_EXPORT RadialSelector {
public:
	struct Params {
		float selectLength = 0.5f; // normalised deflection needed to (re)select a wedge
		float releaseLength = 0.25f; // below this the stick counts as centred (re-arms)
		float hysteresis = 6.0f; // degrees, see RadialWedgeAt
	};

	Params params;

	/** A new ring with `count` wedges (0 = menu closed). Clears the highlight; the stick must re-arm. */
	void SetCount(int count);
	int Count() const { return count; }
	bool IsOpen() const { return count > 0; }

	int Selected() const { return selected; }
	/** Highlight set from elsewhere (pointer hover); out-of-range values clear it. */
	void SetSelected(int index);

	/** Feeds the (normalised) stick. Returns true if the highlighted wedge changed. */
	bool Update(Vec2f stick);
	/** D-pad: moves the highlight by delta wedges (clockwise for > 0), wrapping. Returns true if it changed. */
	bool Step(int delta);

private:
	int count = 0;
	int selected = -1;
	bool armed = true;
};

}

#endif
