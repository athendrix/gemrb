/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * EET's installer for Valhalla (docs/SPEC.md §31): the player's BG2:EE and BG:EE with Siege of Dragonspear, and the mods
 * EET and DLC Merger, become one GemRB game rune. It runs what a player would run by hand:
 *
 *   /bgee  <- /in/bgee, /in/dlcmerger    WeiDU: DLC Merger puts Siege of Dragonspear's files into BG:EE
 *   /game  <- /in/bg2ee, /in/eet         WeiDU: EET puts BG:EE into BG2:EE (it starts WeiDU 45 times itself),
 *                                        then EET_end finishes
 *   /out   <- /game, /self/engine        the converter's rules (../converter/convert.c) choose what GemRB reads
 *
 * /self/files.txt   a line "SHA256 SIZE PATH" for each file it asks for ([[installer.needs]], eet-needs.py)
 * /self/result.txt  "SHA256 COUNT": what the game's files must be in the end when those are the ones (the store tool's
 *                   tree hash: a line "sha256 size path" per file, by path)
 *
 * With --best-effort Valhalla starts it although files are missing, and gives it only those it knows. A file with the
 * right name and other contents (another release) comes in by its hash, which the player is asked for. */
#define VFS_IMPLEMENTATION
#include "eet.h"

#include "commands.h"
#include "runs.h"
#include "sha256.h"
#include "unzip.h"
#include "vfs.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

__attribute__((import_module("valhalla_installer"), import_name("progress"))) extern void hostProgress(const char* stage, int len, int64_t done, int64_t total);
__attribute__((import_module("valhalla_installer"), import_name("ask"))) extern int hostAsk(int kind, const char* question, int len, char* answer, int size);
__attribute__((import_module("valhalla_installer"), import_name("need"))) extern int hostNeed(const char* path, int len, const uint8_t* hashes, int count);
__attribute__((import_module("valhalla_installer"), import_name("summary"))) extern void hostSummary(const char* text, int len);

/* Kept beside the resets of WeiDU's runs (runs.h). */
typedef struct {
	const char* stage;
	int64_t lines, allLines; /* what the stage's WeiDU printed, and will in all: for the progress bar */
	int inner; /* within a WeiDU that EET started */
	int innerRuns;
	int failed; /* a line said that something was not installed, or with warnings */
	size_t lineLen;
	char line[512];
	size_t logAt; /* the last of what WeiDU printed, a ring */
	char log[32 << 10];
	Sha256 tree;
	unsigned files;
} Kept;

_Static_assert(sizeof(Kept) <= RUNS_KEPT, "Kept is too large");
#define K ((Kept*) runsKept())

static void put(int fd, const char* text, size_t len)
{
	while (len) {
		ssize_t n = write(fd, text, len);
		if (n <= 0) return;
		text += n;
		len -= (size_t) n;
	}
}

/* Not stdio's: its buffers are a run's own. */
__attribute__((format(printf, 1, 2))) static void say(const char* fmt, ...)
{
	char text[1024];
	va_list ap;
	va_start(ap, fmt);
	int len = vsnprintf(text, sizeof(text) - 1, fmt, ap);
	va_end(ap);
	if (len < 0) return;
	if ((size_t) len > sizeof(text) - 2) len = sizeof(text) - 2;
	text[len++] = '\n';
	put(1, text, (size_t) len);
}

__attribute__((format(printf, 1, 2))) _Noreturn static void fail(const char* fmt, ...)
{
	char text[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	if (K->logAt) {
		say("--- the last of what the mod's installer said:");
		size_t size = sizeof(K->log), from = K->logAt > size ? K->logAt % size : 0;
		if (K->logAt > size) put(1, K->log + from, size - from);
		put(1, K->log, K->logAt > size ? from : K->logAt);
		say("\n---");
	}
	say("error: %s", text);
	_Exit(1);
}

/* Tells the player in steps of a hundredth: each is a line on a terminal. */
static void progress(int64_t done)
{
	int64_t before = K->lines, all = K->allLines;
	K->lines = done;
	if (done < all && done * 100 / all != before * 100 / all) hostProgress(K->stage, (int) strlen(K->stage), done, all);
}

static void line(const char* text)
{
	if (strstr(text, "NOT INSTALLED") || strstr(text, "INSTALLED WITH WARNINGS")) K->failed = 1;
	if (!strncmp(text, "WARNING", 7) || !strncmp(text, "ERROR", 5) || strstr(text, "INSTALLED")) say("  %s", text);
}

/* What WeiDU prints: megabytes, more than the sandbox's log may hold (4 MiB). */
ssize_t installerOutput(int fd, const void* buf, size_t size)
{
	(void) fd;
	const char* text = buf;
	for (size_t i = 0; i < size; i++) {
		K->log[K->logAt++ % sizeof(K->log)] = text[i];
		if (text[i] != '\n') {
			if (K->lineLen < sizeof(K->line) - 1) K->line[K->lineLen++] = text[i];
			continue;
		}
		K->line[K->lineLen] = 0;
		K->lineLen = 0;
		line(K->line);
		if (!K->inner) progress(K->lines + 1);
	}
	return (ssize_t) size;
}

static void writeFile(const char* path, const char* text, size_t size)
{
	int fd = vfs_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (fd < 0 || vfs_write(fd, text, size) != (ssize_t) size || vfs_close(fd)) fail("cannot write %s: %s", path, strerror(errno));
}

static int exists(const char* path)
{
	struct stat st;
	return !vfs_stat(path, &st);
}

/* --- the player's files --- */

enum { MAX_ASKED = 64 }; /* files asked for by hash: as many as Valhalla takes answers for */

static int hexValue(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
		c >= 'A' && c <= 'F'                                 ? c - 'A' + 10 :
								       -1;
}

/* Asks for the hash of the player's own file for path, and Valhalla for the file. */
static int getOther(const char* path, unsigned number)
{
	char question[600], answer[128];
	uint8_t hash[32];
	int len = snprintf(question, sizeof(question), "sha256_%u\nThe SHA-256 of your %.200s\nnone", number, path);
	int got = hostAsk(3, question, len, answer, sizeof(answer) - 1);
	if (got < 0) fail("no answer");
	answer[got] = 0;
	if (!strcmp(answer, "none")) return 0;
	for (int i = 0; i < 32; i++) {
		int a = got == 64 ? hexValue(answer[2 * i]) : -1, b = got == 64 ? hexValue(answer[2 * i + 1]) : -1;
		if (a < 0 || b < 0) fail("sha256_%u is not a SHA-256 (64 characters 0-9 and a-f)", number);
		hash[i] = (uint8_t) (a << 4 | b);
	}
	if (hostNeed(path, (int) strlen(path), hash, 1)) fail("no file with that SHA-256 (sha256_%u, for %s) in the places you gave", number, path);
	say("  %s: another version than the known one", path);
	return 1;
}

/* Are all files there? Else gets the player's other versions; whether the files are the known ones. */
static int checkFiles(void)
{
	struct stat st;
	int fd = open("/self/files.txt", O_RDONLY);
	if (fd < 0 || fstat(fd, &st) || st.st_size > 4 << 20) fail("the installer's files.txt is missing");
	char* text = malloc((size_t) st.st_size + 1);
	if (!text) fail("out of memory");
	for (off_t at = 0; at < st.st_size;) {
		ssize_t got = read(fd, text + at, (size_t) (st.st_size - at));
		if (got <= 0) fail("the installer's files.txt cannot be read");
		at += got;
	}
	close(fd);
	text[st.st_size] = 0;
	unsigned number = 0, other = 0, missing = 0;
	char* next;
	for (char* p = text; *p; p = next) {
		char* end = strchr(p, '\n');
		char* path = strchr(p, ' ');
		path = path ? strchr(path + 1, ' ') : NULL;
		if (!end || !path || path > end) fail("the installer's files.txt is damaged");
		*end = 0;
		next = end + 1;
		path++;
		number++;
		char full[1200];
		if (snprintf(full, sizeof(full), "/in/%s", path) >= (int) sizeof(full)) fail("the installer's files.txt is damaged");
		if (!stat(full, &st)) continue;
		if (missing + other == MAX_ASKED) fail("more than %d files are missing or not the known ones: this is another game, or an incomplete copy", MAX_ASKED);
		if (!missing && !other) {
			say("Not the known release. These files of yours are missing or not the ones this installer knows. If yours have the same");
			say("names, you can go on with them, at your own risk: give the SHA-256 of each of yours, here or as shown.");
		}
		if (getOther(path, number)) {
			other++;
			continue;
		}
		missing++;
		say("  %s    --option sha256_%u=...", path, number);
	}
	free(text);
	if (missing) fail("%u files are missing", missing);
	return !other;
}

/* --- the commands EET and DLC Merger give the shell --- */

#define DLC   "dlc/sod-dlc.zip"
#define MERGE "weidu_external/temp/DlcMerger"
#define TEMP  "weidu_external/temp/EET"
#define WEIDU "weidu_external/data/EET/weidu"
#define BG1   WEIDU " --noautoupdate --no-auto-tp2 --logapp --log \"" TEMP "/bash.debug\" --game \"/bgee\" --use-lang \"en_US\" "

#define EET_USER "/home/.local/share/Baldur's Gate - Enhanced Edition Trilogy"

/* WeiDU as EET starts it, on BG:EE. */
static int innerWeidu(const char* a, const char* b, const char* c, const char* d, const char* e)
{
	char* args[] = { WEIDU, "--noautoupdate", "--no-auto-tp2", "--logapp", "--log", TEMP "/bash.debug", "--game", "/bgee", "--use-lang", "en_US",
			 (char*) a, (char*) b, (char*) c, (char*) d, (char*) e, NULL };
	K->inner++;
	K->innerRuns++;
	int status = runWeidu(args, NULL);
	K->inner--;
	if (status) fail("WeiDU, started by EET (%s %s), ended with %d", a, b, status);
	return 0;
}

static int unzipDlc(const char* only, const char* skip, const char* to)
{
	const char* why;
	int n = unzip(DLC, only, skip, to, &why);
	if (n < 0) fail("%s %s", DLC, why);
	return n ? 0 : 11; /* unzip's own status for no such file */
}

int installerCommand(const char* command)
{
	static char part[2][256];
	/* DLC Merger */
	if (commandMatches(command, "which unzip >/dev/null 2>&1", NULL)) return 0;
	if (commandMatches(command, "unzip -l \"" DLC "\" mod.key >/dev/null 2>&1", NULL)) return unzipDlc("mod.key", NULL, NULL);
	if (commandMatches(command, "unzip -oqq \"" DLC "\" -x mod.key -d \"" MERGE "\"", NULL)) return unzipDlc(NULL, "mod.key", MERGE);
	if (commandMatches(command, "unzip -oqq \"" DLC "\" mod.key -d \"" MERGE "\"", NULL)) return unzipDlc("mod.key", NULL, MERGE);
	/* EET and EET_end: their own files */
	if (commandMatches(command, "rm -rf \"" TEMP "\"", NULL)) return vfs_remove_tree(TEMP) ? 1 : 0;
	if (commandMatches(command, "rm -rf \"" TEMP "_end\"", NULL)) return vfs_remove_tree(TEMP "_end") ? 1 : 0;
	if (commandMatches(command, "chmod +x \"" WEIDU "\" >/dev/null", NULL)) return 0;
	if (commandMatches(command, "echo $(uname -m) >arch_var.txt", NULL)) {
		writeFile("arch_var.txt", "x86_64\n", 7);
		return 0;
	}
	/* EET: icons and shortcuts on the player's desktop; there is none */
	if (commandMatches(command, "chmod +x \"" TEMP "/get_paths.sh\"; \"" TEMP "/get_paths.sh\"", NULL)) return 0;
	if (commandMatches(command, "chmod +x \"" TEMP "/install_icons.sh\"; \"" TEMP "/install_icons.sh\"", NULL)) return 0;
	if (commandMatches(command, "chmod +x \"" TEMP "/install_shortcuts.sh\"; \"" TEMP "/install_shortcuts.sh\"", NULL)) return 0;
	/* EET: BG:EE's texts and files */
	if (commandMatches(command, BG1 "--traify# 200000 --traify-tlk --out \"" TEMP "/bgee.tra\"", NULL)) {
		return innerWeidu("--traify#", "200000", "--traify-tlk", "--out", TEMP "/bgee.tra");
	}
	if (commandMatches(command, BG1 "--out \"%p\" --biff-get-rest \"%r\"", part) && !strncmp(part[0], TEMP "/", strlen(TEMP "/"))) {
		return innerWeidu("--out", part[0], "--biff-get-rest", part[1], NULL);
	}
	/* EET_end: texts for changing the player's old saves, in the folder of the original game's */
	if (commandMatches(command, "rm -f \"" EET_USER "/save/saves.tra\"", NULL)) return 0;
	if (commandMatches(command, WEIDU " --noautoupdate --no-auto-tp2 --traify-tlk --min 271375 --out \"" EET_USER "/save/saves.tra\"", NULL)) return 0;
	fail("the mod wants to run a program this installer does not know: %s", command);
}

/* --- the stages --- */

static void checkInstalled(const char* folder, const char* component)
{
	static char log[1 << 16];
	char path[256];
	snprintf(path, sizeof(path), "%s/WeiDU.log", folder);
	int fd = vfs_open(path, O_RDONLY);
	ssize_t len = 0, got = 0;
	while (fd >= 0 && (size_t) len < sizeof(log) - 1 && (got = vfs_read(fd, log + len, sizeof(log) - 1 - (size_t) len)) > 0) len += got;
	if (fd < 0 || got < 0) fail("%s is missing: nothing was installed", path);
	vfs_close(fd);
	log[len] = 0;
	size_t size = strlen(component);
	for (const char* p = log; p; p = strchr(p, '\n')) {
		if (*p == '\n') p++;
		if (!strncasecmp(p, component, size)) return;
	}
	fail("%s was not installed (it is not in %s)", component, path);
}

/* Runs setup-MOD in folder; component is the line it must leave in WeiDU.log. */
static void install(const char* stage, int64_t lines, const char* folder, const char* mod, char** more, const char* component)
{
	char setup[64], program[128];
	snprintf(setup, sizeof(setup), "./setup-%s", mod);
	snprintf(program, sizeof(program), "%s/setup-%s", folder, mod);
	writeFile(program, "WeiDU\n", 6); /* EET copies the program it runs in */
	char* args[24] = { setup, "--use-lang", "en_US", "--skip-at-view", "--noautoupdate", "--no-exit-pause", "--language", "0" };
	for (int n = 8; *more && n < 23; n++) args[n] = *more++;
	K->stage = stage;
	K->lines = 0;
	K->allLines = lines;
	K->failed = 0;
	K->logAt = 0;
	say("%s", stage);
	hostProgress(stage, (int) strlen(stage), 0, lines);
	int status = runWeidu(args, folder);
	if (status) fail("%s: WeiDU ended with %d", mod, status);
	if (K->failed) fail("%s was not installed, or with warnings", mod);
	checkInstalled(folder, component);
	say("  done: %lld lines, %zu MiB of memory in use", (long long) K->lines, __builtin_wasm_memory_size(0) / 16);
	K->logAt = 0;
}

static int hashFile(const char* path, const char* name)
{
	static char buf[1 << 20];
	Sha256 s;
	char hex[65], text[1200];
	uint64_t size = 0;
	int fd = vfs_open(path, O_RDONLY);
	if (fd < 0) return -1;
	sha256Start(&s);
	ssize_t got;
	while ((got = vfs_read(fd, buf, sizeof(buf))) > 0) {
		sha256Add(&s, buf, (size_t) got);
		size += (uint64_t) got;
	}
	vfs_close(fd);
	if (got < 0) return -1;
	sha256End(&s, hex);
	int len = snprintf(text, sizeof(text), "%s %llu %s\n", hex, (unsigned long long) size, name);
	if (len < 0 || (size_t) len >= sizeof(text)) return -1;
	sha256Add(&K->tree, text, (size_t) len);
	K->files++;
	return 0;
}

int eetPut(const char* path, const char* to, const char* append)
{
	char out[1200];
	if (snprintf(out, sizeof(out), "/out/%s", to) >= (int) sizeof(out)) return -1;
	for (char* p = out + strlen("/out/"); (p = strchr(p, '/')); p++) {
		*p = 0;
		int bad = mkdir(out, 0777) && errno != EEXIST;
		*p = '/';
		if (bad) return -1;
	}
	if (append) {
		size_t len = strlen(append);
		int fd = vfs_open(path, O_WRONLY);
		if (fd < 0 || vfs_lseek(fd, 0, SEEK_END) < 0 || vfs_write(fd, append, len) != (ssize_t) len || vfs_close(fd)) return -1;
	}
	if (!strncmp(to, "server/game/", 12)) {
		if (hashFile(path, to)) return -1;
		progress(K->files);
	}
	return vfs_take(path, out);
}

/* Is it the known result? From other files (known 0) it cannot be. */
static void checkResult(int known)
{
	char hex[65], want[128] = "";
	sha256End(&K->tree, hex);
	int fd = open("/self/result.txt", O_RDONLY);
	if (fd < 0 || read(fd, want, sizeof(want) - 1) < 65 || want[64] != ' ') fail("the installer's result.txt is damaged");
	close(fd);
	want[64] = 0;
	say("the game: %u files, %s", K->files, hex);
	if (!known) {
		say("NOT the known release: this game was not tested, and others can play it only with the same rune");
		return;
	}
	if (strcmp(want, hex) != 0) fail("this is not the known result (%s, %.*s files): nothing is built", want, (int) strcspn(want + 65, "\n"), want + 65);
	say("the same as the known result");
}

int main(void)
{
	runsStart();
	int known = checkFiles();
	if (mkdir("/out/.s", 0777)) fail("cannot make the work folder: %s", strerror(errno));
	vfs_mount("/self/mods/eet", "/game"); /* when the installer brings them (pack-eet-installer.sh) */
	vfs_mount("/self/mods/dlcmerger", "/bgee");
	vfs_mount("/in/eet", "/game");
	vfs_mount("/in/bg2ee", "/game");
	vfs_mount("/in/dlcmerger", "/bgee");
	vfs_mount("/in/bgee", "/bgee");
	vfs_mount("/self/engine", "/engine");
	vfs_mount(NULL, "/home"); /* WeiDU looks for the player's own folder there */
	vfs_start("/tmp", "/out/.s", "/home");

	/* BG:EE's own texts are not needed: the DLC replaces them. WeiDU wants some, so an empty list until then. */
	if (!exists("/bgee/lang/en_US/dialog.tlk")) writeFile("/bgee/lang/en_US/dialog.tlk", "TLK V1  \0\0\0\0\0\0\022\0\0\0", 18);
	/* EET renames these two and puts empty ones of its own in their place; GemRB plays none. */
	const char* renamed[] = { "/game/movies/daynite.wbm", "/game/movies/niteday.wbm" };
	if (!exists("/game/movies") && vfs_mkdir("/game/movies", 0777)) fail("cannot make /game/movies: %s", strerror(errno));
	for (int i = 0; i < 2; i++) {
		if (!exists(renamed[i])) writeFile(renamed[i], "none\n", 5);
	}
	char* merge[] = { "--force-install", "1", NULL };
	install("Siege of Dragonspear into Baldur's Gate", 1184, "/bgee", "DlcMerger", merge, "~DLCMERGER/DLCMERGER.TP2~ #0 #1");
	if (!exists("/bgee/movies/sodcin05.wbm")) fail("the merge left no movies/sodcin05.wbm");

	char* core[] = { "--force-install", "0", "--args-list", "p", "/bgee", NULL };
	install("Baldur's Gate into Baldur's Gate II (EET)", 54605, "/game", "EET", core, "~EET/EET.TP2~ #0 #0");
	say("  EET started WeiDU %d times", K->innerRuns);
	if (!exists("/game/override/EET.flag")) fail("EET left no override/EET.flag");
	if (vfs_remove_tree("/bgee")) fail("cannot remove the work folder: %s", strerror(errno));

	char* end[] = { "--force-install", "0", NULL };
	install("Finishing (EET_end)", 8274, "/game", "EET_end", end, "~EET_END/EET_END.TP2~ #0 #0");

	/* the 5e layer's installer uses EET's functions for mods */
	if (eetPut("/game/EET/other/EET_functions.tph", "server/game/EET/other/EET_functions.tph", NULL)) fail("cannot keep EET's functions: %s", strerror(errno));
	if (vfs_remove_tree("/game/weidu_external") || vfs_remove_tree("/game/EET") || vfs_remove_tree("/game/EET_end")) fail("cannot remove the work files: %s", strerror(errno));
	K->stage = "The game for GemRB";
	K->lines = 0;
	K->allLines = 15639;
	K->files = 0;
	sha256Start(&K->tree);
	say("%s", K->stage);
	eetConvert();
	fflush(stdout);
	checkResult(known);
	if (vfs_remove_tree("/game")) fail("cannot remove the work files: %s", strerror(errno));
	if (rmdir("/out/.s")) fail("work files are left: %s", strerror(errno));
	const char* text = known ? "Baldur's Gate, Siege of Dragonspear and Baldur's Gate II as one game (EET) for GemRB; the same as the known one." : "Baldur's Gate, Siege of Dragonspear and Baldur's Gate II as one game (EET) for GemRB, from other files than the known ones: not tested.";
	hostSummary(text, (int) strlen(text));
	return 0;
}
