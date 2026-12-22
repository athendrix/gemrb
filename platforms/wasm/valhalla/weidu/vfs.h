/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The file system WeiDU sees in Valhalla's converter sandbox: read-only layers (the parent game, the mod) with a
 * writable layer on top, held as an index in memory. Force-included into OCaml's runtime and unix library, whose path
 * functions it replaces; file descriptors are ordinary WASI ones. See vfs.c. */
#ifndef WEIDU_VFS_H
#define WEIDU_VFS_H

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

typedef struct VfsDir VfsDir;

int vfs_mount(const char* from, const char* at);
void vfs_start(const char* scratch, const char* cwd);
int vfs_open(const char* path, int flags, ...);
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

/* Calls each for every file below at that was written, and for every file of a layer that is gone (source NULL). */
typedef int (*VfsEach)(void* ctx, const char* path, const char* source);
int vfs_changes(const char* at, VfsEach each, void* ctx);

#ifndef VFS_IMPLEMENTATION
	#define open            vfs_open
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
	#define opendir         vfs_opendir
	#define readdir         vfs_readdir
	#define rewinddir       vfs_rewinddir
	#define closedir        vfs_closedir
#endif

#endif
