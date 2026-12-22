/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * What DLC Merger asks of unzip. The archive is untrusted: its table is read whole and checked against the file's
 * size, names must be plain relative paths, and the unpacked size is bounded. Files stored without compression (all of
 * Siege of Dragonspear's) are not copied: the index shows them inside the archive (vfs_part). */
#include "unzip.h"

#include "vfs.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

enum { MAX_FILES = 20000,
       MAX_TABLE = 16 << 20,
       MAX_NAME = 512,
       MAX_FOLDERS = 16 };
#define MAX_TOTAL (4ull << 30)

static uint32_t u32(const uint8_t* p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24;
}

static uint32_t u16(const uint8_t* p)
{
	return p[0] | p[1] << 8;
}

static int readAt(int fd, uint64_t offset, void* buf, size_t size)
{
	if (lseek(fd, (off_t) offset, SEEK_SET) < 0) return 0;
	for (size_t at = 0; at < size;) {
		ssize_t got = read(fd, (char*) buf + at, size - at);
		if (got <= 0) return 0;
		at += (size_t) got;
	}
	return 1;
}

/* A relative path of ordinary names, "/" at its end for a folder. */
static int goodName(const char* name, size_t len)
{
	if (!len || len >= MAX_NAME) return 0;
	int folders = 0;
	size_t start = 0;
	for (size_t i = 0; i <= len; i++) {
		unsigned char c = i < len ? (unsigned char) name[i] : '/';
		if (c < 0x20 || c == 0x7f || c == '\\' || c == ':') return 0;
		if (c != '/') continue;
		size_t part = i - start;
		if (!part) return i == len && len > 1; /* the "/" at a folder's end */
		if (part > 255 || (name[start] == '.' && (part == 1 || (part == 2 && name[start + 1] == '.')))) return 0;
		if (++folders > MAX_FOLDERS) return 0;
		start = i + 1;
	}
	return 1;
}

static int makeFolders(char* path)
{
	for (char* p = path + 1; (p = strchr(p, '/')); p++) {
		*p = 0;
		int bad = mkdir(path, 0777) && errno != EEXIST;
		*p = '/';
		if (bad) return 0;
	}
	return 1;
}

/* Reads the packed bytes and checks length and checksum; out < 0: only checks (a stored file). */
static const char* unpack(int fd, uint64_t at, uint32_t packed, uint32_t size, uint32_t crc, int method, int out)
{
	static uint8_t in[1 << 16], buf[1 << 16];
	z_stream z = { 0 };
	if (method && inflateInit2(&z, -MAX_WBITS) != Z_OK) return "out of memory";
	const char* bad = NULL;
	uint32_t sum = (uint32_t) crc32(0, NULL, 0);
	uint64_t made = 0;
	int state = Z_OK;
	if (lseek(fd, (off_t) at, SEEK_SET) < 0) bad = "cannot be read";
	while (!bad && packed) {
		ssize_t got = read(fd, in, packed < sizeof(in) ? packed : sizeof(in));
		if (got <= 0) {
			bad = "ends too early";
			break;
		}
		packed -= (uint32_t) got;
		z.next_in = in;
		z.avail_in = (uInt) got;
		do {
			const uint8_t* piece = in;
			size_t len = (size_t) got;
			if (method) {
				z.next_out = buf;
				z.avail_out = sizeof(buf);
				state = inflate(&z, Z_NO_FLUSH);
				if (state != Z_OK && state != Z_STREAM_END && state != Z_BUF_ERROR) {
					bad = "is damaged";
					break;
				}
				piece = buf;
				len = sizeof(buf) - z.avail_out;
			}
			made += len;
			if (made > size) bad = "is longer than it says";
			sum = (uint32_t) crc32(sum, piece, (uInt) len);
			for (size_t done = 0; !bad && out >= 0 && done < len;) {
				ssize_t put = write(out, piece + done, len - done);
				if (put <= 0) bad = "cannot be written";
				done += put > 0 ? (size_t) put : 0;
			}
			if (!method) break;
		} while (!bad && state != Z_STREAM_END && (z.avail_in || !z.avail_out));
		if (state == Z_STREAM_END) break;
	}
	if (method) inflateEnd(&z);
	if (!bad && (made != size || sum != crc || packed || (method && state != Z_STREAM_END))) bad = "is damaged";
	return bad;
}

typedef struct {
	const char* archive;
	int fd;
	uint32_t tableAt; /* the files' data lies before it */
	uint64_t total; /* unpacked so far */
} Zip;

/* Unpacks one file of the table (entry p, its checked name) into to: what went wrong, or NULL. */
static const char* unpackEntry(Zip* zip, const uint8_t* p, const char* name, const char* to)
{
	uint32_t method = u16(p + 10), crc = u32(p + 16), packed = u32(p + 20), size = u32(p + 24), at = u32(p + 42);
	char path[MAX_NAME + 256];
	size_t base = strlen(to);
	if (base > 250) return "goes too deep";
	snprintf(path, sizeof(path), "%s/%s", to, name);
	if (!makeFolders(path)) return "cannot be unpacked";
	if (name[strlen(name) - 1] == '/') return NULL;
	zip->total += size;
	if (zip->total > MAX_TOTAL) return "holds too much";
	uint8_t head[30];
	if (!readAt(zip->fd, at, head, sizeof(head)) || u32(head) != 0x04034b50) return "is damaged";
	uint64_t data = (uint64_t) at + 30 + u16(head + 26) + u16(head + 28);
	if (data + packed > zip->tableAt) return "is damaged";
	if (!method) {
		const char* bad = unpack(zip->fd, data, packed, size, crc, 0, -1);
		return bad ? bad : vfs_part(zip->archive, data, size, path) ? "cannot be unpacked" :
									      NULL;
	}
	int out = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (out < 0) return "cannot be unpacked";
	const char* bad = unpack(zip->fd, data, packed, size, crc, 1, out);
	return close(out) && !bad ? "cannot be written" : bad;
}

/* The table's end record: how many files and how long the table is. */
static int findTable(Zip* zip, uint64_t length, uint32_t* count, uint32_t* tableSize)
{
	static uint8_t tail[65557];
	size_t size = length < sizeof(tail) ? (size_t) length : sizeof(tail);
	if (size < 22 || !readAt(zip->fd, length - size, tail, size)) return 0;
	const uint8_t* end = NULL;
	for (size_t at = size - 22 + 1; at-- && !end;) {
		if (u32(tail + at) == 0x06054b50 && at + 22 + u16(tail + at + 20) == size) end = tail + at;
	}
	if (!end) return 0;
	*count = u16(end + 10);
	*tableSize = u32(end + 12);
	zip->tableAt = u32(end + 16);
	/* one file, no zip64 */
	return !u16(end + 4) && !u16(end + 6) && u16(end + 8) == *count && *count <= MAX_FILES && *tableSize <= MAX_TABLE && zip->tableAt + (uint64_t) *tableSize <= length;
}

int unzip(const char* archive, const char* only, const char* skip, const char* to, const char** why)
{
	Zip zip = { .archive = archive, .fd = open(archive, O_RDONLY) };
	struct stat st;
	uint32_t count, tableSize;
	uint8_t* table = NULL;
	int matched = 0;
	*why = NULL;
	if (zip.fd < 0) {
		*why = "cannot be opened";
		return -1;
	}
	if (fstat(zip.fd, &st) || !findTable(&zip, (uint64_t) st.st_size, &count, &tableSize)) {
		*why = "is not a zip file this can read";
	} else if (!(table = malloc(tableSize + 1)) || !readAt(zip.fd, zip.tableAt, table, tableSize)) {
		*why = "cannot be read";
	}
	const uint8_t* p = table;
	for (uint32_t i = 0; !*why && i < count; i++) {
		size_t left = tableSize - (size_t) (p - table);
		if (left < 46 || u32(p) != 0x02014b50) {
			*why = "has a damaged table";
			break;
		}
		uint32_t flags = u16(p + 8), method = u16(p + 10), nameLen = u16(p + 28);
		size_t size = 46 + (size_t) nameLen + u16(p + 30) + u16(p + 32);
		int link = u16(p + 4) >> 8 == 3 && u32(p + 38) >> 28 == 0xa;
		char name[MAX_NAME];
		if (size > left || !goodName((const char*) p + 46, nameLen)) {
			*why = "holds a file with a bad name";
			break;
		}
		if (link || (flags & 0x41) || (method && method != Z_DEFLATED) || (!method && u32(p + 20) != u32(p + 24))) {
			*why = "holds a file of a kind this cannot read (a link, or locked, or packed in another way)";
			break;
		}
		memcpy(name, p + 46, nameLen);
		name[nameLen] = 0;
		if (only ? !strcmp(name, only) : !skip || strcmp(name, skip) != 0) {
			if (to) *why = unpackEntry(&zip, p, name, to);
			matched++;
		}
		p += size;
	}
	free(table);
	close(zip.fd);
	return *why ? -1 : matched;
}
