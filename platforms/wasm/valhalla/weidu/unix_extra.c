/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The rest of OCaml's unix library that WeiDU touches, for a machine with one process and no users. */
#define CAML_INTERNALS
#include <caml/alloc.h>
#include <caml/memory.h>
#include <caml/mlvalues.h>

CAMLprim value unix_times(value unit)
{
	(void) unit;
	value res = caml_alloc_small(4 * Double_wosize, Double_array_tag);
	for (int i = 0; i < 4; i++) Store_double_flat_field(res, i, 0.0);
	return res;
}

CAMLprim value unix_environment(value unit)
{
	(void) unit;
	return Atom(0);
}

CAMLprim value unix_environment_unsafe(value unit)
{
	(void) unit;
	return Atom(0);
}

CAMLprim value unix_getpid(value unit)
{
	(void) unit;
	return Val_int(1);
}

CAMLprim value unix_isatty(value fd)
{
	(void) fd;
	return Val_false;
}

CAMLprim value unix_chmod(value path, value perm)
{
	(void) path;
	(void) perm;
	return Val_unit;
}

CAMLprim value unix_has_symlink(value unit)
{
	(void) unit;
	return Val_false;
}

/* The sandbox's clocks only count how often they were read: processor time is 0. */
#include <time.h>
clock_t clock(void)
{
	return 0;
}

int getpid(void)
{
	return 1;
}

/* The interpreter's hook for ocamldebug, which needs sockets. */
opcode_t caml_debugger_saved_instruction(code_t pc)
{
	(void) pc;
	return 0;
}

/* Called once as the library starts, for the addresses it names; there are no sockets to use them. */
#include <caml/fail.h>
#include <string.h>
CAMLprim value unix_inet_addr_of_string(value text)
{
	if (strchr(String_val(text), ':')) caml_failwith("inet_addr_of_string");
	value res = caml_alloc_string(4);
	memset(Bytes_val(res), 0, 4);
	return res;
}

/* Unix.system, WeiDU's AT_* actions: "/bin/sh -c COMMAND" is the installer's to answer (main.c), at once. */
extern int installerCommand(const char* command);
static int lastStatus;

CAMLprim value unix_spawn(value program, value args, value environment, value usePath, value redirect)
{
	(void) environment;
	(void) usePath;
	(void) redirect;
	if (strcmp(String_val(program), "/bin/sh") || Wosize_val(args) != 3) caml_failwith("no programs in the sandbox");
	lastStatus = installerCommand(String_val(Field(args, 2)));
	return Val_int(2);
}

CAMLprim value unix_waitpid(value flags, value pid)
{
	(void) flags;
	(void) pid;
	CAMLparam0();
	CAMLlocal2(result, status);
	status = caml_alloc_small(1, 0); /* WEXITED */
	Field(status, 0) = Val_int(lastStatus);
	result = caml_alloc_small(2, 0);
	Field(result, 0) = Val_int(2);
	Field(result, 1) = status;
	CAMLreturn(result);
}
