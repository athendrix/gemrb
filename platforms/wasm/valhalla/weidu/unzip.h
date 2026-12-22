/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef WEIDU_UNZIP_H
#define WEIDU_UNZIP_H

/* Unpacks the zip file archive (a path of vfs.h) into the folder to: only the file only, or (only NULL) all but the
 * file skip. to NULL: only looks. How many files matched, or -1 with a message in why: nothing is said for sure about
 * the files made until then. */
int unzip(const char* archive, const char* only, const char* skip, const char* to, const char** why);

#endif
