#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Builds the C libraries the Valhalla client module decodes game data with, as static wasm32-wasip1
# libraries in BUILD_DIR/clientlibs (fork/CLIENT.md, M5): libpng (PNGImporter: the demo's cursors
# and windows), FreeType (TTFImporter: the demo's fonts), libogg and libvorbis (OGGReader: the
# demo's sounds and the EE games' music). Uses the zlib build.sh made.
#
#   build-client-libs.sh [BUILD_DIR]     (default: build-wasm next to the source tree)
#
# Environment: WASI_SDK as for build.sh; LIBS_DL, the directory with the tarballs fetch-tools.sh
# downloads and checks (default ~/tools/dl); JOBS (default 2).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../.." && pwd)"
BUILD="${1:-$SRC/../build-wasm}"
WASI_SDK="${WASI_SDK:-$HOME/tools/wasi-sdk}"
LIBS_DL="${LIBS_DL:-$HOME/tools/dl}"
JOBS="${JOBS:-2}"
[ -f "$BUILD/zlib/lib/libz.a" ] || { echo "run build.sh $BUILD first" >&2; exit 1; }
BUILD="$(cd "$BUILD" && pwd)"
OUT="$BUILD/clientlibs"
CC="$WASI_SDK/bin/clang"
AR="$WASI_SDK/bin/llvm-ar"
# libpng and FreeType report errors with longjmp: setjmp on WebAssembly's exception handling, which
# needs -lsetjmp when linking
CFLAGS=(--target=wasm32-wasip1 -O2 -fwasm-exceptions -mllvm -wasm-use-legacy-eh=false -mllvm -wasm-enable-sjlj -msimd128
	-Wno-unused-command-line-argument -I"$BUILD/zlib/include")
mkdir -p "$OUT/lib" "$OUT/include" "$OUT/src"

# the SHA-256s fetch-tools.sh pins, checked again before anything is unpacked
sha256_of() {
	case "$1" in
		libpng-1.6.44.tar.xz) echo 60c4da1d5b7f0aa8d158da48e8f8afa9773c1c8baa5d21974df61f1886b8ce8e ;;
		freetype-2.13.3.tar.xz) echo 0550350666d427c74daeb85d5ac7bb353acba5f76956395995311a9c6f063289 ;;
		libogg-1.3.5.tar.gz) echo 0eb4b4b9420a0f51db142ba3f9c64b333f826532dc0f48c6410ae51f4799b664 ;;
		libvorbis-1.3.7.tar.xz) echo b33cc4934322bcbf6efcbacf49e3ca01aadbea4114ec9589d1b1e9d20f72954b ;;
	esac
}

unpack() { # tarball dir
	if [ ! -d "$OUT/src/$2" ]; then
		echo "$(sha256_of "$1")  $LIBS_DL/$1" | sha256sum -c --quiet - || { echo "checksum mismatch: $LIBS_DL/$1" >&2; exit 1; }
		mkdir -p "$OUT/src/$2.tmp"
		tar xf "$LIBS_DL/$1" -C "$OUT/src/$2.tmp" --strip-components=1
		mv "$OUT/src/$2.tmp" "$OUT/src/$2"
	fi
}

archive() { # lib-name srcdir objdir extra-flags... -- sources...
	local name="$1" dir="$2" obj="$3"
	shift 3
	local flags=()
	while [ "$1" != "--" ]; do flags+=("$1"); shift; done
	shift
	mkdir -p "$obj"
	local objs=() running=0
	for f in "$@"; do
		local o="$obj/$(echo "$f" | tr / _).o"
		objs+=("$o")
		[ -f "$o" ] && continue
		"$CC" "${flags[@]}" -c "$dir/$f" -o "$o" &
		running=$((running + 1))
		if [ "$running" -ge "$JOBS" ]; then
			wait -n
			running=$((running - 1))
		fi
	done
	while [ "$running" -gt 0 ]; do
		wait -n # fails (and the script stops) when a compile did
		running=$((running - 1))
	done
	rm -f "$OUT/lib/lib$name.a"
	"$AR" rcs "$OUT/lib/lib$name.a" "${objs[@]}"
}

# libpng: the reader and the little the writer needs to link; libpng's prebuilt configuration
if [ ! -f "$OUT/lib/libpng16.a" ]; then
	unpack libpng-1.6.44.tar.xz libpng
	P="$OUT/src/libpng"
	cp "$P/scripts/pnglibconf.h.prebuilt" "$P/pnglibconf.h"
	archive png16 "$P" "$OUT/obj/png" "${CFLAGS[@]}" -DPNG_ARM_NEON_OPT=0 -I"$P" -- \
		png.c pngerror.c pngget.c pngmem.c pngpread.c pngread.c pngrio.c pngrtran.c pngrutil.c \
		pngset.c pngtrans.c pngwio.c pngwrite.c pngwtran.c pngwutil.c
	cp "$P/png.h" "$P/pngconf.h" "$P/pnglibconf.h" "$OUT/include/"
fi

# FreeType: the modules a TrueType font needs (no bitmap, Type 1 or CFF fonts, no compressed fonts)
if [ ! -f "$OUT/lib/libfreetype.a" ]; then
	unpack freetype-2.13.3.tar.xz freetype
	F="$OUT/src/freetype"
	mkdir -p "$OUT/obj/ftconfig/freetype/config"
	cat > "$OUT/obj/ftconfig/freetype/config/ftmodule.h" <<-'EOF'
		FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
		FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
		FT_USE_MODULE( FT_Module_Class, psnames_module_class )
		FT_USE_MODULE( FT_Renderer_Class, ft_smooth_renderer_class )
	EOF
	archive freetype "$F" "$OUT/obj/freetype" "${CFLAGS[@]}" -DFT2_BUILD_LIBRARY \
		-DFT_CONFIG_MODULES_H='<freetype/config/ftmodule.h>' -DFT_CONFIG_OPTION_SYSTEM_ZLIB \
		-I"$OUT/obj/ftconfig" -I"$F/include" -- src/gzip/ftgzip.c \
		src/base/ftbase.c src/base/ftinit.c src/base/ftsystem.c src/base/ftdebug.c \
		src/base/ftbitmap.c src/base/ftglyph.c src/base/ftmm.c \
		src/truetype/truetype.c src/sfnt/sfnt.c src/psnames/psnames.c src/smooth/smooth.c
	cp -r "$F/include/ft2build.h" "$F/include/freetype" "$OUT/include/"
	cp "$OUT/obj/ftconfig/freetype/config/ftmodule.h" "$OUT/include/freetype/config/"
fi

# libogg and libvorbis (with vorbisfile)
if [ ! -f "$OUT/lib/libvorbis.a" ]; then
	unpack libogg-1.3.5.tar.gz libogg
	O="$OUT/src/libogg"
	cat > "$O/include/ogg/config_types.h" <<-'EOF'
		#ifndef __CONFIG_TYPES_H__
		#define __CONFIG_TYPES_H__
		#include <stdint.h>
		typedef int16_t ogg_int16_t;
		typedef uint16_t ogg_uint16_t;
		typedef int32_t ogg_int32_t;
		typedef uint32_t ogg_uint32_t;
		typedef int64_t ogg_int64_t;
		typedef uint64_t ogg_uint64_t;
		#endif
	EOF
	archive ogg "$O" "$OUT/obj/ogg" "${CFLAGS[@]}" -I"$O/include" -- src/bitwise.c src/framing.c
	unpack libvorbis-1.3.7.tar.xz libvorbis
	V="$OUT/src/libvorbis"
	archive vorbis "$V" "$OUT/obj/vorbis" "${CFLAGS[@]}" -I"$O/include" -I"$V/include" -I"$V/lib" -- \
		lib/mdct.c lib/smallft.c lib/block.c lib/envelope.c lib/window.c lib/lsp.c lib/lpc.c \
		lib/analysis.c lib/synthesis.c lib/psy.c lib/info.c lib/floor1.c lib/floor0.c lib/res0.c \
		lib/mapping0.c lib/registry.c lib/codebook.c lib/sharedbook.c lib/lookup.c lib/bitrate.c
	archive vorbisfile "$V" "$OUT/obj/vorbisfile" "${CFLAGS[@]}" -I"$O/include" -I"$V/include" -- \
		lib/vorbisfile.c
	mkdir -p "$OUT/include/ogg" "$OUT/include/vorbis"
	cp "$O/include/ogg/"*.h "$OUT/include/ogg/"
	cp "$V/include/vorbis/"*.h "$OUT/include/vorbis/"
fi
ls -l "$OUT/lib"
