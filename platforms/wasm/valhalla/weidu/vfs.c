/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Files are found by an index in memory (one node per file or folder, a hash table over parent and lower-case name),
 * filled from the read-only layers folder by folder when first needed. WeiDU resolves the letter case of every path it
 * uses by listing each folder on the way; here that is one look-up per component. What a file holds is a blob: a file
 * of a layer, a part of one (the DLC's archive holds its files as they are), or a file written to a scratch folder
 * under a number. Renames, copies and deletions change the index only; a blob several files share is copied when one of
 * them is written. Folders list their entries in the order they were made, the layers' (sorted by the sandbox) first.
 *
 * Everything the index holds is in vfsArena, outside the C heap: runs.c resets the rest of the memory between WeiDU's
 * runs. */
#define VFS_IMPLEMENTATION
#include "vfs.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_LAYERS = 4,
       MAX_VPATH = 4096,
       MAX_FDS = 1024,
       ARENA = 96 << 20 };

typedef struct {
	char* path; /* the sandbox's file */
	uint64_t offset, size; /* the part of it; size VFS_ALL: the whole file */
	uint32_t refs;
	uint32_t scratch; /* its number in a scratch folder, 0: in a layer, never written */
} Blob;

typedef struct Node Node;
struct Node {
	Node* parent;
	Node *first, *last; /* children, in order */
	Node *next, *prev;
	Node* chain; /* hash bucket */
	char* name;
	Blob* blob; /* a file's content */
	char** source; /* a folder's folders in the layers (MAX_LAYERS), or NULL */
	uint32_t hash;
	uint8_t isDir;
	uint8_t listed;
	uint8_t made; /* written, moved or copied here: not a layer's file at its own place */
};

/* a snapshot of a folder's names, one after another: the caller may add or delete files while it reads */
struct VfsDir {
	char* names;
	char* next;
	struct dirent* entry;
};

/* a descriptor that shows a part of its file */
typedef struct {
	uint64_t offset, size, at;
	uint8_t open, part;
} Fd;

enum { SMALL = 512,
       CLASSES = SMALL / 16 + 1,
       POWERS = 32 };

/* all of this file's state: the first thing in the arena */
typedef struct {
	size_t used;
	void* freeSmall[CLASSES]; /* pieces of 16 * i bytes */
	void* freeLarge[POWERS]; /* of 1 << i bytes */
	Node root;
	Node* cwd;
	Node** table;
	size_t tableSize, nodeCount;
	const char *temporary, *keep;
	uint32_t scratchCount;
	char** gone;
	size_t goneCount, goneSize;
	Fd fds[MAX_FDS];
} State;

_Alignas(16) char vfsArena[ARENA];
const size_t vfsArenaSize = ARENA;
#define S         (*(State*) vfsArena)
#define root      (S.root)
#define cwd       (S.cwd)
#define table     (S.table)
#define tableSize (S.tableSize)
#define nodeCount (S.nodeCount)
#define gone      (S.gone)
#define goneCount (S.goneCount)
#define goneSize  (S.goneSize)

static void* need(void* p)
{
	if (!p) {
		fputs("weidu: out of memory\n", stderr);
		exit(3);
	}
	return p;
}

/* Memory for the index: pieces of a few sizes, reused by size. Freeing takes the size again. */
static void** freeList(size_t* size)
{
	if (*size <= SMALL) {
		*size = *size ? (*size + 15) & ~(size_t) 15 : 16;
		return &S.freeSmall[*size / 16];
	}
	int power = 10;
	while (((size_t) 1 << power) < *size) power++;
	*size = (size_t) 1 << power;
	return &S.freeLarge[power];
}

static void* take(size_t size)
{
	void** list = freeList(&size);
	void* p = *list;
	if (p) {
		*list = *(void**) p;
	} else {
		if (!S.used) S.used = (sizeof(State) + 15) & ~(size_t) 15;
		if (size > ARENA - S.used) {
			fputs("weidu: the index of files is full\n", stderr);
			exit(3);
		}
		p = vfsArena + S.used;
		S.used += size;
	}
	return memset(p, 0, size);
}

static void give(void* p, size_t size)
{
	if (!p) return;
	void** list = freeList(&size);
	*(void**) p = *list;
	*list = p;
}

static char* takeText(const char* text, size_t len)
{
	char* s = take(len + 1);
	memcpy(s, text, len);
	return s;
}

static void giveText(char* s)
{
	if (s) give(s, strlen(s) + 1);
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
	Node** t = take(size * sizeof(Node*));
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
	give(table, tableSize * sizeof(Node*));
	table = t;
	tableSize = size;
}

static void link_(Node* parent, Node* n, const char* name, size_t len)
{
	if (nodeCount * 2 >= tableSize) grow();
	n->name = takeText(name, len);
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
	giveText(n->name);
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
	Node* n = take(sizeof(Node));
	n->isDir = isDir;
	link_(dir, n, name, len);
	return n;
}

static char* join(const char* a, const char* b)
{
	size_t la = strlen(a), lb = strlen(b);
	char* s = take(la + lb + 2);
	memcpy(s, a, la);
	s[la] = '/';
	memcpy(s + la + 1, b, lb);
	return s;
}

static Blob* layerBlob(char* path, uint64_t offset, uint64_t size)
{
	Blob* b = take(sizeof(Blob));
	b->path = path;
	b->offset = offset;
	b->size = size;
	b->refs = 1;
	return b;
}

static void release(Blob* b)
{
	if (!b || --b->refs) return;
	if (b->scratch) unlink(b->path);
	giveText(b->path);
	give(b, sizeof(Blob));
}

static void addSource(Node* n, char* path)
{
	if (!n->source) n->source = take(MAX_LAYERS * sizeof(char*));
	for (int l = 0; l < MAX_LAYERS; l++) {
		if (n->source[l]) continue;
		n->source[l] = path;
		return;
	}
	fputs("weidu: too many layers\n", stderr);
	exit(3);
}

static void list(Node* dir)
{
	if (dir->listed) return;
	dir->listed = 1;
	if (!tableSize) grow();
	for (int l = 0; dir->source && l < MAX_LAYERS && dir->source[l]; l++) {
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
			if (isDir)
				addSource(n, join(dir->source[l], e->d_name));
			else
				n->blob = layerBlob(join(dir->source[l], e->d_name), 0, VFS_ALL);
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
		size_t size = goneSize ? goneSize * 2 : 64;
		char** grown = take(size * sizeof(char*));
		if (gone) memcpy(grown, gone, goneCount * sizeof(char*));
		give(gone, goneSize * sizeof(char*));
		gone = grown;
		goneSize = size;
	}
	gone[goneCount++] = takeText(path, strlen(path));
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
	struct stat st;
	if (from && !stat(from, &st)) addSource(n, takeText(from, strlen(from)));
	return 0;
}

void vfs_start(const char* temporary, const char* keep, const char* at)
{
	S.temporary = temporary;
	S.keep = keep;
	root.isDir = 1;
	cwd = &root;
	if (vfs_chdir(at)) {
		fprintf(stderr, "weidu: no folder %s\n", at);
		exit(3);
	}
}

/* Is the file one of the game's (not WeiDU's own: backups, extracted files)? */
static int isGameFile(const Node* n)
{
	const Node *top = n, *second = NULL;
	while (top->parent && top->parent->parent) {
		second = top;
		top = top->parent;
	}
	return second && !strcmp(top->name, "game") && strcmp(second->name, "weidu_external");
}

/* A new scratch file with what in still holds (none: empty). */
static Blob* scratchBlob(const Node* n, const Blob* from)
{
	char to[256];
	snprintf(to, sizeof(to), "%s/w%u", isGameFile(n) ? S.keep : S.temporary, (unsigned) ++S.scratchCount);
	int out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (out < 0) return NULL;
	if (from) {
		static char buf[1 << 16];
		int in = open(from->path, O_RDONLY);
		uint64_t left = from->size;
		int bad = in < 0 || (from->offset && lseek(in, (off_t) from->offset, SEEK_SET) < 0);
		while (!bad && left) {
			ssize_t got = read(in, buf, left < sizeof(buf) ? (size_t) left : sizeof(buf));
			if (!got) break;
			bad = got < 0 || write(out, buf, (size_t) got) != got;
			left -= got > 0 ? (uint64_t) got : 0;
		}
		if (in >= 0) close(in);
		if (bad || (left && from->size != VFS_ALL)) {
			close(out);
			unlink(to);
			errno = EIO;
			return NULL;
		}
	}
	close(out);
	Blob* b = layerBlob(takeText(to, strlen(to)), 0, VFS_ALL);
	b->scratch = S.scratchCount;
	return b;
}

/* Makes the file writable: a scratch file of its own, with its content if keep. */
static int own(Node* n, int keep)
{
	if (n->blob && n->blob->scratch && n->blob->refs == 1) return 0;
	Blob* b = scratchBlob(n, keep ? n->blob : NULL);
	if (!b) return -1;
	release(n->blob);
	n->blob = b;
	n->made = 1;
	return 0;
}

static int openBlob(const Blob* b, int flags)
{
	int fd = open(b->path, flags);
	if (fd < 0) return fd;
	if (fd >= MAX_FDS) {
		close(fd);
		errno = EMFILE;
		return -1;
	}
	Fd* f = &S.fds[fd];
	f->open = 1;
	f->part = b->size != VFS_ALL;
	f->offset = b->offset;
	f->size = b->size;
	f->at = 0;
	return fd;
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
		if (own(n, 0)) return -1;
	} else if ((flags & O_CREAT) && (flags & O_EXCL)) {
		errno = EEXIST;
		return -1;
	} else if (n->isDir) {
		errno = writes ? EISDIR : EACCES;
		return -1;
	} else if ((writes || (flags & O_TRUNC)) && own(n, !(flags & O_TRUNC))) {
		return -1;
	}
	return openBlob(n->blob, n->blob->scratch ? flags & ~(O_CREAT | O_EXCL) : O_RDONLY);
}

FILE* vfs_fopen(const char* path, const char* mode)
{
	if (strcmp(mode, "rb")) {
		errno = EINVAL;
		return NULL;
	}
	Node* n = walk(path, NULL, NULL, NULL);
	if (!n) return NULL;
	/* stdio reads past the end of a part: give it a file of its own */
	if (!n->isDir && n->blob->size != VFS_ALL && own(n, 1)) return NULL;
	int fd = vfs_open(path, O_RDONLY);
	return fd < 0 ? NULL : fdopen(fd, "rb");
}

static Fd* partOf(int fd)
{
	return fd >= 0 && fd < MAX_FDS && S.fds[fd].part ? &S.fds[fd] : NULL;
}

ssize_t vfs_read(int fd, void* buf, size_t size)
{
	Fd* f = partOf(fd);
	if (!f) return read(fd, buf, size);
	if (f->at >= f->size) return 0;
	if (size > f->size - f->at) size = (size_t) (f->size - f->at);
	ssize_t got = pread(fd, buf, size, (off_t) (f->offset + f->at));
	if (got > 0) f->at += (uint64_t) got;
	return got;
}

/* what WeiDU prints goes through here: an installer may keep it back */
__attribute__((weak)) ssize_t installerOutput(int fd, const void* buf, size_t size)
{
	return write(fd, buf, size);
}

ssize_t vfs_write(int fd, const void* buf, size_t size)
{
	return fd == 1 || fd == 2 ? installerOutput(fd, buf, size) : write(fd, buf, size);
}

off_t vfs_lseek(int fd, off_t offset, int whence)
{
	Fd* f = partOf(fd);
	if (!f) return lseek(fd, offset, whence);
	int64_t from = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t) f->at :
								     (int64_t) f->size;
	if (offset < -from || offset > INT64_MAX - from) {
		errno = EINVAL;
		return -1;
	}
	f->at = (uint64_t) (from + offset);
	return (off_t) f->at;
}

int vfs_fstat(int fd, struct stat* st)
{
	int r = fstat(fd, st);
	Fd* f = partOf(fd);
	if (!r && f) st->st_size = (off_t) f->size;
	return r;
}

int vfs_close(int fd)
{
	if (fd >= 0 && fd < MAX_FDS) memset(&S.fds[fd], 0, sizeof(Fd));
	return close(fd);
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
	int r = stat(n->blob->path, st);
	if (n->blob->size != VFS_ALL) st->st_size = (off_t) n->blob->size;
	st->st_mode = S_IFREG | 0777; /* wasi has no permissions, and stat gives none */
	return r;
}

int vfs_access(const char* path, int mode)
{
	(void) mode;
	return walk(path, NULL, NULL, NULL) ? 0 : -1;
}

static void drop(Node* n)
{
	if (!n->isDir && !n->made) remember(n);
	unlink_(n);
	release(n->blob);
	if (n->source) {
		for (int l = 0; l < MAX_LAYERS; l++) giveText(n->source[l]);
		give(n->source, MAX_LAYERS * sizeof(char*));
	}
	give(n, sizeof(Node));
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

/* The file at path, made if there is none, now holds b (whose reference it takes). */
static int place(const char* path, Blob* b)
{
	Node* dir;
	const char* last;
	size_t len;
	Node* n = walk(path, &dir, &last, &len);
	if ((!n && (errno != ENOENT || !dir)) || (n && n->isDir)) {
		if (n) errno = EISDIR;
		release(b);
		return -1;
	}
	if (!n) n = add(dir, last, len, 0);
	Blob* old = n->blob;
	n->blob = b;
	n->made = 1;
	release(old);
	return 0;
}

int vfs_rename(const char* from, const char* to)
{
	Node* n = walk(from, NULL, NULL, NULL);
	if (!n) return -1;
	if (n->isDir) { /* WeiDU renames files only */
		errno = ENOSYS;
		return -1;
	}
	if (walk(to, NULL, NULL, NULL) == n) return 0;
	n->blob->refs++;
	if (place(to, n->blob)) return -1;
	drop(n);
	return 0;
}

int vfs_clone(const char* from, const char* to)
{
	Node* n = walk(from, NULL, NULL, NULL);
	if (!n) return -1;
	if (n->isDir) {
		errno = EISDIR;
		return -1;
	}
	n->blob->refs++;
	return place(to, n->blob);
}

int vfs_part(const char* from, uint64_t offset, uint64_t size, const char* path)
{
	Node* n = walk(from, NULL, NULL, NULL);
	struct stat st;
	if (!n || vfs_stat(from, &st)) return -1;
	if (n->isDir || n->blob->scratch || offset > (uint64_t) st.st_size || size > (uint64_t) st.st_size - offset) {
		errno = EINVAL;
		return -1;
	}
	const char* source = n->blob->path;
	return place(path, layerBlob(takeText(source, strlen(source)), n->blob->offset + offset, size));
}

int vfs_take(const char* path, const char* out)
{
	Node* n = walk(path, NULL, NULL, NULL);
	if (!n) return -1;
	if (n->isDir) {
		errno = EISDIR;
		return -1;
	}
	Blob* b = n->blob;
	if (b->scratch && b->refs == 1 && !rename(b->path, out)) {
		b->scratch = 0; /* the file is out's now */
		drop(n);
		return 0;
	}
	struct stat st;
	int in = openBlob(b, O_RDONLY);
	if (in < 0) return -1;
	int fd = vfs_fstat(in, &st) ? -1 : open(out, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	/* its size at once: the sandbox holds it in memory and would make room again and again */
	int bad = fd < 0 || ftruncate(fd, st.st_size);
	static char buf[1 << 20];
	ssize_t got = 0;
	while (!bad && (got = vfs_read(in, buf, sizeof(buf))) > 0) bad = write(fd, buf, (size_t) got) != got;
	vfs_close(in);
	if (fd >= 0 && close(fd)) bad = 1;
	if (bad || got < 0) return -1;
	drop(n);
	return 0;
}

static void removeAll(Node* n)
{
	if (n->isDir) {
		list(n);
		while (n->first) removeAll(n->first);
	}
	drop(n);
}

int vfs_remove_tree(const char* path)
{
	Node* n = walk(path, NULL, NULL, NULL);
	if (!n) return errno == ENOENT ? 0 : -1;
	for (Node* c = cwd; c; c = c->parent) {
		if (c != n) continue;
		errno = EBUSY;
		return -1;
	}
	removeAll(n);
	return 0;
}

typedef struct {
	Node* folder;
	uint8_t open[MAX_FDS];
} Outer;

void* vfs_enter(void)
{
	Outer* o = take(sizeof(Outer));
	o->folder = cwd;
	for (int i = 0; i < MAX_FDS; i++) o->open[i] = S.fds[i].open;
	return o;
}

void vfs_leave(void* state)
{
	Outer* o = state;
	for (int i = 0; i < MAX_FDS; i++) {
		if (S.fds[i].open && !o->open[i]) vfs_close(i);
	}
	cwd = o->folder;
	give(o, sizeof(Outer));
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
		} else if (n->made) {
			if (n->blob->size != VFS_ALL && own(n, 1)) return -1;
			pathOf(n, path, sizeof(path));
			r = each(ctx, path, n->blob->path);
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
