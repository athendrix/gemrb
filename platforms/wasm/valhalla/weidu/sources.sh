# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
# shellcheck shell=bash

# The sources the installer's module is built from, pinned by commit (sourced by build-weidu.sh and
# pack-5e-installer.sh):
#   weidu     https://github.com/WeiDUorg/weidu     v251.00
#   ocaml     https://github.com/ocaml/ocaml        4.14.2
#   elkhound  https://github.com/WeiDUorg/elkhound  (generates one of WeiDU's parsers)

# findSource NAME: sets clone and commit, and checks that the clone has it
findSource() {
	case "$1" in
		weidu) clone="${WEIDU_SRC:-$HOME/tools/weidu-src/src}" commit=5d94cb73661d74a6fd5126ede39c4c7b3748e188 ;;
		ocaml) clone="${OCAML_SRC:-$HOME/tools/weidu-src/ocaml-src}" commit=8eb41f72ded84df884c3671734c947f612091f84 ;;
		elkhound) clone="${ELKHOUND_SRC:-$HOME/tools/weidu-src/elkhound-src}" commit=b8f5589de119c89b36b1fc21d2f51c4a942ee3a8 ;;
		*) echo "no source $1" >&2; return 1 ;;
	esac
	git -C "$clone" cat-file -e "$commit^{commit}" 2> /dev/null || { echo "$clone lacks the commit $commit of $1" >&2; return 1; }
}

# exportSource NAME OUT_DIR [PATH...]: the files of its pinned commit (all of them, or those paths)
exportSource() {
	local clone commit
	findSource "$1"
	git -C "$clone" archive --format=tar "$commit" -- "${@:3}" | tar -x -C "$2"
}

# archiveSource NAME OUT_DIR: all of them as OUT_DIR/NAME-<commit>.tar.gz, the same bytes every time
archiveSource() {
	local clone commit
	findSource "$1"
	git -C "$clone" archive --format=tar --prefix="$1/" "$commit" | gzip -9n > "$2/$1-${commit:0:12}.tar.gz"
}

# EET 15.0's EET/other/EET_functions.tph
export EET_FUNCTIONS_SHA256=0f2e9a1364530d9649fdf08d27fb97de34a98960667fb94c44bfddead29f2d2e
