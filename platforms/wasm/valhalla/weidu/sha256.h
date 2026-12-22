/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef WEIDU_SHA256_H
#define WEIDU_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
	uint32_t h[8];
	uint64_t size;
	uint8_t block[64];
} Sha256;

void sha256Start(Sha256* s);
void sha256Add(Sha256* s, const void* data, size_t size);
/* lower-case hex */
void sha256End(Sha256* s, char hex[65]);

#endif
