/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The file system WeiDU sees in Valhalla's converter sandbox: read-only layers (the parent game, the mod) with a
 * writable layer on top, held as an index in memory. Force-included into OCaml's runtime and unix library, whose file
 * functions it replaces; a descriptor is an ordinary WASI one, but may show only a part of its file (vfs_part). The
 * index lives apart from the C heap, so it stays when WeiDU's memory is put back between runs (runs.c). See vfs.c. */
#ifndef WEIDU_VFS_H
#define WEIDU_VFS_H

#include <dirent.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

typedef struct VfsDir VfsDir;

/* The sandbox's folder from (none, or NULL: an empty one) seen at at; earlier ones hide later ones. */
int vfs_mount(const char* from, const char* at);
/* temporary: where written files live; keep: where those of /game outside weidu_external live (they can then be moved
 * into the rune: the sandbox renames only within a mount) */
void vfs_start(const char* temporary, const char* keep, const char* cwd);
int vfs_open(const char* path, int flags, ...);
FILE* vfs_fopen(const char* path, const char* mode);
ssize_t vfs_read(int fd, void* buf, size_t size);
ssize_t vfs_write(int fd, const void* buf, size_t size);
off_t vfs_lseek(int fd, off_t offset, int whence);
int vfs_fstat(int fd, struct stat* st);
int vfs_close(int fd);
int vfs_stat(const char* path, struct stat* st);
int vfs_access(const char* path, int mode);
int vfs_unlink(const char* path);
int vfs_rmdir(const char* path);
int vfs_mkdir(const char* path, ...);
int vfs_rename(const char* from, const char* to);
int vfs_chdir(const char* path);
char* vfs_getcwd(char* buf, size_t size);
VfsDir* vfs_opendir(const char* path);
struct dirent* vfs_readdir(VfsDir* dir);
void vfs_rewinddir(VfsDir* dir);
int vfs_closedir(VfsDir* dir);
/* WeiDU's fcase: the path as spelled on disk, "./" first when relative; 0 when a folder on the way is missing */
int vfs_case_path(const char* path, char* out);

/* to becomes a file with from's content, without copying it */
#define VFS_ALL UINT64_MAX
int vfs_clone(const char* from, const char* to);
/* a new file at path that shows size bytes at offset of the file from (a layer's, never written) */
int vfs_part(const char* from, uint64_t offset, uint64_t size, const char* path);
/* Moves (or copies) the file into the sandbox's file out (not in the index); its folder must exist. */
int vfs_take(const char* path, const char* out);
/* A file or a folder with all in it; not an error when there is none. */
int vfs_remove_tree(const char* path);
/* What a program starts with and gives back: the current folder and the open files. */
void* vfs_enter(void);
void vfs_leave(void* state);

/* Calls each for every file below at that was written, and for every file of a layer that is gone (source NULL). */
typedef int (*VfsEach)(void* ctx, const char* path, const char* source);
int vfs_changes(const char* at, VfsEach each, void* ctx);

/* The index's own memory, left alone by runs.c. */
extern char vfsArena[];
extern const size_t vfsArenaSize;

#ifndef VFS_IMPLEMENTATION
	#define open            vfs_open
	#define read(fd, b, n)  vfs_read(fd, b, n)
	#define write(fd, b, n) vfs_write(fd, b, n)
	#undef lseek /* a macro of wasi-libc that checks whence */
	#define lseek(fd, o, w) vfs_lseek(fd, o, w)
	#define fstat(fd, st)   vfs_fstat(fd, st)
	#define close(fd)       vfs_close(fd)
	#define stat(path, st)  vfs_stat(path, st)
	#define lstat(path, st) vfs_stat(path, st)
	#define access          vfs_access
	#define unlink          vfs_unlink
	#define rmdir           vfs_rmdir
	#define mkdir           vfs_mkdir
	#define rename          vfs_rename
	#define chdir           vfs_chdir
	#define getcwd          vfs_getcwd
	#define DIR             VfsDir
	#define fopen           vfs_fopen
	#define opendir         vfs_opendir
	#define readdir         vfs_readdir
	#define rewinddir       vfs_rewinddir
	#define closedir        vfs_closedir
#endif

#endif
