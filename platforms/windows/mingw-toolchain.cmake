# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# CMake toolchain for cross-compiling the headless simulation (gemrb-sim, -DSIM_ONLY=ON
# -DSTATIC_LINK=ON) for Windows with mingw-w64 from Linux; see platforms/windows/README.md.
#
#   MINGW_ARCH     x86_64 (default) or i686
#   MINGW_COMPILER gcc (default: the posix-threads variant of mingw-w64's GCC) or clang
#                  (clang --target=<arch>-w64-windows-gnu with mingw-w64's headers and libraries)

IF(NOT MINGW_ARCH)
	SET(MINGW_ARCH "$ENV{MINGW_ARCH}")
ENDIF()
IF(NOT MINGW_ARCH)
	SET(MINGW_ARCH x86_64)
ENDIF()
IF(NOT MINGW_COMPILER)
	SET(MINGW_COMPILER "$ENV{MINGW_COMPILER}")
ENDIF()
IF(NOT MINGW_COMPILER)
	SET(MINGW_COMPILER gcc)
ENDIF()
# toolchain files run again for every try_compile: pass the settings on
LIST(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES MINGW_ARCH MINGW_COMPILER)

SET(CMAKE_SYSTEM_NAME Windows)
SET(CMAKE_SYSTEM_PROCESSOR ${MINGW_ARCH})
SET(MINGW_TRIPLE ${MINGW_ARCH}-w64-mingw32)

IF(MINGW_COMPILER STREQUAL "clang")
	SET(CMAKE_C_COMPILER clang)
	SET(CMAKE_CXX_COMPILER clang++)
	SET(CMAKE_C_COMPILER_TARGET ${MINGW_ARCH}-w64-windows-gnu)
	SET(CMAKE_CXX_COMPILER_TARGET ${MINGW_ARCH}-w64-windows-gnu)
	# mingw-w64's GCC supplies the C++ library (libstdc++), crt and the linker
	EXECUTE_PROCESS(COMMAND ${MINGW_TRIPLE}-g++-posix -print-libgcc-file-name
		OUTPUT_VARIABLE MINGW_LIBGCC OUTPUT_STRIP_TRAILING_WHITESPACE)
	GET_FILENAME_COMPONENT(MINGW_GCC_DIR "${MINGW_LIBGCC}" DIRECTORY)
	# clang would take the C++ headers of the win32-threads GCC (the first directory it finds), whose
	# std::mutex calls __gthr_win32_*, missing from the posix-threads libstdc++ linked below
	SET(MINGW_CXX_INC "${MINGW_GCC_DIR}/include/c++")
	STRING(APPEND CMAKE_CXX_FLAGS_INIT " -nostdinc++ -isystem ${MINGW_CXX_INC}"
		" -isystem ${MINGW_CXX_INC}/${MINGW_TRIPLE} -isystem ${MINGW_CXX_INC}/backward")
	# (linking only: unused arguments while compiling are errors under -Werror)
	SET(MINGW_CLANG_LINK_FLAGS "-fuse-ld=lld -B/usr/bin/${MINGW_TRIPLE}- -L${MINGW_GCC_DIR}")
	SET(CMAKE_AR /usr/bin/${MINGW_TRIPLE}-ar)
	SET(CMAKE_RANLIB /usr/bin/${MINGW_TRIPLE}-ranlib)
ELSE()
	# the posix-threads variant: std::thread and std::mutex through winpthreads
	SET(CMAKE_C_COMPILER ${MINGW_TRIPLE}-gcc-posix)
	SET(CMAKE_CXX_COMPILER ${MINGW_TRIPLE}-g++-posix)
ENDIF()
SET(CMAKE_RC_COMPILER ${MINGW_TRIPLE}-windres)

# S4 (fork/ARCHITECTURE.md): float and double evaluated in their own precision with SSE2, never on
# the x87 stack (x86_64 does that anyway; i686 defaults to x87 and its 80-bit registers, which
# core/DetMath.h refuses through FLT_EVAL_METHOD)
IF(MINGW_ARCH STREQUAL "i686")
	STRING(APPEND CMAKE_C_FLAGS_INIT " -msse2 -mfpmath=sse")
	STRING(APPEND CMAKE_CXX_FLAGS_INIT " -msse2 -mfpmath=sse")
ENDIF()

# one self-contained .exe: no libstdc++/libgcc/winpthread DLLs to ship next to it
SET(CMAKE_EXE_LINKER_FLAGS_INIT "-static -static-libgcc -static-libstdc++ ${MINGW_CLANG_LINK_FLAGS}")

SET(CMAKE_FIND_ROOT_PATH /usr/${MINGW_TRIPLE})
SET(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
SET(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
SET(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
SET(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# gemrb-sim.exe runs under wine on the build host (platforms/windows/run-sim.sh)
SET(CMAKE_CROSSCOMPILING_EMULATOR wine)
