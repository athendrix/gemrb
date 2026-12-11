#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Downloads the pinned wasm toolchain into DIR (default ~/tools), outside the source tree, and
# checks every archive against the SHA-256 recorded here:
#   DIR/wasi-sdk  -> wasi-sdk 34.0 (clang 23.1), x86_64 Linux
#   DIR/wasmtime  -> wasmtime 51.0.1, x86_64 Linux
#   DIR/dl/zlib-1.3.1.tar.gz (built for wasm by build.sh)
#   DIR/dl/Python-3.13.18.tgz (CPython for the client module, build-cpython.sh)
#   DIR/dl/libpng-1.6.44.tar.xz, freetype-2.13.3.tar.xz, libogg-1.3.5.tar.gz,
#   libvorbis-1.3.7.tar.xz (the client module's decoders, build-client-libs.sh)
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
fetch https://www.python.org/ftp/python/3.13.18/Python-3.13.18.tgz \
	Python-3.13.18.tgz 99dbc847fb6a3fb26358370fb4c591215864116ebb584f2b89ab0b74c51dfa2a
fetch https://download.sourceforge.net/libpng/libpng-1.6.44.tar.xz \
	libpng-1.6.44.tar.xz 60c4da1d5b7f0aa8d158da48e8f8afa9773c1c8baa5d21974df61f1886b8ce8e
fetch https://download.savannah.gnu.org/releases/freetype/freetype-2.13.3.tar.xz \
	freetype-2.13.3.tar.xz 0550350666d427c74daeb85d5ac7bb353acba5f76956395995311a9c6f063289
fetch https://downloads.xiph.org/releases/ogg/libogg-1.3.5.tar.gz \
	libogg-1.3.5.tar.gz 0eb4b4b9420a0f51db142ba3f9c64b333f826532dc0f48c6410ae51f4799b664
fetch https://downloads.xiph.org/releases/vorbis/libvorbis-1.3.7.tar.xz \
	libvorbis-1.3.7.tar.xz b33cc4934322bcbf6efcbacf49e3ca01aadbea4114ec9589d1b1e9d20f72954b

[ -d wasi-sdk-34.0-x86_64-linux ] || tar xzf dl/wasi-sdk-34.0-x86_64-linux.tar.gz
[ -d wasmtime-v51.0.1-x86_64-linux ] || tar xJf dl/wasmtime-v51.0.1-x86_64-linux.tar.xz
ln -sfn wasi-sdk-34.0-x86_64-linux wasi-sdk
ln -sfn wasmtime-v51.0.1-x86_64-linux wasmtime
echo "WASI_SDK=$DIR/wasi-sdk WASMTIME=$DIR/wasmtime/wasmtime ZLIB_TARBALL=$DIR/dl/zlib-1.3.1.tar.gz"
