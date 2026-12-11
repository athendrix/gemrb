# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# CMake toolchain for the headless simulation on wasm32-wasip1 (fork/ARCHITECTURE.md, S5; see
# platforms/wasm/README.md). Wraps wasi-sdk's own toolchain file; WASI_SDK names its directory.

IF(NOT WASI_SDK)
	SET(WASI_SDK "$ENV{WASI_SDK}")
ENDIF()
IF(NOT WASI_SDK)
	MESSAGE(FATAL_ERROR "Set WASI_SDK (-DWASI_SDK=... or the environment) to the wasi-sdk directory.")
ENDIF()
# toolchain files run again for every try_compile: pass the setting on
LIST(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES WASI_SDK)
SET(WASI_SDK_PREFIX "${WASI_SDK}")
INCLUDE("${WASI_SDK}/share/cmake/wasi-sdk-p1.cmake")

# C++ exceptions as wasm exception handling with exnref (the standardised form, which wasmtime and
# Valhalla support): GemRB reports start-up failures by throwing. wasi-sdk then links its
# exception-enabled libc++/libc++abi/libunwind.
SET(WASM_EH_FLAGS "-fwasm-exceptions -mllvm -wasm-use-legacy-eh=false")
# the compile flags reach the link line too, where -mllvm goes unused: not an error under -Werror
SET(CMAKE_C_FLAGS_INIT "${WASM_EH_FLAGS} -Wno-unused-command-line-argument")
SET(CMAKE_CXX_FLAGS_INIT "${WASM_EH_FLAGS} -Wno-unused-command-line-argument")
# a deep enough stack for pathfinding and script recursion
SET(CMAKE_EXE_LINKER_FLAGS_INIT "${WASM_EH_FLAGS} -Wl,-z,stack-size=8388608 -lunwind")

# wasi-libc (musl) has iconv built in; FindIconv only tests for that on UNIX, which WASI is not
SET(Iconv_IS_BUILT_IN TRUE CACHE BOOL "iconv is part of wasi-libc")
