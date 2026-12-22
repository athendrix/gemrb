/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * WeiDU hands its mods' shell commands to the installer, which knows a few by heart. There is no shell and no quoting
 * to get wrong: a command is one of the patterns, character for character, or it is refused. */
#include "commands.h"

#include <string.h>

static int nameChar(char c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

/* the length of the longest path at s, 0: none */
static size_t pathLength(const char* s)
{
	size_t len = 0;
	while (1) {
		size_t part = 0;
		int other = 0; /* anything but dots */
		for (; nameChar(s[len + part]) || s[len + part] == '.'; part++) other |= s[len + part] != '.';
		if (!part || !other || len + part > 255) return 0;
		len += part;
		if (s[len] != '/') return len;
		len++;
	}
}

int commandMatches(const char* command, const char* pattern, char parts[2][256])
{
	int part = 0;
	for (; *pattern; pattern++) {
		if (*pattern != '%') {
			if (*command != *pattern) return 0;
			command++;
			continue;
		}
		size_t len = 0;
		if (*++pattern == 'p') {
			len = pathLength(command);
		} else if (*pattern == 'r') {
			while (len <= 64 && (nameChar(command[len]) || (command[len] && strchr(".^$*\\", command[len])))) len++;
			if (len > 64) return 0;
		}
		if (!len) return 0;
		if (parts && part < 2) {
			memcpy(parts[part], command, len);
			parts[part][len] = 0;
		}
		part++;
		command += len;
	}
	return !*command;
}
