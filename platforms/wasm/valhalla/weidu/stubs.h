/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <caml/fail.h>
#include <caml/mlvalues.h>
#include <stdio.h>
/* A primitive of a library WeiDU links but the sandbox has no use for (sockets, processes): calling it fails loudly. */
_Noreturn static void missing(const char* name)
{
	char text[128];
	snprintf(text, sizeof(text), "%s is not available in the sandbox", name);
	caml_failwith(text);
}
static value unused(value a)
{
	(void) a;
	missing("an unused primitive");
}
