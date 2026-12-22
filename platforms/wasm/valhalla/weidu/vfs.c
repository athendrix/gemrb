/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Files are found by an index in memory (one node per file or folder, a hash table over parent and lower-case name),
 * filled from the read-only layers folder by folder when first needed. WeiDU resolves the letter case of every path it
 * uses by listing each folder on the way; here that is one look-up per component. A file that is written lives in the
 * scratch folder under a number; renames and deletions change the index only. Folders list their entries in the order
 * they were made, the layers' (sorted by the sandbox) first. */
#define VFS_IMPLEMENTATION
#include "vfs.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_LAYERS = 4,
       MAX_VPATH = 4096 };

typedef struct Node Node;
struct Node {
	Node* parent;
	Node *first, *last; /* children, in order */
	Node *next, *prev;
	Node* chain; /* hash bucket */
	char* name;
	char* source[MAX_LAYERS]; /* a folder's folders in the layers, a file's own file in source[0] */
	uint32_t hash;
	uint32_t upper; /* the scratch file's number, 0: in a layer */
	uint8_t isDir;
	uint8_t listed;
};

/* a snapshot of a folder's names, one after another: the caller may add or delete files while it reads */
struct VfsDir {
	char* names;
	char* next;
	struct dirent* entry;
};

static Node root;
static Node* cwd = &root;
static Node** table;
static size_t tableSize, nodeCount;
static const char* scratchDir = "/tmp";
static uint32_t scratchCount;
static char** gone;
static size_t goneCount, goneSize;

static void* need(void* p)
{
	if (!p) {
		fputs("weidu: out of memory\n", stderr);
		exit(3);
	}
	return p;
}

static unsigned char fold(unsigned char c)
{
	return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static uint32_t hashName(const Node* parent, const char* name, size_t len)
{
	uint32_t h = 2166136261u ^ (uint32_t) (uintptr_t) parent;
	for (size_t i = 0; i < len; i++) h = (h ^ fold((unsigned char) name[i])) * 16777619u;
	return h ^ (h >> 15);
}

static int sameFolded(const char* a, const char* b, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		if (fold((unsigned char) a[i]) != fold((unsigned char) b[i])) return 0;
	}
	return a[len] == 0;
}

static void grow(void)
{
	size_t size = tableSize ? tableSize * 2 : 1 << 15;
	Node** t = need(calloc(size, sizeof(Node*)));
	/* walk the old buckets back to front so that older nodes stay behind newer ones */
	for (size_t i = 0; i < tableSize; i++) {
		Node* n = table[i];
		Node* reversed = NULL;
		while (n) {
			Node* next = n->chain;
			n->chain = reversed;
			reversed = n;
			n = next;
		}
		while (reversed) {
			Node* next = reversed->chain;
			reversed->chain = t[reversed->hash & (size - 1)];
			t[reversed->hash & (size - 1)] = reversed;
			reversed = next;
		}
	}
	free(table);
	table = t;
	tableSize = size;
}

static void link_(Node* parent, Node* n, const char* name, size_t len)
{
	if (nodeCount * 2 >= tableSize) grow();
	n->name = need(malloc(len + 1));
	memcpy(n->name, name, len);
	n->name[len] = 0;
	n->parent = parent;
	n->next = NULL;
	n->prev = parent->last;
	if (parent->last)
		parent->last->next = n;
	else
		parent->first = n;
	parent->last = n;
	n->hash = hashName(parent, name, len);
	n->chain = table[n->hash & (tableSize - 1)];
	table[n->hash & (tableSize - 1)] = n;
	nodeCount++;
}

static void unlink_(Node* n)
{
	Node** at = &table[n->hash & (tableSize - 1)];
	while (*at != n) at = &(*at)->chain;
	*at = n->chain;
	if (n->prev)
		n->prev->next = n->next;
	else
		n->parent->first = n->next;
	if (n->next)
		n->next->prev = n->prev;
	else
		n->parent->last = n->prev;
	free(n->name);
	n->name = NULL;
	nodeCount--;
}

static void list(Node* dir);

static Node* child(Node* dir, const char* name, size_t len, int anyCase)
{
	list(dir);
	uint32_t h = hashName(dir, name, len);
	Node* found = NULL;
	for (Node* n = table[h & (tableSize - 1)]; n; n = n->chain) {
		if (n->hash != h || n->parent != dir || !sameFolded(n->name, name, len)) continue;
		if (!memcmp(n->name, name, len)) {
			if (!anyCase) return n;
			found = n; /* the last in the chain is the oldest, the first a listing shows */
		} else if (anyCase) {
			found = n;
		}
	}
	return found;
}

static Node* add(Node* dir, const char* name, size_t len, int isDir)
{
	Node* n = need(calloc(1, sizeof(Node)));
	n->isDir = isDir;
	link_(dir, n, name, len);
	return n;
}

static char* join(const char* a, const char* b)
{
	size_t la = strlen(a), lb = strlen(b);
	char* s = need(malloc(la + lb + 2));
	memcpy(s, a, la);
	s[la] = '/';
	memcpy(s + la + 1, b, lb + 1);
	return s;
}

static void list(Node* dir)
{
	if (dir->listed) return;
	dir->listed = 1;
	if (!tableSize) grow();
	for (int l = 0; l < MAX_LAYERS && dir->source[l]; l++) {
		DIR* d = opendir(dir->source[l]);
		if (!d) {
			fprintf(stderr, "weidu: cannot list %s: %s\n", dir->source[l], strerror(errno));
			exit(3);
		}
		struct dirent* e;
		while ((e = readdir(d))) {
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
			int isDir = e->d_type == DT_DIR;
			Node* n = child(dir, e->d_name, strlen(e->d_name), 0);
			if (n && !(n->isDir && isDir)) continue; /* the first layer wins */
			if (!n) n = add(dir, e->d_name, strlen(e->d_name), isDir);
			int slot = 0;
			while (slot < MAX_LAYERS && n->source[slot]) slot++;
			if (slot < MAX_LAYERS) n->source[slot] = join(dir->source[l], e->d_name);
		}
		closedir(d);
	}
}

/* The node of path, or NULL with errno. With parent: the folder it is or would be in, and its last name. */
static Node* walk(const char* path, Node** parent, const char** last, size_t* lastLen)
{
	Node* n = path[0] == '/' ? &root : cwd;
	Node* dir = n;
	if (parent) *parent = NULL;
	if (!path[0]) {
		errno = ENOENT;
		return NULL;
	}
	while (*path) {
		while (*path == '/') path++;
		if (!*path) break;
		size_t len = strcspn(path, "/");
		const char* after = path + len;
		while (*after == '/') after++;
		if (!n->isDir) {
			errno = ENOTDIR;
			return NULL;
		}
		if (len == 1 && path[0] == '.') {
			path = after;
			continue;
		}
		if (len == 2 && path[0] == '.' && path[1] == '.') {
			n = n->parent ? n->parent : n;
			path = after;
			continue;
		}
		dir = n;
		if (!*after && parent) {
			*parent = dir;
			*last = path;
			*lastLen = len;
		}
		n = child(dir, path, len, 0);
		if (!n) {
			errno = ENOENT;
			return NULL;
		}
		path = after;
	}
	return n;
}

static void scratchPath(char* out, size_t size, uint32_t id)
{
	snprintf(out, size, "%s/w%u", scratchDir, (unsigned) id);
}

static void pathOf(const Node* n, char* out, size_t size)
{
	if (!n->parent) {
		out[0] = 0;
		return;
	}
	pathOf(n->parent, out, size);
	size_t len = strlen(out);
	if (len + strlen(n->name) + 2 > size) {
		fputs("weidu: path too long\n", stderr);
		exit(3);
	}
	out[len] = '/';
	strcpy(out + len + 1, n->name);
}

static void remember(const Node* n)
{
	char path[MAX_VPATH];
	pathOf(n, path, sizeof(path));
	if (goneCount == goneSize) {
		goneSize = goneSize ? goneSize * 2 : 64;
		gone = need(realloc(gone, goneSize * sizeof(char*)));
	}
	gone[goneCount++] = need(strdup(path));
}

int vfs_mount(const char* from, const char* at)
{
	Node* n = &root;
	root.isDir = 1;
	if (!tableSize) grow();
	while (*at) {
		while (*at == '/') at++;
		if (!*at) break;
		size_t len = strcspn(at, "/");
		Node* c = child(n, at, len, 0);
		n = c ? c : add(n, at, len, 1);
		at += len;
	}
	if (!from) return 0;
	for (int l = 0; l < MAX_LAYERS; l++) {
		if (!n->source[l]) {
			n->source[l] = need(strdup(from));
			return 0;
		}
	}
	return -1;
}

void vfs_start(const char* scratch, const char* at)
{
	scratchDir = scratch;
	root.isDir = 1;
	if (vfs_chdir(at)) {
		fprintf(stderr, "weidu: no folder %s\n", at);
		exit(3);
	}
}

static int copyUp(Node* n, int keep)
{
	char to[256];
	scratchPath(to, sizeof(to), ++scratchCount);
	int out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (out < 0) return -1;
	if (keep) {
		static char buf[1 << 16];
		int in = open(n->source[0], O_RDONLY);
		ssize_t got = -1;
		if (in >= 0) {
			while ((got = read(in, buf, sizeof(buf))) > 0) {
				if (write(out, buf, (size_t) got) != got) {
					got = -1;
					break;
				}
			}
			close(in);
		}
		if (got < 0) {
			close(out);
			return -1;
		}
	}
	close(out);
	n->upper = scratchCount;
	return 0;
}

int vfs_open(const char* path, int flags, ...)
{
	Node* dir;
	const char* last;
	size_t len;
	int writes = (flags & O_ACCMODE) != O_RDONLY;
	Node* n = walk(path, &dir, &last, &len);
	if (!n) {
		if (errno != ENOENT || !(flags & O_CREAT) || !dir) return -1;
		n = add(dir, last, len, 0);
		if (copyUp(n, 0)) return -1;
	} else if ((flags & O_CREAT) && (flags & O_EXCL)) {
		errno = EEXIST;
		return -1;
	} else if (n->isDir) {
		if (writes) {
			errno = EISDIR;
			return -1;
		}
		errno = EACCES;
		return -1;
	} else if ((writes || (flags & O_TRUNC)) && !n->upper && copyUp(n, !(flags & O_TRUNC))) {
		return -1;
	}
	if (!n->upper) return open(n->source[0], O_RDONLY);
	char at[256];
	scratchPath(at, sizeof(at), n->upper);
	return open(at, flags & ~(O_CREAT | O_EXCL));
}

int vfs_stat(const char* path, struct stat* st)
{
	Node* n = walk(path, NULL, NULL, NULL);
	if (!n) return -1;
	if (n->isDir) {
		memset(st, 0, sizeof(*st));
		st->st_mode = S_IFDIR | 0777;
		st->st_nlink = 1;
		return 0;
	}
	int r;
	if (n->upper) {
		char at[256];
		scratchPath(at, sizeof(at), n->upper);
		r = stat(at, st);
	} else {
		r = stat(n->source[0], st);
	}
	st->st_mode = S_IFREG | 0777; /* wasi has no permissions, and stat gives none */
	return r;
}

int vfs_access(const char* path, int mode)
{
	(void) mode;
	return walk(path, NULL, NULL, NULL) ? 0 : -1;
}

static void freeNode(Node* n)
{
	for (int l = 0; l < MAX_LAYERS; l++) free(n->source[l]);
	free(n);
}

static void drop(Node* n)
{
	if (n->upper) {
		char at[256];
		scratchPath(at, sizeof(at), n->upper);
		unlink(at);
	}
	if (!n->isDir && n->source[0]) remember(n);
	unlink_(n);
	freeNode(n);
}

int vfs_unlink(const char* path)
{
	Node* n = walk(path, NULL, NULL, NULL);
	if (!n) return -1;
	if (n->isDir) {
		errno = EISDIR;
		return -1;
	}
	drop(n);
	return 0;
}

int vfs_rmdir(const char* path)
{
	Node* n = walk(path, NULL, NULL, NULL);
	if (!n) return -1;
	if (!n->isDir) {
		errno = ENOTDIR;
		return -1;
	}
	list(n);
	if (n->first || n == cwd || n == &root) {
		errno = ENOTEMPTY;
		return -1;
	}
	drop(n);
	return 0;
}

int vfs_mkdir(const char* path, ...)
{
	Node* dir;
	const char* last;
	size_t len;
	Node* n = walk(path, &dir, &last, &len);
	if (n) {
		errno = EEXIST;
		return -1;
	}
	if (errno != ENOENT || !dir) return -1;
	add(dir, last, len, 1)->listed = 1;
	return 0;
}

int vfs_rename(const char* from, const char* to)
{
	Node* dir;
	const char* last;
	size_t len;
	Node* n = walk(from, NULL, NULL, NULL);
	if (!n) return -1;
	if (n->isDir) { /* WeiDU renames files only */
		errno = ENOSYS;
		return -1;
	}
	Node* old = walk(to, &dir, &last, &len);
	if (!old && (errno != ENOENT || !dir)) return -1;
	if (old == n) return 0;
	if (old && old->isDir) {
		errno = EISDIR;
		return -1;
	}
	if (!n->upper && copyUp(n, 1)) return -1;
	uint32_t upper = n->upper;
	n->upper = 0;
	drop(n);
	if (old) {
		if (old->upper) {
			char at[256];
			scratchPath(at, sizeof(at), old->upper);
			unlink(at);
		}
	} else {
		old = add(dir, last, len, 0);
	}
	old->upper = upper;
	return 0;
}

int vfs_chdir(const char* path)
{
	Node* n = walk(path, NULL, NULL, NULL);
	if (!n) return -1;
	if (!n->isDir) {
		errno = ENOTDIR;
		return -1;
	}
	cwd = n;
	return 0;
}

char* vfs_getcwd(char* buf, size_t size)
{
	char path[MAX_VPATH];
	pathOf(cwd, path, sizeof(path));
	if (!path[0]) strcpy(path, "/");
	if (!buf) return strdup(path);
	if (strlen(path) + 1 > size) {
		errno = ERANGE;
		return NULL;
	}
	return strcpy(buf, path);
}

VfsDir* vfs_opendir(const char* path)
{
	Node* n = walk(path, NULL, NULL, NULL);
	if (!n) return NULL;
	if (!n->isDir) {
		errno = ENOTDIR;
		return NULL;
	}
	list(n);
	VfsDir* d = need(calloc(1, sizeof(VfsDir)));
	size_t bytes = 5; /* ".", "..", each with its end */
	for (Node* c = n->first; c; c = c->next) bytes += strlen(c->name) + 1;
	d->entry = need(calloc(1, sizeof(struct dirent) + 256));
	char* p = d->names = d->next = need(malloc(bytes + 1));
	memcpy(p, ".\0..", 5);
	p += 5;
	for (Node* c = n->first; c; c = c->next) {
		size_t len = strlen(c->name) + 1;
		memcpy(p, c->name, len);
		p += len;
	}
	*p = 0;
	return d;
}

struct dirent* vfs_readdir(VfsDir* d)
{
	size_t len = strlen(d->next);
	if (!len) return NULL;
	size_t kept = len < 255 ? len : 255; /* the sandbox's longest name */
	d->entry->d_ino = 1;
	d->entry->d_type = DT_UNKNOWN;
	memcpy(d->entry->d_name, d->next, kept);
	d->entry->d_name[kept] = 0;
	d->next += len + 1;
	return d->entry;
}

void vfs_rewinddir(VfsDir* d)
{
	d->next = d->names;
}

int vfs_closedir(VfsDir* d)
{
	free(d->entry);
	free(d->names);
	free(d);
	return 0;
}

int vfs_case_path(const char* path, char* out)
{
	Node* n = &root;
	size_t len = 0;
	int last = 0;
	if (path[0] == '/') {
		path++;
	} else {
		n = cwd;
		out[len++] = '.';
	}
	out[len] = 0;
	while (1) {
		size_t part = strcspn(path, "/");
		if (last || !n || !n->isDir) return 0;
		out[len++] = '/';
		Node* found;
		if (part == 1 && path[0] == '.')
			found = n;
		else if (part == 2 && path[0] == '.' && path[1] == '.')
			found = n->parent ? n->parent : n;
		else
			found = part ? child(n, path, part, 1) : NULL;
		const char* name = path;
		if (found && !(part <= 2 && path[0] == '.' && (part == 1 || path[1] == '.'))) name = found->name;
		memcpy(out + len, name, part);
		len += part;
		out[len] = 0;
		if (found)
			n = found;
		else
			last = 1;
		if (!path[part]) return 1;
		path += part + 1;
	}
}

static int changes(Node* dir, VfsEach each, void* ctx)
{
	char path[MAX_VPATH];
	if (!dir->listed) return 0; /* never looked into: nothing changed */
	for (Node* n = dir->first; n; n = n->next) {
		int r = 0;
		if (n->isDir) {
			r = changes(n, each, ctx);
		} else if (n->upper) {
			char at[256];
			scratchPath(at, sizeof(at), n->upper);
			pathOf(n, path, sizeof(path));
			r = each(ctx, path, at);
		}
		if (r) return r;
	}
	return 0;
}

int vfs_changes(const char* at, VfsEach each, void* ctx)
{
	Node* n = walk(at, NULL, NULL, NULL);
	if (!n) return -1;
	int r = changes(n, each, ctx);
	size_t len = strlen(at);
	for (size_t i = 0; !r && i < goneCount; i++) {
		if (strncmp(gone[i], at, len) || gone[i][len] != '/') continue;
		char path[MAX_VPATH + 2];
		struct stat st;
		/* made again, maybe in another letter case */
		if (vfs_case_path(gone[i], path) && !vfs_stat(path, &st)) continue;
		r = each(ctx, gone[i], NULL);
	}
	return r;
}
