// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The framebuffer driver as a plugin (FBVideo.h; the tests build the driver without this).

#include "plugindef.h"

#include "FBVideo.h"

using namespace GemRB;

GEMRB_PLUGIN(0x5E1D0F2, "Framebuffer Video Driver")
PLUGIN_DRIVER(FBVideoDriver, "fb")
END_PLUGIN()
