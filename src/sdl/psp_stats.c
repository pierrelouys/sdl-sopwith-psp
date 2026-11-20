/*
 * PSP FPS + free-RAM logger (user mode, single thread).
 *
 * The memory measurement is adapted from the NetSurf PSP memory monitor. The
 * heap is one block taken from the user partition at startup and handed to
 * newlib malloc through sbrk(), so free memory is known without allocating:
 *
 *   free      = mallinfo().fordblks      free bytes inside the arena
 *             + (heap_end - sbrk(0))     heap block not yet given to malloc
 *   top_block = mallinfo().keepcost      free chunk at the top of the arena
 *             + (heap_end - sbrk(0))     (a lower bound of the largest block
 *                                         that can still be allocated)
 *
 * heap_end is not exported by the SDK, so PspStats_Init() measures it once,
 * before SDL and the game start: malloc is asked for 256 KB, 64 KB, 16 KB and
 * 4 KB blocks until it refuses, sbrk(0) is read, and everything is freed
 * again (a few milliseconds). After that a sample is just mallinfo() plus
 * sbrk(0).
 *
 * Every second PspStats_Poll() (called from the SDL event pump, so it runs in
 * the menus and in the game) emits one line. FPS is the number of
 * Vid_Update() frames presented per second; "tics" is the number of game
 * simulation steps per second (the game targets 10).
 *
 * Each line goes to three places, each opened and written with sceIo so it
 * does not depend on stdio redirection:
 *   - host0:/sopwith.log   (the file tools/psplink/run.sh tails), appended
 *   - stdout               (the PSPLINK console / pspsh)
 *   - a Memory Stick file  "sopwith-stats.log" in the SDL preferences
 *                          directory, else ms0:/sopwith-stats.log
 * A banner line is written from PspStats_Init(), before SDL starts, so a
 * missing banner means this module never ran. Any channel that fails to open
 * is reported (as its sceIo error code) on the others.
 *
 * Memory outside the malloc heap (video, audio buffers, system partition) is
 * not counted.
 */
#include "psp_stats.h"

#ifdef SOPWITH_PSP

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <unistd.h>

#include <SDL.h>
#include <pspkernel.h>

#define MIB (1024U * 1024U)
#define PERIOD_US 1000000U
#define LOG_NAME "sopwith-stats.log"

struct ram_status {
	uint32_t free_bytes, top_block, in_use, arena;
};

static int g_heap_ok;
static uintptr_t g_heap_end;
static unsigned int g_calibration_us;

static SceUID g_host_fd = -1;
static SceUID g_ms_fd = -1;
static int g_ms_tried;
static char g_ms_path[512];
static int g_started;
static unsigned int g_last_us;
static uint64_t g_uptime_us;
static unsigned int g_frames, g_tics;

/* Find where the heap block ends. Blocks are chained through their own first
 * word so no array has to be allocated while the heap is being filled. */
static int calibrate_heap_end(void)
{
	static const size_t steps[] = {
		256U * 1024U, 64U * 1024U, 16U * 1024U, 4U * 1024U
	};
	void *head = NULL;
	void *brk;
	size_t i;
	unsigned int start = sceKernelGetSystemTimeLow();

	for (i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
		void *block;

		while ((block = malloc(steps[i])) != NULL) {
			*(void **)block = head;
			head = block;
		}
	}
	brk = sbrk(0);
	while (head != NULL) {
		void *next = *(void **)head;

		free(head);
		head = next;
	}
	g_calibration_us = sceKernelGetSystemTimeLow() - start;

	if (brk == (void *)-1)
		return -1;
	g_heap_end = (uintptr_t)brk;
	return 0;
}

static int sample_ram(struct ram_status *r)
{
	struct mallinfo mi;
	void *brk;
	uint32_t room = 0;

	if (!g_heap_ok)
		return -1;

	mi = mallinfo();
	brk = sbrk(0);
	if (brk != (void *)-1 && g_heap_end > (uintptr_t)brk)
		room = (uint32_t)(g_heap_end - (uintptr_t)brk);

	r->free_bytes = (uint32_t)mi.fordblks + room;
	r->top_block = (uint32_t)mi.keepcost + room;
	r->in_use = (uint32_t)mi.uordblks;
	r->arena = (uint32_t)mi.arena;
	return 0;
}

static void emit_line(const char *line)
{
	size_t n = strlen(line);

	fputs(line, stdout);
	fflush(stdout);
	if (g_host_fd >= 0)
		sceIoWrite(g_host_fd, line, n);
	if (g_ms_fd >= 0)
		sceIoWrite(g_ms_fd, line, n);
}

/* Needs SDL for the preferences path, so it is opened from the first poll. */
static void open_ms_log(void)
{
	char *pref;
	char line[600];

	g_ms_tried = 1;
	pref = SDL_GetPrefPath("", "SDL Sopwith");
	if (pref != NULL) {
		snprintf(g_ms_path, sizeof(g_ms_path), "%s%s", pref, LOG_NAME);
		SDL_free(pref);
	} else {
		snprintf(g_ms_path, sizeof(g_ms_path), "ms0:/%s", LOG_NAME);
	}
	g_ms_fd = sceIoOpen(g_ms_path,
	                    PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
	snprintf(line, sizeof(line), "[stats] memory stick log %s: %s (0x%08x)\n",
	         g_ms_path, g_ms_fd >= 0 ? "open" : "FAILED",
	         (unsigned int)g_ms_fd);
	emit_line(line);
}

void PspStats_Init(void)
{
	char line[256];

	g_host_fd = sceIoOpen("host0:/sopwith.log",
	                      PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
	g_heap_ok = calibrate_heap_end() == 0;
	atexit(PspStats_Shutdown);

	snprintf(line, sizeof(line),
	         "[stats] init: host0:/sopwith.log %s (0x%08x), heap %s "
	         "heap_end=0x%08x calibration=%u us\n",
	         g_host_fd >= 0 ? "open" : "FAILED", (unsigned int)g_host_fd,
	         g_heap_ok ? "ok" : "calibration FAILED",
	         (unsigned int)g_heap_end, g_calibration_us);
	emit_line(line);
}

void PspStats_Frame(void)
{
	g_frames++;
}

void PspStats_Tick(void)
{
	g_tics++;
}

void PspStats_Poll(void)
{
	unsigned int now = sceKernelGetSystemTimeLow();
	unsigned int elapsed;
	struct ram_status r;
	uint32_t fps10, tics10;
	char line[256];

	if (!g_ms_tried)
		open_ms_log();

	if (!g_started) {
		g_started = 1;
		g_last_us = now;
		g_frames = g_tics = 0;
		return;
	}

	elapsed = now - g_last_us;
	if (elapsed < PERIOD_US)
		return;

	g_uptime_us += elapsed;
	fps10 = (uint32_t)(((uint64_t)g_frames * 10000000ULL) / elapsed);
	tics10 = (uint32_t)(((uint64_t)g_tics * 10000000ULL) / elapsed);
	g_frames = g_tics = 0;
	g_last_us = now;

	if (sample_ram(&r) == 0) {
		uint32_t free10 = (uint32_t)(((uint64_t)r.free_bytes * 10U) / MIB);

		snprintf(line, sizeof(line),
		         "t=%us fps=%u.%u tics=%u.%u free=%u.%u MB (%u B) "
		         "top_block=%u B in_use=%u B arena=%u B\n",
		         (unsigned int)(g_uptime_us / 1000000U),
		         (unsigned int)(fps10 / 10U), (unsigned int)(fps10 % 10U),
		         (unsigned int)(tics10 / 10U), (unsigned int)(tics10 % 10U),
		         (unsigned int)(free10 / 10U), (unsigned int)(free10 % 10U),
		         (unsigned int)r.free_bytes, (unsigned int)r.top_block,
		         (unsigned int)r.in_use, (unsigned int)r.arena);
	} else {
		snprintf(line, sizeof(line),
		         "t=%us fps=%u.%u tics=%u.%u free=unknown\n",
		         (unsigned int)(g_uptime_us / 1000000U),
		         (unsigned int)(fps10 / 10U), (unsigned int)(fps10 % 10U),
		         (unsigned int)(tics10 / 10U), (unsigned int)(tics10 % 10U));
	}
	emit_line(line);
}

unsigned PspStats_FreeBytes(void)
{
	struct ram_status r;

	return sample_ram(&r) == 0 ? r.free_bytes : 0;
}

void PspStats_GetFreeText(char *text, size_t text_size)
{
	struct ram_status r;

	if (text == NULL || text_size == 0)
		return;
	if (sample_ram(&r) != 0) {
		snprintf(text, text_size, "ERR");
	} else {
		uint32_t tenths = (uint32_t)(((uint64_t)r.free_bytes * 10U) / MIB);

		snprintf(text, text_size, "%u.%u MB",
		         (unsigned int)(tenths / 10U),
		         (unsigned int)(tenths % 10U));
	}
}

void PspStats_Shutdown(void)
{
	if (g_host_fd >= 0) {
		sceIoClose(g_host_fd);
		g_host_fd = -1;
	}
	if (g_ms_fd >= 0) {
		sceIoClose(g_ms_fd);
		g_ms_fd = -1;
	}
}

#endif /* SOPWITH_PSP */
