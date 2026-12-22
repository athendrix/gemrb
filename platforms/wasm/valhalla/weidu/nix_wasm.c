/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* nix.c and fcase.c for the sandbox: no users, and vfs.c's index resolves letter case and copies files */
#include "vfs.h"

#include <caml/alloc.h>
#include <caml/fail.h>
#include <caml/memory.h>
#include <caml/mlvalues.h>
#include <stdlib.h>
#include <string.h>

CAMLprim value get_user_home_dir(value unit)
{
	(void) unit;
	return caml_copy_string("/home");
}

CAMLprim value fcase(value path)
{
	CAMLparam1(path);
	CAMLlocal1(result);
	char* out = malloc(caml_string_length(path) + 3);
	if (!out) caml_raise_out_of_memory();
	result = vfs_case_path(String_val(path), out) ? caml_copy_string(out) : path;
	free(out);
	CAMLreturn(result);
}

CAMLprim value weidu_clone(value from, value to)
{
	return Val_bool(!vfs_clone(String_val(from), String_val(to)));
}
