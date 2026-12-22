/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef WEIDU_COMMANDS_H
#define WEIDU_COMMANDS_H

/* Does command match pattern from its first to its last character? In pattern
 *   %p  is a path below the current folder: names with dots, separated by single slashes; no "." or ".." (up to 255)
 *   %r  is what WeiDU is to look for: a name, or a pattern with . ^ $ * and \  (1 to 64 characters)
 * and everything else is itself. parts gets what the first two of them stood for (each 256 bytes, or NULL). */
int commandMatches(const char* command, const char* pattern, char parts[2][256]);

#endif
