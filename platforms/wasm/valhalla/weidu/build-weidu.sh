#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Builds WeiDU as a Valhalla installer's module (fork/VALHALLA.md, "WeiDU in the sandbox"):
#
#   build-weidu.sh WORK_DIR OUT.wasm [EET_OUT.wasm]
#
# OUT.wasm installs a mod as a layer (main.c, pack-5e-installer.sh), EET_OUT.wasm makes the EET game (eet.c,
# pack-eet-installer.sh).
#
# WeiDU 251 is compiled to OCaml bytecode, and OCaml 4.14.2's bytecode interpreter, with this folder's files around it,
# to wasm32-wasip1. OCaml values are 64 bits wide there although pointers are 32 (ocaml/m.h, ocaml/runtime.patch), so
# WeiDU computes exactly as the native 64-bit program does.
#
# Everything is built from the commits pinned below, exported from local clones into WORK_DIR (deleted first).
# Environment:
#   WEIDU_SRC, OCAML_SRC, ELKHOUND_SRC   clones holding those commits (default ~/tools/weidu-src/{src,ocaml-src,elkhound-src})
#   OCAML_BIN     ocamlc, ocamllex and ocamlyacc of an OCaml 4.14.2 made with `./configure --disable-force-safe-string`
#                 (WeiDU changes strings in place; default ~/tools/ocaml-unsafe/bin). Its runtime headers are used too.
#   ELKHOUND      the elkhound parser generator, built from ELKHOUND_SRC (default ~/tools/weidu-src/bin/elkhound)
#   WASI_SDK      default ~/tools/wasi-sdk (34.0)
#   JOBS          default: the machine's processors
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
# shellcheck source=platforms/wasm/valhalla/weidu/sources.sh
. "$HERE/sources.sh"
usage="usage: build-weidu.sh WORK_DIR OUT.wasm [EET_OUT.wasm]"
WORK="${1:?$usage}"
OUT="$(realpath -m "${2:?$usage}")"
EET_OUT="${3:+$(realpath -m "$3")}"
OCAML_BIN="${OCAML_BIN:-$HOME/tools/ocaml-unsafe/bin}"
ELKHOUND="${ELKHOUND:-$HOME/tools/weidu-src/bin/elkhound}"
WASI_SDK="${WASI_SDK:-$HOME/tools/wasi-sdk}"
JOBS="${JOBS:-$(nproc)}"
[ "$("$OCAML_BIN/ocamlc" -version)" = 4.14.2 ] || { echo "OCAML_BIN has no OCaml 4.14.2" >&2; exit 1; }
"$OCAML_BIN/ocamlc" -config | grep -qx "safe_string: false" || { echo "that OCaml forces safe strings" >&2; exit 1; }
[ -x "$ELKHOUND" ] || { echo "no elkhound at $ELKHOUND" >&2; exit 1; }
[ -x "$WASI_SDK/bin/clang" ] || { echo "no wasi-sdk at $WASI_SDK (run fetch-tools.sh)" >&2; exit 1; }

rm -rf "$WORK"
mkdir -p "$WORK"/{weidu,ocaml,gen,obj}
WORK="$(cd "$WORK" && pwd)"
exportSource weidu "$WORK/weidu"
patch -s -p1 -d "$WORK/weidu" < "$HERE/weidu.patch"
exportSource ocaml "$WORK/ocaml" runtime otherlibs/unix otherlibs/str

echo "WeiDU to bytecode"
mkdir -p "$WORK/weidu/obj/x86_LINUX" "$WORK/weidu/obj/.depend" "$WORK/bin"
# elkhound's tables follow the addresses of its objects: without address randomisation they are the same every time
printf '#!/bin/sh\nexec setarch -R %q "$@"\n' "$(realpath "$ELKHOUND")" > "$WORK/bin/elkhound"
chmod +x "$WORK/bin/elkhound"
(
	cd "$WORK/weidu"
	export PATH="$WORK/bin:$PATH"
	# -j1: the Makefile's generated parsers lack dependencies
	make weidu NATIVECAML= OCAMLDIR="$OCAML_BIN" COMPILEFLAGS="-w -a -unsafe-string -g" LINKFLAGS="-unsafe-string"
) > "$WORK/weidu.log" 2>&1 || { tail -20 "$WORK/weidu.log" >&2; exit 1; }
# the program's modules in the order the Makefile linked them
modules="$(grep -oE 'obj/x86_LINUX/[A-Za-z0-9_]+\.cmo' <(grep -E 'batList\.cmo .*main\.cmo' "$WORK/weidu.log" | tail -1))"
[ "$(wc -w <<< "$modules")" -eq 75 ] || { echo "expected 75 modules in WeiDU's link command" >&2; exit 1; }
# shellcheck disable=SC2086
(cd "$WORK/weidu" && "$OCAML_BIN/ocamlc" -unsafe-string -output-obj -o "$WORK/gen/weidu_bc.c" unix.cma str.cma $modules)

echo "OCaml's interpreter to WebAssembly"
RT="$WORK/ocaml/runtime"
patch -s -p1 -d "$WORK/ocaml" < "$HERE/ocaml/runtime.patch"
cp "$HERE/ocaml/build_config.h" "$RT/"
# headers its Makefile generates; the machine's own (m.h, s.h) are this port's
cp "$OCAML_BIN/../lib/ocaml/caml/"{jumptbl.h,opnames.h,version.h} "$HERE/ocaml/"{m.h,s.h} "$RT/caml/"
RUNTIME="interp misc stacks fix_code startup_aux startup_byt freelist major_gc minor_gc memory alloc roots_byt
	globroots fail_byt signals signals_byt printexc backtrace_byt backtrace compare ints eventlog floats str array io
	extern intern hash sys meta parsing gc_ctrl md5 obj lexing callback debugger weak compact finalise custom dynlink
	afl unix bigarray memprof domain skiplist codefrag"
UNIX="access channels chdir close closedir cst2constr errmsg exit ftruncate getcwd gettimeofday gmtime lseek mkdir
	open opendir read readdir rename rewinddir rmdir sleep stat time unixsupport unlink write"
ZLIB="zlib adler32 inflate uncompr inftrees zutil inffast crc32 compress deflate trees"
PORT="vfs nix_wasm unix_extra"
LAYER="main derived"
EET="eet runs commands unzip sha256 convert"
FLAGS=(--target=wasm32-wasip1 -O3 -fno-strict-aliasing -fwrapv -fwrapv-pointer
	-mllvm -wasm-enable-sjlj -mllvm -wasm-use-legacy-eh=false -D_WASI_EMULATED_SIGNAL
	-DCAMLDLLIMPORT= -Werror=implicit-function-declaration
	-I"$RT" -I"$WORK/ocaml/otherlibs/unix" -I"$WORK/weidu/zlib" -I"$WORK/weidu/xdiff" -I"$HERE")
OLD=(-w -Wno-incompatible-function-pointer-types -Wno-int-conversion) # the imported code's warnings are its authors'
commands="$WORK/commands"
: > "$commands"
objects=()
compile() { # NAME SOURCE [flags...]
	local object="$WORK/obj/$1.o" source="$2"
	shift 2
	objects+=("$object")
	printf '%q ' "$WASI_SDK/bin/clang" "${FLAGS[@]}" "$@" -c "$source" -o "$object" >> "$commands"
	echo >> "$commands"
}
sources=("$RT"/*.c)
for f in $RUNTIME; do
	files=()
	case "$f" in sys | unix | io) files=(-include "$HERE/vfs.h") ;; esac
	compile "rt_$f" "$RT/$f.c" -DCAML_NAME_SPACE "${OLD[@]}" "${files[@]}"
done
for f in $UNIX; do
	compile "unix_$f" "$WORK/ocaml/otherlibs/unix/$f.c" "${OLD[@]}" -include "$HERE/vfs.h"
	sources+=("$WORK/ocaml/otherlibs/unix/$f.c")
done
compile str "$WORK/ocaml/otherlibs/str/strstubs.c" "${OLD[@]}"
for f in $ZLIB; do compile "zlib_$f" "$WORK/weidu/zlib/$f.c" "${OLD[@]}"; done
for f in "$WORK"/weidu/xdiff/*.c; do compile "xdiff_$(basename "$f" .c)" "$f" "${OLD[@]}"; done
compile xdiff_stubs "$WORK/weidu/src/xdiff.c" "${OLD[@]}"
for f in $PORT; do
	compile "port_$f" "$HERE/$f.c" -Wall -Wextra -Werror
	sources+=("$HERE/$f.c")
done
shared=("${objects[@]}")
objects=()
for f in $LAYER; do compile "layer_$f" "$HERE/$f.c" -Wall -Wextra -Werror; done
layer=("${objects[@]}")
objects=()
for f in $EET; do
	case "$f" in
		convert) compile eet_convert "$HERE/../converter/convert.c" -Wall -Wextra -Werror -DEET_INSTALLER -include "$HERE/vfs.h" ;;
		*) compile "eet_$f" "$HERE/$f.c" -Wall -Wextra -Werror ;;
	esac
done
eet=("${objects[@]}")
objects=("${shared[@]}")
sources+=("$WORK/ocaml/otherlibs/str/strstubs.c" "$WORK/weidu/src/xdiff.c" "$WORK/weidu/zlib/zlib.c")
python3 -I "$HERE/make-prims.py" "$WORK/gen/weidu_bc.c" "$RT" "$WORK/gen" "${sources[@]}" > "$WORK/prims.log"
compile prims "$WORK/gen/prims.c" "${OLD[@]}"
compile code "$WORK/gen/code.c" "${OLD[@]}"
xargs -P "$JOBS" -d '\n' -n 1 sh -c < "$commands"
link() { # OUT.wasm OBJECTS...
	# 16 MiB of stack: WeiDU's parsers recurse deeply (Valhalla's converters may have as much)
	"$WASI_SDK/bin/clang" --target=wasm32-wasip1 -o "$1" "${objects[@]}" "${@:2}" -lsetjmp -lwasi-emulated-signal \
		-Wl,-z,stack-size=16777216 -Wl,--stack-first
	"$WASI_SDK/bin/llvm-strip" "$1"
	ls -l "$1"
}
link "$OUT" "${layer[@]}"
[ -z "$EET_OUT" ] || link "$EET_OUT" "${eet[@]}"
