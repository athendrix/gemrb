/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Files of the mod that are changed copies of the game's own (the monsters' natural weapons): the installer holds only
 * the changes, and the copies are made here from the player's game. make-derived.py writes the list:
 *
 *   file PATH SIZE CRC32 SOURCE SOURCESIZE SOURCECRC32     PATH in the game folder, SOURCE a resource (NAME.ITM)
 *   copy OFFSET LENGTH                                     bytes of the source
 *   data HEX                                               bytes of the installer
 *
 * A source or a result with another checksum ends the run: the installer was made for another game. */
#include "derived.h"

#include "vfs.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

enum { MAX_FILE = 1 << 20,
       MAX_KEY = 64 << 20,
       MAX_LINE = 1 << 16,
       MAX_NAME = 256 };

static uint8_t* key;
static size_t keySize;

_Noreturn static void bad(const char* what, const char* name)
{
	fprintf(stderr, "error: %s: %s\n", name, what);
	exit(1);
}

static uint32_t u32(const uint8_t* p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24;
}

static uint32_t u16(const uint8_t* p)
{
	return p[0] | p[1] << 8;
}

static void readAt(int fd, uint64_t offset, void* buf, size_t size, const char* name)
{
	if (lseek(fd, (off_t) offset, SEEK_SET) < 0) bad("cannot read", name);
	for (size_t at = 0; at < size;) {
		ssize_t got = read(fd, (char*) buf + at, size - at);
		if (got <= 0) bad("ends too early", name);
		at += (size_t) got;
	}
}

/* A file of the game, whole, or NULL if there is none. */
static uint8_t* readWhole(const char* path, size_t max, size_t* size)
{
	struct stat st;
	char spelled[MAX_NAME + 32]; /* as the game's folder spells it */
	int fd = strlen(path) < MAX_NAME && vfs_case_path(path, spelled) ? open(spelled, O_RDONLY) : -1;
	if (fd < 0) return NULL;
	if (fstat(fd, &st) || st.st_size < 0 || (uint64_t) st.st_size > max) bad("too large", path);
	*size = (size_t) st.st_size;
	uint8_t* data = malloc(*size + 1);
	if (!data) bad("out of memory", path);
	readAt(fd, 0, data, *size, path);
	close(fd);
	return data;
}

static uint32_t resourceType(const char* name)
{
	static const struct {
		const char* ext;
		uint32_t type;
	} types[] = { { ".itm", 0x3ed }, { ".spl", 0x3ee }, { ".cre", 0x3f1 }, { ".2da", 0x3f4 } };
	const char* dot = strrchr(name, '.');
	for (size_t i = 0; dot && i < sizeof(types) / sizeof(*types); i++) {
		if (!strcasecmp(dot, types[i].ext)) return types[i].type;
	}
	bad("not a kind of resource this can read", name);
}

static uint8_t* fromBiff(uint32_t locator, const char* name, size_t* size)
{
	uint32_t bif = locator >> 20, index = locator & 0x3fff;
	uint32_t count = u32(key + 8), table = u32(key + 16);
	if (bif >= count || table + 12ull * count > keySize) bad("the KEY's table of archives is damaged", name);
	const uint8_t* entry = key + table + 12 * bif;
	uint32_t at = u32(entry + 4), len = u16(entry + 8);
	if (at + (uint64_t) len > keySize || !len || len >= MAX_NAME) bad("the KEY's archive name is damaged", name);
	char path[MAX_NAME + 8] = "/game/";
	size_t base = strlen(path);
	for (uint32_t i = 0; i < len; i++) path[base + i] = key[at + i] == '\\' ? '/' : (char) key[at + i];
	path[base + len] = 0;
	char spelled[MAX_NAME + 32];
	int fd = vfs_case_path(path, spelled) ? open(spelled, O_RDONLY) : -1;
	if (fd < 0) bad("the archive is missing", path);
	uint8_t head[20], file[16];
	readAt(fd, 0, head, sizeof(head), path);
	if (memcmp(head, "BIFFV1  ", 8)) bad("not a plain BIFF archive", path);
	uint32_t files = u32(head + 8), offset = u32(head + 16);
	if (index >= files) bad("the archive has no such file", path);
	readAt(fd, offset + 16ull * index, file, sizeof(file), path);
	*size = u32(file + 8);
	if (*size > MAX_FILE) bad("too large", name);
	uint8_t* data = malloc(*size + 1);
	if (!data) bad("out of memory", name);
	readAt(fd, u32(file + 4), data, *size, path);
	close(fd);
	return data;
}

static uint8_t* readResource(const char* name, size_t* size)
{
	uint32_t type = resourceType(name);
	size_t nameLen = (size_t) (strrchr(name, '.') - name);
	if (!nameLen || nameLen > 8 || strchr(name, '/')) bad("not a resource name", name);
	char path[MAX_NAME];
	snprintf(path, sizeof(path), "/game/override/%s", name);
	uint8_t* data = readWhole(path, MAX_FILE, size);
	if (data) return data;
	if (!key) {
		key = readWhole("/game/chitin.key", MAX_KEY, &keySize);
		if (!key || keySize < 24 || memcmp(key, "KEY V1  ", 8)) bad("missing, or not a KEY file", "chitin.key");
	}
	uint32_t count = u32(key + 12), table = u32(key + 20);
	if (table + 14ull * count > keySize) bad("its table of resources is damaged", "chitin.key");
	char want[8] = { 0 };
	memcpy(want, name, nameLen);
	for (uint32_t i = 0; i < count; i++) {
		const uint8_t* entry = key + table + 14 * i;
		if (u16(entry + 8) == type && !strncasecmp((const char*) entry, want, 8)) return fromBiff(u32(entry + 10), name, size);
	}
	bad("the game has no such resource", name);
}

static uint32_t checksum(const uint8_t* data, size_t size)
{
	return (uint32_t) crc32(crc32(0, NULL, 0), data, (uInt) size);
}

static int hexDigit(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
								       -1;
}

static void makeFolders(char* path)
{
	for (char* p = path + strlen("/game/"); (p = strchr(p, '/')); p++) {
		*p = 0;
		if (mkdir(path, 0777) && errno != EEXIST) bad(strerror(errno), path);
		*p = '/';
	}
}

static void writeFile(const char* rel, const uint8_t* data, size_t size)
{
	char path[MAX_NAME + 8];
	snprintf(path, sizeof(path), "/game/%s", rel);
	makeFolders(path);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (fd < 0) bad(strerror(errno), path);
	for (size_t at = 0; at < size;) {
		ssize_t put = write(fd, data + at, size - at);
		if (put <= 0) bad("cannot write", path);
		at += (size_t) put;
	}
	close(fd);
}

unsigned derivedMake(const char* listPath)
{
	FILE* list = fopen(listPath, "r");
	if (!list) return 0; /* a mod without such files */
	static char line[MAX_LINE], path[MAX_NAME], source[MAX_NAME];
	static uint8_t out[MAX_FILE];
	uint8_t* from = NULL;
	size_t fromSize = 0, at = 0, size = 0;
	unsigned crc = 0, made = 0;
	int more = 1;
	while (more) {
		more = fgets(line, sizeof(line), list) != NULL;
		if (more && !strchr(line, '\n')) bad("a line is too long", listPath);
		if (!more || !strncmp(line, "file ", 5)) {
			if (from) {
				if (at != size || checksum(out, size) != crc) bad("is not the file the installer was made with", path);
				writeFile(path, out, size);
				made++;
				free(from);
				from = NULL;
			}
			if (!more) break;
			size_t wantSize;
			unsigned wantCrc;
			if (sscanf(line, "file %255s %zu %x %255s %zu %x", path, &size, &crc, source, &wantSize, &wantCrc) != 6 || size > MAX_FILE) bad("a damaged line", listPath);
			from = readResource(source, &fromSize);
			if (fromSize != wantSize || checksum(from, fromSize) != wantCrc) bad("the game's file is another version than the installer was made for", source);
			at = 0;
			continue;
		}
		size_t offset, len;
		if (!from) bad("a damaged line", listPath);
		if (sscanf(line, "copy %zu %zu", &offset, &len) == 2) {
			if (offset > fromSize || len > fromSize - offset || len > size - at) bad("a damaged line", listPath);
			memcpy(out + at, from + offset, len);
			at += len;
		} else if (!strncmp(line, "data ", 5)) {
			for (const char* p = line + 5; *p && *p != '\n'; p += 2) {
				int high = hexDigit(p[0]), low = high < 0 ? -1 : hexDigit(p[1]);
				if (low < 0 || at >= size) bad("a damaged line", listPath);
				out[at++] = (uint8_t) (high << 4 | low);
			}
		} else {
			bad("a damaged line", listPath);
		}
	}
	if (ferror(list)) bad("cannot read", listPath);
	fclose(list);
	free(key);
	key = NULL;
	return made;
}
