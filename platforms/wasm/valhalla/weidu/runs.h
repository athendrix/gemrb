/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * WeiDU as often as needed in the sandbox's one process, also from within a run (runs.c). */
#ifndef WEIDU_RUNS_H
#define WEIDU_RUNS_H

/* First thing in main, before anything allocates memory or opens a file. */
void runsStart(void);
/* Runs WeiDU from a clean start, its folder folder (NULL: the current one): what it exited with. */
int runWeidu(char** args, const char* folder);
/* Memory for the installer itself that no run resets (its globals start anew in each); zero at first. */
enum { RUNS_KEPT = 64 << 10 };
void* runsKept(void);

/* WeiDU ends here (ocaml/runtime.patch, caml_sys_exit); does not come back while it runs under runWeidu. */
void installerExit(int status);

#endif
