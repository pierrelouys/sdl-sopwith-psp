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
 * Every 3 seconds PspStats_Poll() (called from the SDL event pump, so it runs in
 * the menus and in the game) emits one line: timestamp, average FPS, then the
 * average ms/frame of every cost center (see enum pspstat_phase; exclusive,
 * they add up to total = 1000/fps), then game tics/s and memory. FPS is the
 * number of Vid_Update() frames presented per second; "tics" is the number of game
 * simulation steps per second (the game targets 10).
 *
 * Each line goes to three places, each opened and written with sceIo so it
 * does not depend on stdio redirection:
 *   - sopwith.log          (in the launch folder; the file tools/psplink/run.sh tails), appended
 *   - stdout               (the PSPLINK console / pspsh)
 *   - a Memory Stick file  "sopwith-stats.log" in the SDL preferences
 *                          directory, else the launch folder
 * A banner line is written from PspStats_Init(), before SDL starts, so a
 * missing banner means this module never ran. Any channel that fails to open
 * is reported (as its sceIo error code) on the others.
 *
 * Memory outside the malloc heap (video, audio buffers, system partition) is
 * not counted.
 */
#include "psp_stats.h"

#if defined(SOPWITH_PSP) && !defined(SOPWITH_NO_STATS)

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <unistd.h>

#include <SDL.h>
#include <pspkernel.h>
#include <psppower.h>

#define MIB (1024U * 1024U)
#define PERIOD_US 3000000U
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
static uint64_t g_phase_us[PSTAT_NUM];
static unsigned int g_cur_phase;
static unsigned int g_mark_us;

static const char *const phase_names[PSTAT_NUM] = {
	"other", "move", "disp", "coll", "sound", "input",
	"blit", "upload", "draw", "present", "sleep", "log"
};

/* Charge the time since the last switch to the current cost center. */
static unsigned int charge(void)
{
	unsigned int now = sceKernelGetSystemTimeLow();

	g_phase_us[g_cur_phase] += now - g_mark_us;
	g_mark_us = now;
	return now;
}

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
		snprintf(g_ms_path, sizeof(g_ms_path), "%s", LOG_NAME);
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

	g_host_fd = sceIoOpen("sopwith.log",
	                      PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
	g_heap_ok = calibrate_heap_end() == 0;
	g_mark_us = sceKernelGetSystemTimeLow();
	atexit(PspStats_Shutdown);

	snprintf(line, sizeof(line),
	         "[stats] init: sopwith.log %s (0x%08x), heap %s "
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

/* ---- audio thread accounting (written by the audio thread only) ---- */
static volatile unsigned int g_au_phase[PSTAT_NUM]; /* us, by interrupted phase */
static volatile unsigned int g_au_sync, g_au_synth, g_au_filter, g_au_total;
static volatile unsigned int g_au_calls;
static unsigned int g_au_phase_prev[PSTAT_NUM];
static unsigned int g_au_sync_prev, g_au_synth_prev, g_au_filter_prev;
static unsigned int g_au_total_prev, g_au_calls_prev;

unsigned PspStats_Now(void)
{
	return sceKernelGetSystemTimeLow();
}

void PspStats_Message(const char *msg)
{
	char line[200];

	snprintf(line, sizeof(line), "[event] t=%us %s\n",
	         (unsigned int)(g_uptime_us / 1000000U), msg);
	emit_line(line);
}

unsigned PspStats_CurPhase(void)
{
	return g_cur_phase;
}

void PspStats_AudioAdd(unsigned phase, unsigned sync_us, unsigned synth_us,
                       unsigned filter_us, unsigned total_us)
{
	if (phase >= PSTAT_NUM)
		phase = PSTAT_OTHER;
	g_au_phase[phase] += total_us;
	g_au_sync += sync_us;
	g_au_synth += synth_us;
	g_au_filter += filter_us;
	g_au_total += total_us;
	g_au_calls++;
}

/* ---- clock monitor: every change of the CPU/bus clock is logged ---- */
static int g_clk_cpu = -1, g_clk_bus = -1;
static unsigned int g_clk_chk;

void PspStats_SetClock(int pll, int cpu, int bus)
{
	char msg[170];
	int was_cpu = scePowerGetCpuClockFrequencyInt();
	int was_bus = scePowerGetBusClockFrequencyInt();
	int ret = scePowerSetClockFrequency(pll, cpu, bus);

	g_clk_cpu = scePowerGetCpuClockFrequencyInt();
	g_clk_bus = scePowerGetBusClockFrequencyInt();
	g_clk_chk = sceKernelGetSystemTimeLow();
	snprintf(msg, sizeof(msg),
	         "clock set: asked pll/cpu/bus=%d/%d/%d MHz (was cpu %d bus %d), "
	         "now cpu %d bus %d MHz, ret=0x%08x",
	         pll, cpu, bus, was_cpu, was_bus, g_clk_cpu, g_clk_bus,
	         (unsigned int)ret);
	PspStats_Message(msg);
}

/* Cheap: reads the clocks at most every 250 ms and says something only when
 * they differ from the last values seen (the game, the system or a power
 * event may have changed them). */
static void clock_check(unsigned int now)
{
	char msg[120];
	int cpu, bus;

	if (now - g_clk_chk < 250000U)
		return;
	g_clk_chk = now;
	cpu = scePowerGetCpuClockFrequencyInt();
	bus = scePowerGetBusClockFrequencyInt();
	if (cpu == g_clk_cpu && bus == g_clk_bus)
		return;
	if (g_clk_cpu < 0)
		snprintf(msg, sizeof(msg), "clock: cpu %d bus %d MHz", cpu, bus);
	else
		snprintf(msg, sizeof(msg),
		         "clock changed: cpu %d -> %d MHz, bus %d -> %d MHz",
		         g_clk_cpu, cpu, g_clk_bus, bus);
	g_clk_cpu = cpu;
	g_clk_bus = bus;
	PspStats_Message(msg);
}

/* ---- per-thread CPU time of every thread in the process ---- */
#define MAX_THR 48
struct thr_prev { SceUID id; unsigned int low; };
struct thr_cur { char name[20]; unsigned int us; int status; int wait; };
static struct thr_prev g_thr_prev[MAX_THR];

static int sample_threads(struct thr_cur *out, int max)
{
	SceUID ids[MAX_THR];
	struct thr_prev next[MAX_THR];
	int count = 0, nn = 0, n = 0, i, j, k;

	memset(next, 0, sizeof(next));
	if (sceKernelGetThreadmanIdList(SCE_KERNEL_TMID_Thread, ids, MAX_THR,
	                                &count) < 0)
		return 0;
	if (count > MAX_THR)
		count = MAX_THR;

	for (i = 0; i < count; i++) {
		SceKernelThreadInfo ti;
		unsigned int low;

		memset(&ti, 0, sizeof(ti));
		ti.size = sizeof(ti);
		if (sceKernelReferThreadStatus(ids[i], &ti) < 0)
			continue;
		low = ti.runClocks.low;
		next[nn].id = ids[i];
		next[nn].low = low;
		nn++;
		for (j = 0; j < MAX_THR; j++) {
			if (g_thr_prev[j].id == ids[i] && n < max) {
				strncpy(out[n].name, ti.name, sizeof(out[n].name) - 1);
				out[n].name[sizeof(out[n].name) - 1] = 0;
				out[n].us = low - g_thr_prev[j].low;
				out[n].status = ti.status;
				out[n].wait = ti.waitType;
				n++;
				break;
			}
		}
	}
	memcpy(g_thr_prev, next, sizeof(g_thr_prev));

	/* sort by cpu time, descending */
	for (i = 1; i < n; i++) {
		struct thr_cur t = out[i];

		for (k = i - 1; k >= 0 && out[k].us < t.us; k--)
			out[k + 1] = out[k];
		out[k + 1] = t;
	}
	return n;
}

unsigned PspStats_Enter(enum pspstat_phase phase)
{
	unsigned int prev = g_cur_phase;

	charge();
	g_cur_phase = phase;
	return prev;
}

void PspStats_Leave(unsigned prev)
{
	charge();
	g_cur_phase = prev;
}

void PspStats_Poll(void)
{
	unsigned int now;
	unsigned int frames, i;
	uint64_t total_us = 0;
	struct ram_status r;
	uint32_t fps10, tics10;
	char line[1400];
	char phases[640];
	char thr[320];
	char mem[200];
	size_t len = 0, tl = 0;
	unsigned int wall[PSTAT_NUM];
	unsigned int au_sync, au_synth, au_filter, au_total, au_calls, au_misc;
	struct thr_cur th[MAX_THR];
	int nth;

	if (!g_ms_tried)
		open_ms_log();

	now = charge();
	clock_check(now);

	if (!g_started) {
		g_started = 1;
		g_last_us = now;
		g_frames = g_tics = 0;
		memset(g_phase_us, 0, sizeof(g_phase_us));
		memcpy(g_au_phase_prev, (const void *)g_au_phase, sizeof(g_au_phase_prev));
		g_au_sync_prev = g_au_sync; g_au_synth_prev = g_au_synth;
		g_au_filter_prev = g_au_filter; g_au_total_prev = g_au_total;
		g_au_calls_prev = g_au_calls;
		(void)sample_threads(th, MAX_THR); /* prime the baseline */
		return;
	}

	if (now - g_last_us < PERIOD_US)
		return;

	for (i = 0; i < PSTAT_NUM; i++)
		total_us += g_phase_us[i];
	if (total_us == 0)
		total_us = 1;

	g_uptime_us += total_us;
	fps10 = (uint32_t)(((uint64_t)g_frames * 10000000ULL) / total_us);
	tics10 = (uint32_t)(((uint64_t)g_tics * 10000000ULL) / total_us);
	frames = g_frames ? g_frames : 1;

	/* Take the audio thread's time out of the main-thread cost center it
	 * interrupted, so every microsecond is counted exactly once. */
	for (i = 0; i < PSTAT_NUM; i++) {
		unsigned int cur = g_au_phase[i];
		unsigned int d = cur - g_au_phase_prev[i];

		g_au_phase_prev[i] = cur;
		wall[i] = g_phase_us[i] > d ? (unsigned int)g_phase_us[i] - d : 0;
	}
	au_sync = g_au_sync - g_au_sync_prev;     g_au_sync_prev = g_au_sync;
	au_synth = g_au_synth - g_au_synth_prev;  g_au_synth_prev = g_au_synth;
	au_filter = g_au_filter - g_au_filter_prev; g_au_filter_prev = g_au_filter;
	au_total = g_au_total - g_au_total_prev;  g_au_total_prev = g_au_total;
	au_calls = g_au_calls - g_au_calls_prev;  g_au_calls_prev = g_au_calls;
	au_misc = au_total > au_sync + au_synth + au_filter
	        ? au_total - au_sync - au_synth - au_filter : 0;

#define MS100(us) ((unsigned int)((uint64_t)(us) / frames / 10U))
	{
		unsigned int tot100 = MS100(total_us);

		len = (size_t)snprintf(phases, sizeof(phases),
		                       "ms/frame: total=%u.%02u",
		                       tot100 / 100U, tot100 % 100U);
	}
	for (i = 0; i < PSTAT_NUM && len < sizeof(phases); i++) {
		unsigned int v = MS100(wall[i]);

		len += (size_t)snprintf(phases + len, sizeof(phases) - len,
		                        " %s=%u.%02u", phase_names[i],
		                        v / 100U, v % 100U);
	}
	if (len < sizeof(phases)) {
		len += (size_t)snprintf(phases + len, sizeof(phases) - len,
		    " audio_sync=%u.%02u audio_synth=%u.%02u audio_filter=%u.%02u"
		    " audio_misc=%u.%02u",
		    MS100(au_sync) / 100U, MS100(au_sync) % 100U,
		    MS100(au_synth) / 100U, MS100(au_synth) % 100U,
		    MS100(au_filter) / 100U, MS100(au_filter) % 100U,
		    MS100(au_misc) / 100U, MS100(au_misc) % 100U);
	}
#undef MS100

	/* CPU share of every thread over the period (percent of wall time). */
	nth = sample_threads(th, MAX_THR);
	tl = (size_t)snprintf(thr, sizeof(thr),
	    "audio_cb: %u calls, %u.%u%% of wall | thread cpu%%:",
	    au_calls,
	    (unsigned int)((uint64_t)au_total * 1000U / total_us) / 10U,
	    (unsigned int)((uint64_t)au_total * 1000U / total_us) % 10U);
	for (i = 0; (int)i < nth && i < 8 && tl < sizeof(thr); i++) {
		unsigned int pm = (unsigned int)((uint64_t)th[i].us * 1000U / total_us);

		if (pm < 5U)
			break;
		tl += (size_t)snprintf(thr + tl, sizeof(thr) - tl, " %s=%u.%u",
		                       th[i].name, pm / 10U, pm % 10U);
	}

	/* If the audio callback did not run, say what its thread is doing (or
	 * that it no longer exists), since that is the "audio went silent" case. */
	if (au_calls == 0 && g_au_calls > 0 && tl < sizeof(thr)) {
		int found = 0;

		for (i = 0; (int)i < nth; i++) {
			if (strncmp(th[i].name, "SDLAudio", 8) == 0) {
				tl += (size_t)snprintf(thr + tl, sizeof(thr) - tl,
				    " AUDIO_THREAD_STALLED(%s status=%d wait=%d)",
				    th[i].name, th[i].status, th[i].wait);
				found = 1;
				break;
			}
		}
		if (!found) {
			snprintf(thr + tl, sizeof(thr) - tl,
			         " AUDIO_THREAD_MISSING(exited)");
		}
	}

	memset(g_phase_us, 0, sizeof(g_phase_us));
	g_frames = g_tics = 0;
	g_last_us = now;

	if (sample_ram(&r) == 0) {
		uint32_t free10 = (uint32_t)(((uint64_t)r.free_bytes * 10U) / MIB);

		snprintf(mem, sizeof(mem),
		         "free=%u.%u MB (%u B) top_block=%u B in_use=%u B arena=%u B",
		         (unsigned int)(free10 / 10U), (unsigned int)(free10 % 10U),
		         (unsigned int)r.free_bytes, (unsigned int)r.top_block,
		         (unsigned int)r.in_use, (unsigned int)r.arena);
	} else {
		snprintf(mem, sizeof(mem), "free=unknown");
	}

	snprintf(line, sizeof(line),
	         "t=%us fps=%u.%u | %s | tics=%u.%u | %s\n    %s\n",
	         (unsigned int)(g_uptime_us / 1000000U),
	         (unsigned int)(fps10 / 10U), (unsigned int)(fps10 % 10U),
	         phases,
	         (unsigned int)(tics10 / 10U), (unsigned int)(tics10 % 10U),
	         mem, thr);

	/* Writing the line is itself a cost center; it lands in the next period. */
	{
		unsigned int prev = PspStats_Enter(PSTAT_LOG);

		emit_line(line);
		PspStats_Leave(prev);
	}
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

#endif /* SOPWITH_PSP && !SOPWITH_NO_STATS */
