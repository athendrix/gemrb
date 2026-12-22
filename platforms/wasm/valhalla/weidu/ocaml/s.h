/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* wasm32-wasip1 (wasi-libc): no processes, sockets, signals or users. */
#define OCAML_OS_TYPE     "Unix"
#define HAS_C99_FLOAT_OPS 1
#define HAS_WORKING_FMA   1
#define HAS_WORKING_ROUND 1
#define HAS_STDINT_H      1
#define HAS_UNISTD        1
#define HAS_DIRENT        1
#define HAS_REWINDDIR     1
#define HAS_GETCWD        1
#define HAS_GETTIMEOFDAY  1
#define HAS_MKTIME        1
#define HAS_LOCALE_H      1
#define HAS_FFS           1
