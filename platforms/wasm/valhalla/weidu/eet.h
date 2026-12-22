/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Between EET's installer (eet.c) and the converter it ends with (../converter/convert.c). */
#ifndef WEIDU_EET_H
#define WEIDU_EET_H

/* Checks EET's files in /game and puts the engine (/engine) and what GemRB reads of them into the rune. */
int eetConvert(void);
/* The file at path (vfs.h), with append at its end when not NULL, becomes the rune's file to. */
int eetPut(const char* path, const char* to, const char* append);

#endif
