// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// TODO: move this to platforms/windows

#ifndef WIN32DEF_H
#define WIN32DEF_H

#define WIN32_LEAN_AND_MEAN

#ifndef NOMINMAX
	#define NOMINMAX
#endif

#define UNICODE
#define _UNICODE
#define NOGDI
#define NOUSER

#ifdef _DEBUG
	#include <crtdbg.h>
#endif

// lowercase, as mingw-w64 spells the SDK headers: a case-sensitive file system (cross-compiling)
// finds them only so, Windows either way
#include <windows.h>
// (after windows.h, as before)
#include <ntverp.h>
#if defined(VER_PRODUCTBUILD) && VER_PRODUCTBUILD >= 8100
	#include <versionhelpers.h>
#endif

#endif //! WIN32DEF_H
