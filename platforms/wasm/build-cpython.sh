#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Builds CPython for wasm32-wasip1 as static libraries for client.wasm's GUIScript plugin
# (fork/CLIENT.md, M5): first a native "build Python" of the same version (cross builds need
# one), then the WASI host libraries. Upstream supports this target (PEP 11, tier 2); the
# configure cache values are upstream's Tools/wasm/config.site-wasm32-wasi.
#
#   build-cpython.sh [DIR]     (default: build-cpython next to the source tree)
#
# Results: DIR/host/libpython3.13.a and the module libraries it needs, DIR/host/include (the
# configured headers), DIR/Python-3.13.18/Lib (the standard library the ROM's subset is cut from).
#
# Environment: WASI_SDK as for build.sh; PYTHON_TARBALL (default ~/tools/dl/Python-3.13.18.tgz,
# fetch-tools.sh checks its SHA-256); JOBS (default 2).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../.." && pwd)"
DIR="${1:-$SRC/../build-cpython}"
WASI_SDK="${WASI_SDK:-$HOME/tools/wasi-sdk}"
PYTHON_TARBALL="${PYTHON_TARBALL:-$HOME/tools/dl/Python-3.13.18.tgz}"
PYTHON_SHA256=99dbc847fb6a3fb26358370fb4c591215864116ebb584f2b89ab0b74c51dfa2a
JOBS="${JOBS:-2}"
[ -x "$WASI_SDK/bin/clang" ] || { echo "no wasi-sdk at $WASI_SDK (run fetch-tools.sh)" >&2; exit 1; }
echo "$PYTHON_SHA256  $PYTHON_TARBALL" | sha256sum -c --quiet - || { echo "checksum mismatch: $PYTHON_TARBALL" >&2; exit 1; }
mkdir -p "$DIR"
DIR="$(cd "$DIR" && pwd)"
PY="$DIR/Python-3.13.18"
[ -f "$PY/configure" ] || tar xzf "$PYTHON_TARBALL" -C "$DIR"

# the build Python: only the interpreter is needed (it freezes modules, runs build scripts)
if [ ! -x "$DIR/build-python/python" ]; then
	mkdir -p "$DIR/build-python"
	(cd "$DIR/build-python" && "$PY/configure" --without-ensurepip --disable-test-modules > cfg.log && make -j "$JOBS" > make.log)
fi

# the WASI host: static libraries only, no tests or ensurepip
if [ ! -f "$DIR/host/libpython3.13.a" ]; then
	mkdir -p "$DIR/host"
	SYSROOT="$WASI_SDK/share/wasi-sysroot"
	(
		cd "$DIR/host"
		CONFIG_SITE="$PY/Tools/wasm/config.site-wasm32-wasi" \
		CC="$WASI_SDK/bin/clang --sysroot=$SYSROOT" CPP="$WASI_SDK/bin/clang-cpp --sysroot=$SYSROOT" \
		CXX="$WASI_SDK/bin/clang++ --sysroot=$SYSROOT" AR="$WASI_SDK/bin/llvm-ar" RANLIB="$WASI_SDK/bin/ranlib" \
		PKG_CONFIG_PATH="" PKG_CONFIG_LIBDIR="$SYSROOT/lib/pkgconfig" PKG_CONFIG_SYSROOT_DIR="$SYSROOT" \
			"$PY/configure" --host=wasm32-wasip1 --build="$("$PY/config.guess")" \
			--with-build-python="$DIR/build-python/python" --without-ensurepip --disable-test-modules > cfg.log 2>&1 || { tail -30 cfg.log >&2; exit 1; }
		# python.wasm links every static module into the interpreter: building it builds them all
		make -j "$JOBS" python.wasm > make.log 2>&1 || { tail -30 make.log >&2; exit 1; }
	)
fi
mkdir -p "$DIR/host/include"
cp "$DIR/host/pyconfig.h" "$DIR/host/include/"
ls -l "$DIR/host/libpython3.13.a" "$DIR/host/python.wasm"
