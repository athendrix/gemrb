/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The parts of the installers that take untrusted input, run natively (run-tests.sh makes the zip files):
 *
 *   installer-test WORK_DIR      WORK_DIR holds zips/ and layer/ */
#define VFS_IMPLEMENTATION
#include "commands.h"
#include "sha256.h"
#include "unzip.h"
#include "vfs.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;

#define CHECK(what) \
	do { \
		checks++; \
		if (!(what)) { \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #what); \
			failures++; \
		} \
	} while (0)

static void testCommands(void)
{
	char part[2][256];
	const char* get = "weidu --out \"%p\" --biff-get-rest \"%r\"";
	CHECK(commandMatches("which unzip >/dev/null 2>&1", "which unzip >/dev/null 2>&1", NULL));
	CHECK(!commandMatches("which unzip >/dev/null 2>&1; id", "which unzip >/dev/null 2>&1", NULL));
	CHECK(!commandMatches("which unzip", "which unzip >/dev/null 2>&1", NULL));
	CHECK(!commandMatches("", "which", NULL));
	CHECK(commandMatches("weidu --out \"weidu_external/temp/EET/are\" --biff-get-rest \"^.*\\.are$\"", get, part));
	CHECK(!strcmp(part[0], "weidu_external/temp/EET/are") && !strcmp(part[1], "^.*\\.are$"));
	static const char* const bad[] = {
		"weidu --out \"../x\" --biff-get-rest \"a\"", "weidu --out \"a/../x\" --biff-get-rest \"a\"", "weidu --out \"/x\" --biff-get-rest \"a\"",
		"weidu --out \"a//x\" --biff-get-rest \"a\"", "weidu --out \"a/\" --biff-get-rest \"a\"", "weidu --out \"\" --biff-get-rest \"a\"",
		"weidu --out \".\" --biff-get-rest \"a\"", "weidu --out \"a\" --biff-get-rest \"$(id)\"", "weidu --out \"a\" --biff-get-rest \"`id`\"",
		"weidu --out \"a\" --biff-get-rest \"a\" ", "weidu --out \"a\" --biff-get-rest \"a\"\n", "weidu --out \"a\"; id; \"a\" --biff-get-rest \"a\"",
		"weidu --out \"a b\" --biff-get-rest \"a\"", "weidu --out \"a\" --biff-get-rest \"a\" \"b\"", "weidu --out \"a\" --biff-get-rest \"\"",
		"weidu --out \"a\\b\" --biff-get-rest \"a\""
	};
	for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) CHECK(!commandMatches(bad[i], get, part));
	char many[600] = "weidu --out \"";
	memset(many + strlen(many), 'a', 300);
	strcat(many, "\" --biff-get-rest \"a\"");
	CHECK(!commandMatches(many, get, part));
}

static void hashOf(const void* data, size_t size, size_t step, char hex[65])
{
	Sha256 s;
	sha256Start(&s);
	for (size_t at = 0; at < size; at += step) sha256Add(&s, (const char*) data + at, size - at < step ? size - at : step);
	sha256End(&s, hex);
}

static void testHash(void)
{
	char hex[65], again[65];
	hashOf("", 0, 1, hex);
	CHECK(!strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
	hashOf("abc", 3, 3, hex);
	CHECK(!strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
	static char million[1000000];
	memset(million, 'a', sizeof(million));
	hashOf(million, sizeof(million), sizeof(million), hex);
	CHECK(!strcmp(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
	for (size_t step = 1; step < 200; step += 7) {
		hashOf(million, sizeof(million), step, again);
		CHECK(!strcmp(hex, again));
	}
}

static int holds(const char* path, const char* text)
{
	char buf[256];
	struct stat st;
	int fd = vfs_open(path, O_RDONLY);
	if (fd < 0) return 0;
	ssize_t n = vfs_read(fd, buf, sizeof(buf));
	int same = n == (ssize_t) strlen(text) && !memcmp(buf, text, (size_t) n) && !vfs_read(fd, buf, 1);
	same = same && !vfs_fstat(fd, &st) && st.st_size == n && !vfs_stat(path, &st) && st.st_size == n;
	same = same && vfs_lseek(fd, -1, SEEK_END) == n - 1 && vfs_read(fd, buf, 9) == 1 && buf[0] == text[n - 1];
	vfs_close(fd);
	return same;
}

static void writeText(const char* path, const char* text)
{
	int fd = vfs_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	CHECK(fd >= 0 && vfs_write(fd, text, strlen(text)) == (ssize_t) strlen(text));
	vfs_close(fd);
}

static void testUnzip(void)
{
	const char* why;
	CHECK(unzip("zips/good.zip", "mod.key", NULL, NULL, &why) == 1);
	CHECK(unzip("zips/good.zip", "other", NULL, NULL, &why) == 0);
	CHECK(unzip("zips/good.zip", NULL, "mod.key", "good", &why) == 3);
	CHECK(holds("good/stored.txt", "stored as it is") && holds("good/data/deep/packed.txt", "packed packed packed packed packed"));
	CHECK(vfs_access("good/mod.key", F_OK));
	CHECK(unzip("zips/good.zip", "mod.key", NULL, "good", &why) == 1 && holds("good/mod.key", "KEY"));
	/* a stored file is a part of the archive until it is written */
	int fd = vfs_open("good/stored.txt", O_WRONLY);
	CHECK(fd >= 0 && vfs_write(fd, "ST", 2) == 2);
	vfs_close(fd);
	CHECK(holds("good/stored.txt", "STored as it is"));
	CHECK(unzip("zips/good.zip", "stored.txt", NULL, "again", &why) == 1 && holds("again/stored.txt", "stored as it is"));
	static const char* const bad[] = { "dotdot", "dotdot-inside", "absolute", "drive", "backslash", "double-slash", "dot", "control", "link", "locked", "long", "deep",
					   "crc", "shorter", "longer", "bomb", "method", "truncated", "no-end", "table", "outside", "count", "empty-name" };
	for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
		char zip[64], to[64];
		snprintf(zip, sizeof(zip), "zips/%s.zip", bad[i]);
		snprintf(to, sizeof(to), "out-%s", bad[i]);
		struct stat st;
		CHECK(!vfs_stat(zip, &st));
		int n = unzip(zip, NULL, NULL, to, &why);
		if (n != -1 || !why) printf("%s: %d\n", bad[i], n);
		CHECK(n == -1 && why);
	}
	CHECK(vfs_access("/escaped.txt", F_OK) && vfs_access("/game/escaped.txt", F_OK));
}

static void testFiles(const char* work)
{
	char spelled[4096];
	CHECK(holds("Folder/A.txt", "from the layer") && vfs_access("folder/a.TXT", F_OK));
	CHECK(vfs_case_path("folder/a.TXT", spelled) && !strcmp(spelled, "./Folder/A.txt"));
	/* copies share their content until one is written */
	CHECK(!vfs_clone("Folder/A.txt", "copy.txt") && !vfs_clone("copy.txt", "copy2.txt"));
	writeText("copy.txt", "changed");
	CHECK(holds("copy.txt", "changed") && holds("copy2.txt", "from the layer") && holds("Folder/A.txt", "from the layer"));
	CHECK(!vfs_clone("copy.txt", "copy3.txt") && !vfs_unlink("copy.txt") && holds("copy3.txt", "changed"));
	CHECK(!vfs_rename("Folder/A.txt", "moved.txt") && holds("moved.txt", "from the layer") && vfs_access("Folder/A.txt", F_OK));
	/* a program that is gone leaves neither open files nor its folder */
	void* outer = vfs_enter();
	int fd = vfs_open("moved.txt", O_RDONLY);
	CHECK(fd >= 0 && !vfs_chdir("Folder"));
	vfs_leave(outer);
	char buf[4];
	CHECK(vfs_read(fd, buf, 1) < 0 && holds("moved.txt", "from the layer"));
	/* out of the index, and trees */
	char out[4200];
	snprintf(out, sizeof(out), "%s/taken", work);
	CHECK(!vfs_take("copy3.txt", out) && vfs_access("copy3.txt", F_OK));
	CHECK(!vfs_clone("moved.txt", "Folder/x/y") || errno == ENOENT);
	CHECK(vfs_remove_tree(".") && errno == EBUSY);
	CHECK(!vfs_mkdir("tree", 0777) && !vfs_mkdir("tree/a", 0777));
	writeText("tree/a/b", "x");
	CHECK(!vfs_remove_tree("tree") && vfs_access("tree", F_OK) && !vfs_remove_tree("tree"));
}

int main(int argc, char** argv)
{
	if (argc != 2 || chdir(argv[1])) return 2;
	vfs_mount("layer", "/game");
	vfs_mount("zips", "/game/zips");
	vfs_start("scratch", "scratch", "/game");
	testCommands();
	testHash();
	testUnzip();
	testFiles(".");
	printf("%d checks, %d failed\n", checks, failures);
	return failures != 0;
}
