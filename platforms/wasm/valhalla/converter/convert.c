// SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

// The BG2:EE converter (fork/VALHALLA.md, "Converter"): a Valhalla converter rune's module
// (Valhalla docs/SPEC.md §28.8) that turns a player's Baldur's Gate II: Enhanced Edition install
// into a playable GemRB co-op game rune.
//
// It runs in Valhalla's sandbox as a wasm32-wasip1 command: the player's files are at /in
// (read-only, already normalised by Valhalla: relative names, no links, no names that differ only
// in case), the converter rune's own files at /self, and what it writes to /out becomes the new
// rune. It
//
//   - finds the game (chitin.key) and checks it is BG2:EE: chitin.key is a valid KEY V1, the
//     Enhanced Edition layout (lang/<language>/dialog.tlk), engine.lua's engine_name (when there is
//     one) names Baldur's Gate II, and the KEY holds BG2's resources (AR0602, BALDUR25);
//   - copies only what GemRB reads: chitin.key, engine.lua, the BIFs the KEY names, one language
//     (en_US if there are several), override/, music/, scripts/, sounds/, portraits/; nothing else
//     (executables, movies: GemRB's wasm client plays none, manuals, other languages);
//   - lower-cases every name (GemRB looks names up case-insensitively; one spelling makes the
//     rune the same whatever case a copy of the game has, and saves the engine its case lookups);
//   - adds the engine (/self/engine: the modules, GemRB's data, CPython's library, the configs and
//     the game's manifest), telling GemRB which language folder it got.
//
// Valhalla gives a converter at most 2 GiB of input, and BG2:EE's data/ alone is more (2.7.3:
// 2.18 GB). So the archives may be left out of the input altogether: the converter then checks
// and converts the rest, and the archives go on top as a layer of their own, unmodified, under
// server/game/data (make-data-layer.sh: `valhalla rune build` of a folder holding
// server/game/data). An input with some of the KEY's archives but not all is an incomplete copy
// and is refused.
//
// Everything it reads is untrusted: every count, size, offset and name is checked before it is
// used, allocations are bounded, and output names are built only from checked components. The
// same converter and the same inputs give the same output, byte for byte (no clocks, no random
// numbers, sorted traversal), so everyone who owns the same release gets the same rune.

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_ENTRIES       100000u
#define MAX_PATH_LEN      1000u // Valhalla's ROM paths are at most 1024 bytes; "server/game/" goes in front
#define MAX_NAME_LEN      255u
#define MAX_DEPTH         32
#define MAX_PATH_BYTES    (16u << 20)
#define MAX_KEY_BYTES     (32u << 20)
#define MAX_KEY_BIFS      4096u
#define MAX_KEY_RESOURCES (4u << 20)
#define MAX_SMALL_FILE    (1u << 20)
#ifdef EET_INSTALLER // EET's installer (../weidu/eet.c) compiles this file with its own file functions (../weidu/vfs.h)
	#define MAX_OUTPUT_BYTES (8000ull << 20)
#else
	#define MAX_OUTPUT_BYTES (2150ull << 20) // below the manifest's max_output_mb
#endif
#define COPY_CHUNK (1u << 20)

#ifdef EET_INSTALLER
	#include "eet.h"
	#define fopen vfs_fopen // the game is in the installer's index of files (../weidu/vfs.h)
static const char* const In = "/game";
static const char* const Self = "/engine";
#else
static const char* const In = "/in";
static const char* const Self = "/self/engine";
static const char* const Out = "/out";
#endif
static const char* const GameDir = "server/game";

// --- messages ---------------------------------------------------------------------------------

static void Fail(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fputs("error: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	fflush(stdout);
	exit(1);
}

static void Say(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stdout, fmt, ap);
	fputc('\n', stdout);
	va_end(ap);
	fflush(stdout);
}

static void* CheckedAlloc(size_t size)
{
	void* p = malloc(size ? size : 1);
	if (!p) Fail("out of memory (%zu bytes)", size);
	return p;
}

// --- names ------------------------------------------------------------------------------------

static void LowerAscii(char* s)
{
	for (; *s; ++s) {
		if (*s >= 'A' && *s <= 'Z') *s = (char) (*s - 'A' + 'a');
	}
}

static int EqualsNoCase(const char* a, const char* b)
{
	for (; *a && *b; ++a, ++b) {
		char x = *a >= 'A' && *a <= 'Z' ? (char) (*a - 'A' + 'a') : *a;
		char y = *b >= 'A' && *b <= 'Z' ? (char) (*b - 'A' + 'a') : *b;
		if (x != y) return 0;
	}
	return *a == *b;
}

/** A single path component we are willing to use in an output name. */
static int GoodComponent(const char* s, size_t len)
{
	if (len == 0 || len > MAX_NAME_LEN) return 0;
	if ((len == 1 && s[0] == '.') || (len == 2 && s[0] == '.' && s[1] == '.')) return 0;
	for (size_t i = 0; i < len; ++i) {
		unsigned char c = (unsigned char) s[i];
		if (c < 0x20 || c == 0x7f || c == '/' || c == '\\' || c == ':') return 0;
	}
	return 1;
}

/** A relative path of good components separated by '/'. */
static int GoodRelative(const char* s)
{
	size_t len = strlen(s);
	if (len == 0 || len > MAX_PATH_LEN) return 0;
	const char* part = s;
	for (const char* p = s;; ++p) {
		if (*p == '/' || *p == '\0') {
			if (!GoodComponent(part, (size_t) (p - part))) return 0;
			if (*p == '\0') break;
			part = p + 1;
		}
	}
	return 1;
}

/** a + b, nothing in between (a root is "" or ends in '/'). */
static char* Concat(const char* a, const char* b)
{
	size_t la = strlen(a);
	size_t lb = strlen(b);
	char* out = CheckedAlloc(la + lb + 1);
	memcpy(out, a, la);
	memcpy(out + la, b, lb + 1);
	return out;
}

static char* JoinPath(const char* a, const char* b)
{
	size_t la = strlen(a);
	size_t lb = strlen(b);
	char* out = CheckedAlloc(la + lb + 2);
	memcpy(out, a, la);
	size_t at = la;
	if (la && lb) out[at++] = '/';
	memcpy(out + at, b, lb);
	out[at + lb] = '\0';
	return out;
}

// --- the input tree ---------------------------------------------------------------------------

typedef struct {
	char* path; // relative to /in, as Valhalla gave it
	char* lower; // the same, lower-cased: unique (Valhalla refuses names that differ only in case)
	uint64_t size;
	int planned;
} Entry;

static Entry* entries;
static size_t entryCount;
static size_t entryCap;
static size_t pathBytes;

static void AddEntry(const char* rel, uint64_t size)
{
	if (entryCount >= MAX_ENTRIES) Fail("the input has more than %u files", MAX_ENTRIES);
	size_t len = strlen(rel);
	pathBytes += 2 * (len + 1);
	if (pathBytes > MAX_PATH_BYTES) Fail("the input's file names are longer than %u MiB in all", MAX_PATH_BYTES >> 20);
	if (entryCount == entryCap) {
		entryCap = entryCap ? entryCap * 2 : 1024;
		Entry* grown = realloc(entries, entryCap * sizeof(Entry));
		if (!grown) Fail("out of memory listing the input");
		entries = grown;
	}
	Entry* e = &entries[entryCount++];
	e->path = CheckedAlloc(len + 1);
	memcpy(e->path, rel, len + 1);
	e->lower = CheckedAlloc(len + 1);
	memcpy(e->lower, rel, len + 1);
	LowerAscii(e->lower);
	e->size = size;
	e->planned = 0;
}

static void Scan(const char* rel, int depth)
{
	if (depth > MAX_DEPTH) Fail("the input's folders are nested more than %d deep", MAX_DEPTH);
	char* dirPath = JoinPath(In, rel);
	DIR* dir = opendir(dirPath);
	if (!dir) Fail("cannot list %s: %s", *rel ? rel : "the input", strerror(errno));
	struct dirent* d;
	while ((d = readdir(dir)) != NULL) {
		const char* name = d->d_name;
		if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
		size_t nlen = strlen(name);
		if (!GoodComponent(name, nlen)) Fail("unusable name in the input: %s/%s", rel, name);
		char* child = JoinPath(rel, name);
		if (strlen(child) > MAX_PATH_LEN) Fail("a path in the input is too long: %.80s...", child);
		char* full = JoinPath(In, child);
		struct stat st;
		if (stat(full, &st) != 0) Fail("cannot read %s: %s", child, strerror(errno));
		if (S_ISDIR(st.st_mode)) {
			Scan(child, depth + 1);
		} else if (S_ISREG(st.st_mode)) {
			AddEntry(child, (uint64_t) st.st_size);
		}
		free(full);
		free(child);
	}
	closedir(dir);
	free(dirPath);
}

static int CompareLower(const void* a, const void* b)
{
	return strcmp(((const Entry*) a)->lower, ((const Entry*) b)->lower);
}

/** The entry whose lower-cased path is lower, or NULL. */
static Entry* Find(const char* lower)
{
	size_t lo = 0;
	size_t hi = entryCount;
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		int c = strcmp(entries[mid].lower, lower);
		if (c == 0) return &entries[mid];
		if (c < 0) {
			lo = mid + 1;
		} else {
			hi = mid;
		}
	}
	return NULL;
}

/** Index of the first entry under folder prefix (lower-cased, ending in '/'). */
static size_t FirstUnder(const char* prefix)
{
	size_t lo = 0;
	size_t hi = entryCount;
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		if (strcmp(entries[mid].lower, prefix) < 0) {
			lo = mid + 1;
		} else {
			hi = mid;
		}
	}
	return lo;
}

static int StartsWith(const char* s, const char* prefix)
{
	return strncmp(s, prefix, strlen(prefix)) == 0;
}

static unsigned char* ReadWhole(const char* rel, uint64_t size, uint64_t max, const char* what)
{
	if (size > max) Fail("%s is larger than %llu MiB: not a game's %s", rel, (unsigned long long) (max >> 20), what);
	char* full = JoinPath(In, rel);
	FILE* f = fopen(full, "rb");
	if (!f) Fail("cannot open %s: %s", rel, strerror(errno));
	unsigned char* data = CheckedAlloc((size_t) size + 1);
	if (fread(data, 1, (size_t) size, f) != (size_t) size) Fail("cannot read %s", rel);
	data[size] = 0;
	fclose(f);
	free(full);
	return data;
}

// --- the copy plan ----------------------------------------------------------------------------

typedef struct {
	char* src; // under /in
	char* dst; // under /out
	uint64_t size;
} Copy;

static Copy* copies;
static size_t copyCount;
static size_t copyCap;
static uint64_t outputBytes;

static void Plan(Entry* e, const char* dst)
{
	if (!GoodRelative(dst)) Fail("unusable output name for %s", e->path);
	if (strlen(dst) > 1020) Fail("a path is too long for a rune: %.80s...", dst);
	if (e->planned) return; // e.g. a BIF the KEY names twice
	e->planned = 1;
	if (copyCount == copyCap) {
		copyCap = copyCap ? copyCap * 2 : 1024;
		Copy* grown = realloc(copies, copyCap * sizeof(Copy));
		if (!grown) Fail("out of memory planning the copy");
		copies = grown;
	}
	Copy* c = &copies[copyCount++];
	c->src = e->path;
	size_t len = strlen(dst);
	c->dst = CheckedAlloc(len + 1);
	memcpy(c->dst, dst, len + 1);
	c->size = e->size;
	outputBytes += e->size;
	if (outputBytes > MAX_OUTPUT_BYTES) Fail("the game is larger than %llu MiB", (unsigned long long) (MAX_OUTPUT_BYTES >> 20));
}

/** Every file under root + folder (lower-cased, no trailing '/'), to server/game/<outFolder>/... */
static size_t PlanFolder(const char* root, const char* folder, const char* outFolder, const char* skipSub)
{
	char* prefix = JoinPath(root, folder);
	size_t plen = strlen(prefix);
	char* slashPrefix = CheckedAlloc(plen + 2);
	memcpy(slashPrefix, prefix, plen);
	slashPrefix[plen] = '/';
	slashPrefix[plen + 1] = '\0';
	size_t n = 0;
	for (size_t i = FirstUnder(slashPrefix); i < entryCount && StartsWith(entries[i].lower, slashPrefix); ++i) {
		const char* rest = entries[i].lower + plen + 1;
		if (skipSub && StartsWith(rest, skipSub)) continue;
		char* inGame = JoinPath(outFolder, rest);
		char* dst = JoinPath(GameDir, inGame);
		Plan(&entries[i], dst);
		free(dst);
		free(inGame);
		++n;
	}
	free(slashPrefix);
	free(prefix);
	return n;
}

// --- chitin.key -------------------------------------------------------------------------------

typedef struct {
	char** bifs; // normalised, lower-cased relative names
	uint32_t bifCount;
	uint32_t resourceCount;
	int hasStartArea; // AR0602.ARE: Shadows of Amn starts there
	int hasThroneScript; // BALDUR25.BCS: Throne of Bhaal's global script
} Key;

static uint32_t U32(const unsigned char* p)
{
	return (uint32_t) p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}

static uint16_t U16(const unsigned char* p)
{
	return (uint16_t) (p[0] | p[1] << 8);
}

static int ResrefIs(const unsigned char* ref, const char* name)
{
	char buf[9];
	memcpy(buf, ref, 8);
	buf[8] = '\0';
	return EqualsNoCase(buf, name);
}

static Key ParseKey(const char* rel, uint64_t size)
{
	Key key = { 0 };
	unsigned char* data = ReadWhole(rel, size, MAX_KEY_BYTES, "chitin.key");
	if (size < 24 || memcmp(data, "KEY V1  ", 8) != 0) Fail("%s is not a KEY V1 file: is this an Infinity Engine game?", rel);
	uint32_t bifCount = U32(data + 8);
	uint32_t resCount = U32(data + 12);
	uint32_t bifAt = U32(data + 16);
	uint32_t resAt = U32(data + 20);
	if (bifCount == 0 || bifCount > MAX_KEY_BIFS) Fail("%s lists %u BIF archives (expected 1..%u): damaged?", rel, bifCount, MAX_KEY_BIFS);
	if (resCount > MAX_KEY_RESOURCES) Fail("%s lists %u resources (at most %u): damaged?", rel, resCount, MAX_KEY_RESOURCES);
	if ((uint64_t) bifAt + (uint64_t) bifCount * 12 > size) Fail("%s: its BIF table lies outside the file", rel);
	if ((uint64_t) resAt + (uint64_t) resCount * 14 > size) Fail("%s: its resource table lies outside the file", rel);
	key.bifs = CheckedAlloc(sizeof(char*) * bifCount);
	key.bifCount = bifCount;
	key.resourceCount = resCount;
	for (uint32_t i = 0; i < bifCount; ++i) {
		const unsigned char* b = data + bifAt + 12 * (size_t) i;
		uint32_t nameAt = U32(b + 4);
		uint16_t nameLen = U16(b + 8);
		if (nameLen == 0 || (uint64_t) nameAt + nameLen > size) Fail("%s: BIF %u's name lies outside the file", rel, i);
		size_t len = nameLen;
		while (len && data[nameAt + len - 1] == '\0') --len; // the length counts the terminator
		char* name = CheckedAlloc(len + 1);
		size_t o = 0;
		for (size_t j = 0; j < len; ++j) {
			char c = (char) data[nameAt + j];
			if (c == '\0') Fail("%s: BIF %u's name has a NUL in it", rel, i);
			if (c == '\\') c = '/';
			if (c == '/' && (o == 0 || name[o - 1] == '/')) continue; // a leading or doubled separator
			name[o++] = c;
		}
		name[o] = '\0';
		LowerAscii(name);
		if (!GoodRelative(name)) Fail("%s names an archive outside the game folder or with an odd name (BIF %u)", rel, i);
		key.bifs[i] = name;
	}
	for (uint32_t i = 0; i < resCount; ++i) {
		const unsigned char* r = data + resAt + 14 * (size_t) i;
		uint16_t type = U16(r + 8);
		if (type == 0x3F2 && ResrefIs(r, "AR0602")) key.hasStartArea = 1;
		if (type == 0x3EF && ResrefIs(r, "BALDUR25")) key.hasThroneScript = 1;
	}
	free(data);
	return key;
}

/** The .cbf name GemRB also tries for a BIF (KEYImporter's AddCBF). */
static char* CbfName(const char* name)
{
	const char* dot = strrchr(name, '.');
	const char* slash = strrchr(name, '/');
	size_t stem = dot && (!slash || dot > slash) ? (size_t) (dot - name) : strlen(name);
	char* out = CheckedAlloc(stem + 5);
	memcpy(out, name, stem);
	memcpy(out + stem, ".cbf", 5);
	return out;
}

static void CheckArchive(const Entry* e)
{
	if (e->size < 8) Fail("%s is too short to be a BIF archive: damaged copy?", e->path);
	char* full = JoinPath(In, e->path);
	FILE* f = fopen(full, "rb");
	if (!f) Fail("cannot open %s: %s", e->path, strerror(errno));
	unsigned char head[8];
	if (fread(head, 1, 8, f) != 8) Fail("cannot read %s", e->path);
	fclose(f);
	free(full);
	if (memcmp(head, "BIFF", 4) && memcmp(head, "BIFC", 4) && memcmp(head, "BIF ", 4)) {
		Fail("%s is not a BIF archive (it starts %02x %02x %02x %02x): damaged copy?", e->path, head[0], head[1], head[2], head[3]);
	}
}

// --- engine.lua -------------------------------------------------------------------------------

/** engine.lua's engine_name = "...", or NULL. */
static char* EngineName(const char* rel, uint64_t size)
{
	unsigned char* text = ReadWhole(rel, size, MAX_SMALL_FILE, "engine.lua");
	char* found = NULL;
	char* line = (char*) text;
	while (line && *line && !found) {
		char* end = strchr(line, '\n');
		if (end) *end = '\0';
		char* at = strstr(line, "engine_name");
		if (at) {
			char* open = strchr(at, '"');
			char* close = open ? strchr(open + 1, '"') : NULL;
			if (open && close && close - open - 1 < 200) {
				size_t len = (size_t) (close - open - 1);
				found = CheckedAlloc(len + 1);
				memcpy(found, open + 1, len);
				found[len] = '\0';
				for (size_t i = 0; i < len; ++i) {
					if ((unsigned char) found[i] < 0x20) found[i] = '?';
				}
			}
		}
		line = end ? end + 1 : NULL;
	}
	free(text);
	return found;
}

/** engine.lua's engine_name names BG2:EE, or EET ("Baldur's Gate - Enhanced Edition Trilogy", which is BG2:EE with
 * BG1 and SoD imported; the KEY check below still wants BG2's AR0602 and BALDUR25). */
static int MentionsBG2(const char* name)
{
	char* lower = CheckedAlloc(strlen(name) + 1);
	strcpy(lower, name);
	LowerAscii(lower);
	int yes = strstr(lower, "baldur's gate ii") || strstr(lower, "baldur's gate 2") || strstr(lower, "baldurs gate ii") ||
		strstr(lower, "bg2") || strstr(lower, "enhanced edition trilogy");
	free(lower);
	return yes;
}

// --- languages --------------------------------------------------------------------------------

typedef struct {
	char* source; // lower-cased folder under /in holding dialog.tlk, no trailing '/'
	char name[16]; // the output folder name under lang/
} Language;

static int LooksLikeLocale(const char* s)
{
	return strlen(s) == 5 && s[0] >= 'a' && s[0] <= 'z' && s[1] >= 'a' && s[1] <= 'z' && s[2] == '_' && s[3] >= 'a' && s[3] <= 'z' &&
		s[4] >= 'a' && s[4] <= 'z';
}

static size_t FindLanguages(const char* root, Language* out, size_t max)
{
	size_t n = 0;
	size_t rootLen = strlen(root);
	for (size_t i = 0; i < entryCount && n < max; ++i) {
		const char* p = entries[i].lower;
		if (!StartsWith(p, root)) continue;
		const char* rest = p + rootLen;
		size_t folderLen = 0;
		char* name = NULL;
		if (StartsWith(rest, "lang/")) {
			// the whole game folder: lang/<language>/dialog.tlk
			const char* l = rest + 5;
			const char* slash = strchr(l, '/');
			if (!slash || strcmp(slash + 1, "dialog.tlk") != 0) continue;
			folderLen = (size_t) (slash - rest);
			name = CheckedAlloc((size_t) (slash - l) + 1);
			memcpy(name, l, (size_t) (slash - l));
			name[slash - l] = '\0';
		} else {
			// a language folder given on its own: <language>/dialog.tlk, named like en_US
			const char* slash = strchr(rest, '/');
			if (!slash || strcmp(slash + 1, "dialog.tlk") != 0) continue;
			folderLen = (size_t) (slash - rest);
			name = CheckedAlloc(folderLen + 1);
			memcpy(name, rest, folderLen);
			name[folderLen] = '\0';
			if (!LooksLikeLocale(name)) {
				free(name);
				continue;
			}
		}
		Language* lang = &out[n++];
		lang->source = CheckedAlloc(rootLen + folderLen + 1);
		memcpy(lang->source, p, rootLen + folderLen);
		lang->source[rootLen + folderLen] = '\0';
		if (LooksLikeLocale(name)) {
			strcpy(lang->name, name);
		} else {
			// e.g. a lang folder holding one language, which Valhalla's wrapper-folder rule unwrapped
			Say("the language folder %s has no locale name (like en_US); it is used as en_US", lang->source);
			strcpy(lang->name, "en_us");
		}
		free(name);
	}
	return n;
}

// --- writing ----------------------------------------------------------------------------------

#ifdef EET_INSTALLER
static void CopyFile(const char* fromRoot, const char* from, const char* to, const char* append)
{
	char* src = JoinPath(fromRoot, from);
	if (eetPut(src, to, append)) Fail("cannot write %s: %s", to, strerror(errno));
	free(src);
}
#else
static void MakeParents(const char* rel)
{
	char* path = JoinPath(Out, rel);
	for (char* p = path + strlen(Out) + 1; *p; ++p) {
		if (*p != '/') continue;
		*p = '\0';
		if (mkdir(path, 0755) != 0 && errno != EEXIST) Fail("cannot make %s: %s", path, strerror(errno));
		*p = '/';
	}
	free(path);
}

static unsigned char* copyBuffer;

static void CopyFile(const char* fromRoot, const char* from, const char* to, const char* append)
{
	MakeParents(to);
	char* src = JoinPath(fromRoot, from);
	char* dst = JoinPath(Out, to);
	int in = open(src, O_RDONLY);
	if (in < 0) Fail("cannot open %s: %s", from, strerror(errno));
	int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (out < 0) Fail("cannot write %s: %s", to, strerror(errno));
	for (;;) {
		ssize_t n = read(in, copyBuffer, COPY_CHUNK);
		if (n < 0) Fail("cannot read %s: %s", from, strerror(errno));
		if (n == 0) break;
		for (ssize_t done = 0; done < n;) {
			ssize_t w = write(out, copyBuffer + done, (size_t) (n - done));
			if (w <= 0) Fail("cannot write %s: %s", to, strerror(errno));
			done += w;
		}
	}
	if (append) {
		size_t len = strlen(append);
		if (write(out, append, len) != (ssize_t) len) Fail("cannot write %s", to);
	}
	close(in);
	close(out);
	free(src);
	free(dst);
}
#endif

static int CompareDst(const void* a, const void* b)
{
	return strcmp(((const Copy*) a)->dst, ((const Copy*) b)->dst);
}

/** The engine: every file under /self/engine, to the same path under /out. */
static size_t CopyEngine(const char* rel, int depth, const char* configLine)
{
	if (depth > MAX_DEPTH) Fail("the converter's engine folder is nested too deep");
	char* dirPath = JoinPath(Self, rel);
	DIR* dir = opendir(dirPath);
	if (!dir) Fail("the converter rune has no engine/ folder (%s): rebuild it with pack-converter.sh", strerror(errno));
	// sorted, so the log is the same everywhere (the output does not depend on the order)
	char** names = NULL;
	size_t count = 0;
	size_t cap = 0;
	struct dirent* d;
	while ((d = readdir(dir)) != NULL) {
		if (!strcmp(d->d_name, ".") || !strcmp(d->d_name, "..")) continue;
		if (!GoodComponent(d->d_name, strlen(d->d_name))) Fail("odd name in the converter's engine folder: %s", d->d_name);
		if (count == cap) {
			cap = cap ? cap * 2 : 64;
			char** grown = realloc(names, cap * sizeof(char*));
			if (!grown) Fail("out of memory");
			names = grown;
		}
		names[count] = CheckedAlloc(strlen(d->d_name) + 1);
		strcpy(names[count++], d->d_name);
	}
	closedir(dir);
	size_t files = 0;
	for (size_t i = 0; i < count; ++i) {
		char* child = JoinPath(rel, names[i]);
		char* full = JoinPath(Self, child);
		struct stat st;
		if (stat(full, &st) != 0) Fail("cannot read the converter's %s", child);
		if (S_ISDIR(st.st_mode)) {
			files += CopyEngine(child, depth + 1, configLine);
		} else {
			if (!strcmp(child, "server/game") || StartsWith(child, "server/game/")) Fail("the converter's engine holds game files: rebuild it");
			int config = !strcmp(child, "server/gemrb.cfg") || !strcmp(child, "client/gemrb.cfg");
			CopyFile(Self, child, child, config ? configLine : NULL);
			++files;
		}
		free(full);
		free(child);
		free(names[i]);
	}
	free(names);
	free(dirPath);
	return files;
}

// --- main -------------------------------------------------------------------------------------

#ifdef EET_INSTALLER
int eetConvert(void)
#else
int main(void)
#endif
{
	Scan("", 0);
	if (entryCount == 0) Fail("the input holds no files");
	qsort(entries, entryCount, sizeof(Entry), CompareLower);
	for (size_t i = 1; i < entryCount; ++i) {
		if (!strcmp(entries[i - 1].lower, entries[i].lower)) Fail("%s and %s differ only in case", entries[i - 1].path, entries[i].path);
	}

	// the game: the folder holding chitin.key (the input itself, or one folder of several inputs)
	Entry* keyEntry = NULL;
	for (size_t i = 0; i < entryCount; ++i) {
		const char* p = entries[i].lower;
		const char* slash = strchr(p, '/');
		int top = !strcmp(p, "chitin.key") || (slash && !strcmp(slash + 1, "chitin.key"));
		if (!top) continue;
		if (keyEntry) Fail("two games in the input (%s and %s): give one", keyEntry->path, entries[i].path);
		keyEntry = &entries[i];
	}
	if (!keyEntry) {
		Fail("no chitin.key: choose chitin.key, engine.lua and the game's lang/en_US, music and scripts folders (or the whole game folder, if it is "
		     "under 2 GiB)");
	}
	size_t rootLen = strlen(keyEntry->lower) - strlen("chitin.key");
	char* root = CheckedAlloc(rootLen + 1);
	memcpy(root, keyEntry->lower, rootLen);
	root[rootLen] = '\0';
	Say("game folder: %s (%zu input files)", rootLen ? root : "the input", entryCount);

	// the Enhanced Edition layout, and which game it is
	Language langs[64];
	size_t langCount = FindLanguages(root, langs, 64);
	char* classicTlk = Concat(root, "dialog.tlk");
	if (langCount == 0) {
		if (Find(classicTlk)) {
			Fail("this is a classic Infinity Engine install (dialog.tlk next to chitin.key, no lang/ folder), not Baldur's Gate II: Enhanced Edition. "
			     "This converter makes BG2:EE only");
		}
		Fail("no lang/<language>/dialog.tlk: give the whole game folder, or its lang/en_US folder along with chitin.key");
	}
	char* engineLua = Concat(root, "engine.lua");
	Entry* luaEntry = Find(engineLua);
	if (luaEntry) {
		char* name = EngineName(luaEntry->path, luaEntry->size);
		if (name && !MentionsBG2(name)) {
			Fail("this is \"%s\" (engine.lua), not Baldur's Gate II: Enhanced Edition. This converter makes BG2:EE only", name);
		}
		Say("engine.lua: %s", name ? name : "(no engine_name)");
		free(name);
	} else {
		Say("no engine.lua next to chitin.key (fine: the KEY decides)");
	}
	Key key = ParseKey(keyEntry->path, keyEntry->size);
	Say("chitin.key: %u archives, %u resources", key.bifCount, key.resourceCount);
	if (!key.hasStartArea || !key.hasThroneScript) {
		Fail("chitin.key has no %s: this is not Baldur's Gate II (Baldur's Gate: EE, Icewind Dale: EE and Planescape: Torment: EE are other games). "
		     "This converter makes BG2:EE only",
		     !key.hasStartArea ? "AR0602 area (where Shadows of Amn starts)" : "BALDUR25 script (Throne of Bhaal)");
	}
	Language* lang = &langs[0];
	for (size_t i = 0; i < langCount; ++i) {
		if (!strcmp(langs[i].name, "en_us")) lang = &langs[i];
	}
	Say("language: %s (of %zu)", lang->name, langCount);

	// what GemRB reads
	Plan(keyEntry, "server/game/chitin.key");
	if (luaEntry) Plan(luaEntry, "server/game/engine.lua");
	for (size_t i = 0; i < entryCount; ++i) {
		const char* p = entries[i].lower;
		if (!StartsWith(p, root) || strchr(p + rootLen, '/')) continue;
		const char* name = p + rootLen;
		size_t len = strlen(name);
		// small text configuration (keymap.ini), not the player's own settings
		if (len > 4 && !strcmp(name + len - 4, ".ini") && strcmp(name, "baldur.ini") != 0) {
			char* dst = JoinPath(GameDir, name);
			Plan(&entries[i], dst);
			free(dst);
		}
	}
	char* langPrefix = Concat(lang->source, "/data/");
	size_t langBifs = 0;
	size_t missing = 0;
	size_t present = 0;
	const char* missingNames[10] = { NULL };
	for (uint32_t i = 0; i < key.bifCount; ++i) {
		const char* name = key.bifs[i];
		char* cbf = CbfName(name);
		// where KEYImporter looks: the game folder, then its data folder, as .bif and .cbf
		const char* tries[4] = { name, cbf, NULL, NULL };
		char* dataName = JoinPath("data", name);
		char* dataCbf = JoinPath("data", cbf);
		tries[2] = dataName;
		tries[3] = dataCbf;
		Entry* found = NULL;
		const char* as = NULL;
		for (int t = 0; t < 4 && !found; ++t) {
			char* candidate = Concat(root, tries[t]);
			found = Find(candidate);
			as = tries[t];
			free(candidate);
		}
		if (found) {
			++present;
			CheckArchive(found);
			char* dst = JoinPath(GameDir, as);
#ifdef EET_INSTALLER
			// the data folder's archives keep their names, as in the data layer made of a game's own folder
			if (StartsWith(as, "data/")) memcpy(dst + strlen(dst) - strlen(as) + 5, found->path + strlen(found->path) - strlen(as) + 5, strlen(as) - 5);
#endif
			Plan(found, dst);
			free(dst);
		} else {
			// a language's own copy (lang/<language>/data/<name>) stands in for it (KEYImporter::MergeBifsFromPath)
			const char* base = strrchr(name, '/');
			base = base ? base + 1 : name;
			char* inLang = Concat(langPrefix, base);
			if (!Find(inLang)) {
				if (missing < 10) missingNames[missing] = name;
				++missing;
			} else {
				++present;
			}
			free(inLang);
		}
		free(dataCbf);
		free(dataName);
		free(cbf);
	}
	// none at all: the archives come as a layer (see the top); some: an incomplete copy
	const int archivesAsLayer = present == 0;
	if (archivesAsLayer) {
		Say("no archives in the input: add the game's data folder on top of this rune as a layer (make-data-layer.sh, the guide's next step)");
	} else if (missing) {
		for (size_t i = 0; i < missing && i < 10; ++i) {
			Say("not in the input: %s", missingNames[i]);
		}
		Fail("%zu of the %u archives chitin.key names are not in the input: an incomplete copy of the game? (Leave out all of data/ to add it as "
		     "a layer instead)",
		     missing, key.bifCount);
	}
	for (size_t i = FirstUnder(langPrefix); i < entryCount && StartsWith(entries[i].lower, langPrefix); ++i) {
		CheckArchive(&entries[i]);
		++langBifs;
	}
	char langOut[32];
	snprintf(langOut, sizeof(langOut), "lang/%s", lang->name);
	char* rootTrim = Concat(root, "");
	if (rootLen) rootTrim[rootLen - 1] = '\0'; // without its '/'
	// the language's own folder (dialog.tlk, dialogf.tlk, data/, sounds/, fonts): not its movies
	size_t langFiles = PlanFolder("", lang->source, langOut, "movies/");
	size_t folders[5];
	static const char* const Folders[5] = { "override", "music", "scripts", "sounds", "portraits" };
	for (int f = 0; f < 5; ++f) {
		folders[f] = PlanFolder(rootTrim, Folders[f], Folders[f], NULL);
	}
	Say("archives: %zu, in the language folder %zu (%zu files there); override %zu, music %zu, scripts %zu, sounds %zu, portraits %zu files",
	    (size_t) key.bifCount, langBifs, langFiles, folders[0], folders[1], folders[2], folders[3], folders[4]);

	// what is left out, by top folder
	size_t skipped = 0;
	size_t shown = 0;
	char lastTop[MAX_NAME_LEN + 1] = "";
	size_t topCount = 0;
	for (size_t i = 0; i <= entryCount; ++i) {
		char top[MAX_NAME_LEN + 1] = "";
		if (i < entryCount) {
			if (entries[i].planned) continue;
			++skipped;
			const char* p = entries[i].lower;
			const char* slash = strchr(p, '/');
			size_t len = slash ? (size_t) (slash - p) : strlen(p);
			if (len > MAX_NAME_LEN) len = MAX_NAME_LEN;
			memcpy(top, p, len);
			top[len] = '\0';
		}
		if (strcmp(top, lastTop) != 0) {
			if (topCount && shown < 12) {
				Say("left out: %s (%zu file%s)", lastTop, topCount, topCount == 1 ? "" : "s");
				++shown;
			}
			strcpy(lastTop, top);
			topCount = 0;
		}
		++topCount;
	}
	if (skipped) Say("left out %zu input file(s) GemRB does not read", skipped);

	// one source for every output name (e.g. an archive the KEY places in the language folder)
	qsort(copies, copyCount, sizeof(Copy), CompareDst);
	for (size_t i = 1; i < copyCount; ++i) {
		if (!strcmp(copies[i - 1].dst, copies[i].dst)) Fail("%s and %s would both be %s", copies[i - 1].src, copies[i].src, copies[i].dst);
	}

	// write: the engine, then the game
#ifndef EET_INSTALLER
	copyBuffer = CheckedAlloc(COPY_CHUNK);
#endif
	char configLine[128];
	snprintf(configLine, sizeof(configLine), "# the converter: the game's language folder\nGameLanguagePath = %s\n", langOut);
	size_t engineFiles = CopyEngine("", 0, configLine);
	for (size_t i = 0; i < copyCount; ++i) {
		CopyFile(In, copies[i].src, copies[i].dst, NULL);
	}
	Say("wrote %zu engine files and %zu game files (%.1f MiB)", engineFiles, copyCount, (double) outputBytes / (1024.0 * 1024.0));
	return 0;
}
