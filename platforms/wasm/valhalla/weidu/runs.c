/* SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * WeiDU is a program that runs once and exits, and EET's installer starts it 45 times while it runs itself. Here a new
 * run gets the memory as main found it: the globals (and the little heap behind them) are put back to their first
 * state, and the heap goes on above everything that is in use. After it the globals of whoever started the run come
 * back, and the memory the run used is free again. The stack needs nothing: a run only goes deeper into it.
 *
 *   0 .. stack .. globals, first heap page .. | their first state | outer run's heap | its globals | inner run's heap
 *
 * The index of files (vfs.c) and runsKept() are left as they are. */
#define VFS_IMPLEMENTATION
#include "runs.h"

#include "vfs.h"

#include <setjmp.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { PAGE = 1 << 16,
       MAX_DEPTH = 2 };

extern char __global_base;
extern void caml_startup(char** args);

typedef struct {
	char* top; /* the end of the memory in use: sbrk's */
	char* end; /* the end of the globals and the heap page behind them */
	char* first; /* their first state */
	int depth;
	int status[MAX_DEPTH + 1];
	jmp_buf back[MAX_DEPTH + 1];
	_Alignas(16) char kept[RUNS_KEPT];
} Runs;

static Runs R;

/* libc's malloc gets its memory here. wasi-libc's own sbrk only ever grows the module's memory. */
void* sbrk(intptr_t size)
{
	size_t now = __builtin_wasm_memory_size(0);
	if (!R.top) R.top = (char*) (now * PAGE);
	if (!size) return R.top;
	if (size < 0) return (void*) -1;
	uintptr_t top = (uintptr_t) R.top, end = top + (uintptr_t) size;
	if (end < top) return (void*) -1;
	uintptr_t have = now * (uintptr_t) PAGE;
	if (end > have && __builtin_wasm_memory_grow(0, (end - have + PAGE - 1) / PAGE) == (size_t) -1) return (void*) -1;
	if (top < have) memset(R.top, 0, (end < have ? end : have) - top); /* an earlier run's */
	R.top = (char*) end;
	return (void*) top;
}

/* The globals to (or from) copy, but for the two blocks that stay. */
static void copyGlobals(char* copy, int restore)
{
	char* at = &__global_base;
	const char* blocks[3][2] = { { vfsArena, vfsArena + vfsArenaSize }, { (char*) &R, (char*) (&R + 1) }, { R.end, R.end } };
	if (blocks[0][0] > blocks[1][0]) {
		for (int i = 0; i < 2; i++) {
			const char* swapped = blocks[0][i];
			blocks[0][i] = blocks[1][i];
			blocks[1][i] = swapped;
		}
	}
	for (int i = 0; i < 3; i++) {
		size_t size = (size_t) (blocks[i][0] - at);
		if (restore)
			memcpy(at, copy, size);
		else
			memcpy(copy, at, size);
		copy += size;
		at = (char*) blocks[i][1];
	}
}

static char* globalsCopy(void)
{
	size_t size = (size_t) (R.end - &__global_base) - vfsArenaSize - sizeof(R);
	char* copy = sbrk((intptr_t) ((size + PAGE - 1) & ~(size_t) (PAGE - 1)));
	if (copy == (char*) -1) {
		fputs("error: out of memory\n", stderr);
		exit(3);
	}
	copyGlobals(copy, 0);
	return copy;
}

void runsStart(void)
{
	R.end = sbrk(0);
	if ((uintptr_t) R.end != __builtin_wasm_memory_size(0) * (uintptr_t) PAGE) {
		fputs("error: memory was allocated before the start\n", stderr);
		exit(3);
	}
	R.first = globalsCopy();
}

void* runsKept(void)
{
	return R.kept;
}

int runWeidu(char** args, const char* folder)
{
	if (R.depth == MAX_DEPTH) {
		fputs("error: WeiDU within WeiDU within WeiDU\n", stderr);
		exit(3);
	}
	fflush(NULL);
	void* files = vfs_enter();
	if (folder && vfs_chdir(folder)) {
		fprintf(stderr, "error: no folder %s\n", folder);
		exit(3);
	}
	/* the arguments: they may lie in the globals or in the heap, which stays; copied to the stack */
	enum { MAX_ARGS = 64,
	       MAX_TEXT = 8192 };
	char* list[MAX_ARGS + 1];
	char text[MAX_TEXT];
	size_t used = 0;
	int n = 0;
	for (; args[n]; n++) {
		size_t len = strlen(args[n]) + 1;
		if (n == MAX_ARGS || len > MAX_TEXT - used) {
			fputs("error: too many arguments for WeiDU\n", stderr);
			exit(3);
		}
		list[n] = memcpy(text + used, args[n], len);
		used += len;
	}
	list[n] = NULL;
	char* top = R.top;
	char* own = globalsCopy();
	int depth = ++R.depth;
	copyGlobals(R.first, 1);
	if (!setjmp(R.back[depth])) {
		caml_startup(list);
		R.status[depth] = 0;
	}
	fflush(NULL); /* the run's own streams */
	copyGlobals(own, 1);
	R.top = top;
	R.depth = depth - 1;
	vfs_leave(files);
	return R.status[depth];
}

void installerExit(int status)
{
	if (!R.depth) return; /* not under runWeidu: exit goes on */
	R.status[R.depth] = status;
	longjmp(R.back[R.depth], 1);
}
