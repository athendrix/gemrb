/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* wasm32-wasip1 with 64-bit OCaml values: "value" is int64_t although pointers are 32 bits wide, so OCaml ints keep
   the 63 bits they have in the native 64-bit WeiDU and strings may be larger than 16 MiB. */
#define ARCH_SIXTYFOUR   1
#define ARCH_WIDE_VALUES 1
#undef ARCH_BIG_ENDIAN
#undef ARCH_ALIGN_DOUBLE
#undef ARCH_ALIGN_INT64
#define SIZEOF_INT      4
#define SIZEOF_LONG     4
#define SIZEOF_PTR      4
#define SIZEOF_SHORT    2
#define SIZEOF_LONGLONG 8
#undef NAKED_POINTERS_CHECKER
#define NAKED_POINTERS             1
#define PROFINFO_WIDTH             0
#define FLAT_FLOAT_ARRAY           1
#define SUPPORTS_ALIGNED_ATTRIBUTE 1
