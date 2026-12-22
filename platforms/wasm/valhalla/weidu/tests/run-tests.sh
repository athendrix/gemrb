#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# The installers' own tests, natively and with the sanitizers: run-tests.sh [WORK_DIR]. Needs gcc (CC) and zlib.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${1:-$(mktemp -d)}"
rm -rf "$WORK"
mkdir -p "$WORK"/{zips,layer/Folder,scratch}
[ -n "${1:-}" ] || trap 'rm -rf "$WORK"' EXIT
printf 'from the layer' > "$WORK/layer/Folder/A.txt"
python3 -I "$HERE/make-zips.py" "$WORK/zips"
"${CC:-gcc}" -g -O1 -Wall -Wextra -Werror -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all -I"$HERE/.." -o "$WORK/test" \
	"$HERE/installer-test.c" "$HERE/../"{commands,sha256,unzip,vfs}.c -lz
"$WORK/test" "$WORK"
