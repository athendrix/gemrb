# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

ADD_GEMRB_PLUGIN (FBVideo FBVideoPlugin.cpp FBVideo.cpp FBVideo.h Gfx2dRenderer.cpp Gfx2dRenderer.h Blitter.h)
IF(CMAKE_SYSTEM_NAME STREQUAL "WASI")
	# the blitters' four-pixel vectors (Blitter.h) as wasm simd128 (Valhalla allows SIMD, not relaxed)
	TARGET_COMPILE_OPTIONS(FBVideo PRIVATE -msimd128)
ENDIF()
