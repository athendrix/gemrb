/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * A Valhalla installer that runs a WeiDU mod on the game it builds on (Valhalla docs/SPEC.md §31.9): WeiDU sees the
 * parent's game folder with the mod's folder beside it, and what it changed among the files GemRB reads becomes the new
 * layer. Fixed inputs, all from the installer rune itself:
 *
 *   /self/mod/            folders placed in the game folder (the mod)
 *   /self/weidu-args.txt  WeiDU's arguments, one per line, the program name (setup-<mod>) first
 *   /self/components.txt  the components that must be installed at the end, one number per line
 *   /self/parent-files.txt  files the parent's game must have for the mod, one per line
 *   /self/derived.txt     optional: files of the mod made from the game's own (derived.c)
 *   /self/layer.toml      the layer's game.toml
 *
 * Outside the sandbox (tests, with wasmtime): arguments replace weidu-args.txt. */
#include "derived.h"
#include "vfs.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#undef open
#undef stat
#undef mkdir

enum { MAX_ARGS = 256,
       MAX_PATH_LEN = 4096,
       TEXT_MAX = 16384 };

extern void caml_startup(char** argv);

static const char parentGame[] = "/parent/server/game";
static const char game[] = "/game";
static const char outGame[] = "/out/server/game";
static int finished;
static const char* setupName;
static unsigned added, changed, deleted;

_Noreturn static void fail(const char* what, const char* path)
{
	fprintf(stderr, "error: %s %s: %s\n", what, path, strerror(errno));
	finished = 1;
	exit(1);
}

static int sameContent(const char* a, const char* b)
{
	static char ba[1 << 16], bb[1 << 16];
	FILE* fa = fopen(a, "rb");
	if (!fa) fail("cannot read", a);
	FILE* fb = fopen(b, "rb");
	if (!fb) {
		fclose(fa);
		return 0;
	}
	int same = 1;
	while (same) {
		size_t na = fread(ba, 1, sizeof(ba), fa);
		size_t nb = fread(bb, 1, sizeof(bb), fb);
		same = na == nb && !memcmp(ba, bb, na);
		if (!na || !nb) break;
	}
	if (ferror(fa) || ferror(fb)) fail("cannot read", ferror(fa) ? a : b);
	fclose(fa);
	fclose(fb);
	return same;
}

static void makeFolders(char* path)
{
	for (char* p = path + strlen("/out/"); (p = strchr(p, '/')); p++) {
		*p = 0;
		if (mkdir(path, 0777) && errno != EEXIST) fail("cannot make", path);
		*p = '/';
	}
}

static void copyFile(const char* from, char* to)
{
	static char buf[1 << 16];
	makeFolders(to);
	FILE* in = fopen(from, "rb");
	if (!in) fail("cannot read", from);
	FILE* out = fopen(to, "wb");
	if (!out) fail("cannot write", to);
	size_t got;
	while ((got = fread(buf, 1, sizeof(buf), in))) {
		if (fwrite(buf, 1, got, out) != got) fail("cannot write", to);
	}
	if (ferror(in)) fail("cannot read", from);
	fclose(in);
	if (fclose(out)) fail("cannot write", to);
}

static int readLines(const char* path, char** args, int max)
{
	char* text = malloc(TEXT_MAX);
	if (!text) fail("cannot read", path);
	FILE* f = fopen(path, "rb");
	if (!f) fail("cannot read", path);
	size_t len = fread(text, 1, TEXT_MAX - 1, f);
	if (ferror(f) || !feof(f)) {
		errno = EFBIG;
		fail("cannot read", path);
	}
	fclose(f);
	text[len] = 0;
	int n = 0;
	for (char* p = strtok(text, "\n"); p; p = strtok(NULL, "\n")) {
		if (n == max) {
			errno = E2BIG;
			fail("too many lines in", path);
		}
		args[n++] = p;
	}
	return n;
}

static int startsWith(const char* s, const char* prefix)
{
	return !strncmp(s, prefix, strlen(prefix));
}

static int endsWith(const char* s, const char* suffix)
{
	size_t ls = strlen(s), lx = strlen(suffix);
	return ls >= lx && !strcmp(s + ls - lx, suffix);
}

/* Does GemRB read this file (its path in the game folder, lower case)? As make-mod-layer.py and GemRbFiles. */
static int isGameFile(const char* rel)
{
	if (!strchr(rel, '/')) {
		return !strcmp(rel, "chitin.key") || !strcmp(rel, "engine.lua") || (endsWith(rel, ".ini") && strcmp(rel, "baldur.ini"));
	}
	if (startsWith(rel, "data/")) return endsWith(rel, ".bif") || endsWith(rel, ".cbf");
	if (startsWith(rel, "lang/en_us/")) return !startsWith(rel, "lang/en_us/movies/");
	return startsWith(rel, "override/") || startsWith(rel, "music/") || startsWith(rel, "scripts/") || startsWith(rel, "sounds/") || startsWith(rel, "portraits/");
}

static int layerFile(void* ctx, const char* path, const char* source)
{
	(void) ctx;
	char rel[MAX_PATH_LEN], out[MAX_PATH_LEN], parent[MAX_PATH_LEN];
	const char* name = path + sizeof(game); /* "/game/" */
	size_t len = strlen(name);
	if (len >= sizeof(rel) - 64) {
		errno = ENAMETOOLONG;
		fail("cannot write", path);
	}
	for (size_t i = 0; i <= len; i++) rel[i] = name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i];
	if (!isGameFile(rel)) return 0;
	/* the parent's spelling where it has the file: the same as here, or lower case as the converter writes it (a file
	 * WeiDU deleted and made again may have changed its case); new files are lower case */
	struct stat st;
	const char* target = name;
	snprintf(parent, sizeof(parent), "%s/%s", parentGame, name);
	int inParent = !stat(parent, &st);
	if (!inParent) {
		target = rel;
		snprintf(parent, sizeof(parent), "%s/%s", parentGame, rel);
		inParent = !stat(parent, &st);
	}
	if (!source) {
		const char* base = strrchr(target, '/');
		int folder = base ? (int) (base + 1 - target) : 0;
		snprintf(out, sizeof(out), "%s/%.*s.wh.%s", outGame, folder, target, target + folder);
		makeFolders(out);
		FILE* f = fopen(out, "wb");
		if (!f || fclose(f)) fail("cannot write", out);
		deleted++;
		return 0;
	}
	if (inParent && sameContent(source, parent)) return 0;
	snprintf(out, sizeof(out), "%s/%s", outGame, target);
	copyFile(source, out);
	if (inParent)
		changed++;
	else
		added++;
	return 0;
}

/* WeiDU skips a component whose REQUIRE_PREDICATE fails and still ends with 0, so its own log decides: every component
 * in /self/components.txt must be there ("~BG5E/BG5E.TP2~ #0 #130 // ..."). */
static void checkComponents(const char* setup)
{
	static char log[1 << 20];
	char* wanted[MAX_ARGS];
	int n = readLines("/self/components.txt", wanted, MAX_ARGS);
	int fd = vfs_open("/game/WeiDU.log", O_RDONLY);
	FILE* f = fd < 0 ? NULL : fdopen(fd, "rb");
	if (!f) fail("cannot read", "WeiDU.log");
	size_t len = fread(log, 1, sizeof(log) - 1, f);
	if (ferror(f) || !feof(f)) fail("cannot read", "WeiDU.log");
	fclose(f);
	log[len] = 0;
	const char* mod = strstr(setup, "setup-");
	mod = mod ? mod + 6 : setup;
	int missing = 0;
	for (int i = 0; i < n; i++) {
		char want[128];
		snprintf(want, sizeof(want), "%s.TP2~ #0 #%s ", mod, wanted[i]);
		int found = 0;
		for (char* line = log; line && !found; line = strchr(line, '\n')) {
			if (*line == '\n') line++;
			char* end = strchr(line, '\n');
			size_t llen = end ? (size_t) (end - line) : strlen(line);
			size_t wlen = strlen(want);
			for (size_t at = 0; at + wlen <= llen && !found && line[0] == '~'; at++) found = !strncasecmp(line + at, want, wlen);
		}
		if (!found) {
			fprintf(stderr, "error: component %s was not installed (see above)\n", wanted[i]);
			missing++;
		}
	}
	if (missing) {
		finished = 1;
		exit(1);
	}
}

/* WeiDU's AT_* actions: nothing to run here, and the 5e mod asks for nothing */
int installerCommand(const char* command)
{
	fprintf(stderr, "error: the mod wants to run a program: %s\n", command);
	finished = 1;
	exit(1);
}

/* WeiDU has ended (it calls exit itself, with 0 when nothing failed or warned). */
void installerExit(int status)
{
	if (finished) return;
	finished = 1;
	fflush(stdout);
	if (status) {
		fprintf(stderr, "error: WeiDU ended with %d: nothing is built\n", status);
		return;
	}
	checkComponents(setupName);
	char toml[] = "/out/game.toml";
	copyFile("/self/layer.toml", toml);
	vfs_changes(game, layerFile, NULL);
	printf("the layer: %u files added, %u changed, %u deleted; %zu MiB of memory used\n", added, changed, deleted, __builtin_wasm_memory_size(0) / 16);
	fflush(stdout);
}

int main(int argc, char** argv)
{
	static char* args[MAX_ARGS + 1];
	int n = 0;
	if (argc > 1) {
		for (int i = 1; i < argc && n < MAX_ARGS; i++) args[n++] = argv[i];
	} else {
		n = readLines("/self/weidu-args.txt", args, MAX_ARGS);
	}
	args[n] = NULL;
	if (!n) {
		errno = EINVAL;
		fail("no arguments in", "/self/weidu-args.txt");
	}
	setupName = args[0];
	char* wanted[MAX_ARGS];
	for (int i = readLines("/self/parent-files.txt", wanted, MAX_ARGS); i--;) {
		char path[MAX_PATH_LEN];
		struct stat st;
		snprintf(path, sizeof(path), "%s/%s", parentGame, wanted[i]);
		if (!stat(path, &st)) continue;
		fprintf(stderr, "error: this game has no %s: make it with EET's installer (pack-eet-installer.sh)\n", wanted[i]);
		return 1;
	}
	vfs_mount("/self/mod", game);
	vfs_mount(parentGame, game);
	vfs_start("/tmp", "/tmp", game);
	unsigned made = derivedMake("/self/derived.txt");
	if (made) printf("%u files of the mod made from the game's own\n", made);
	caml_startup(args);
	installerExit(0);
	return 0;
}
