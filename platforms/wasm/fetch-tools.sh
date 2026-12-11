#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Downloads the pinned wasm toolchain into DIR (default ~/tools), outside the source tree, and
# checks every archive against the SHA-256 recorded here:
#   DIR/wasi-sdk  -> wasi-sdk 34.0 (clang 23.1), x86_64 Linux
#   DIR/wasmtime  -> wasmtime 51.0.1, x86_64 Linux
#   DIR/dl/zlib-1.3.1.tar.gz (built for wasm by build.sh)
set -euo pipefail
DIR="${1:-$HOME/tools}"
mkdir -p "$DIR/dl"
cd "$DIR"

fetch() { # url file sha256
	if [ ! -f "dl/$2" ]; then
		curl -fsSL --retry 3 -o "dl/$2.part" "$1"
		mv "dl/$2.part" "dl/$2"
	fi
	echo "$3  dl/$2" | sha256sum -c --quiet - || { echo "checksum mismatch: dl/$2" >&2; exit 1; }
}

fetch https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-34/wasi-sdk-34.0-x86_64-linux.tar.gz \
	wasi-sdk-34.0-x86_64-linux.tar.gz b761e3a0721dbae9c09a0059e5fdb2bf917d1b4a8a7b430fb3b5aafb0984b2c4
fetch https://github.com/bytecodealliance/wasmtime/releases/download/v51.0.1/wasmtime-v51.0.1-x86_64-linux.tar.xz \
	wasmtime-v51.0.1-x86_64-linux.tar.xz 8c811009ab8a6eb455848db88de26b4f907fda6369327eb8f836e2c1c05f48f8
fetch https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz \
	zlib-1.3.1.tar.gz 9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23

[ -d wasi-sdk-34.0-x86_64-linux ] || tar xzf dl/wasi-sdk-34.0-x86_64-linux.tar.gz
[ -d wasmtime-v51.0.1-x86_64-linux ] || tar xJf dl/wasmtime-v51.0.1-x86_64-linux.tar.xz
ln -sfn wasi-sdk-34.0-x86_64-linux wasi-sdk
ln -sfn wasmtime-v51.0.1-x86_64-linux wasmtime
echo "WASI_SDK=$DIR/wasi-sdk WASMTIME=$DIR/wasmtime/wasmtime ZLIB_TARBALL=$DIR/dl/zlib-1.3.1.tar.gz"
