# SPDX-FileCopyrightText: 2008 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

IF(PNG_FOUND)
INCLUDE_DIRECTORIES(${PNG_INCLUDE_DIRS})
ADD_GEMRB_PLUGIN (PNGImporter PNGImporter.cpp)

TARGET_LINK_LIBRARIES( PNGImporter ${PNG_LIBRARIES} Threads::Threads )
IF(CMAKE_SYSTEM_NAME STREQUAL "WASI")
	# libpng reports errors with longjmp: setjmp on WebAssembly's exception handling (with -lsetjmp)
	TARGET_COMPILE_OPTIONS(PNGImporter PRIVATE -mllvm -wasm-enable-sjlj)
ENDIF()
ENDIF( PNG_FOUND )
