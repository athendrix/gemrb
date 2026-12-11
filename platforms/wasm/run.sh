#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Runs the wasm gemrb-sim under wasmtime with the demo data preopened.
#
#   run.sh GEMRB_SIM_WASM [gemrb-sim arguments...]
#
# WASMTIME: the wasmtime binary (default ~/tools/wasmtime/wasmtime). CACHE: the writable cache
# directory (default: a fresh temporary one).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../.." && pwd)"
WASM="${1:?usage: run.sh GEMRB_SIM_WASM [args...]}"
shift
WASMTIME="${WASMTIME:-$HOME/tools/wasmtime/wasmtime}"
CACHE="${CACHE:-$(mktemp -d)}"
mkdir -p "$CACHE"

# Every WASI call that fails (a resource probe for a file that is not there, ENOENT) becomes a host
# error inside wasmtime, which captures a Rust backtrace when RUST_BACKTRACE is set in the
# environment: that tripled the time per tick. RUST_LIB_BACKTRACE takes precedence for such
# library backtraces and leaves the ones for panics alone.
export RUST_LIB_BACKTRACE=0

# the guest sees /demo (game data), /gemrb (GemRB's override and unhardcoded data), /cache
exec "$WASMTIME" run -W exceptions=y \
	--dir "$SRC/demo::/demo" --dir "$SRC/gemrb::/gemrb" --dir "$CACHE::/cache" \
	"$WASM" \
	-s GameType=demo -s GamePath=/demo -s GemRBPath=/gemrb -s CachePath=/cache -s SavePath=/cache \
	"$@"
