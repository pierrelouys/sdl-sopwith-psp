/* PSP performance/memory logger: every 3 seconds it writes FPS, ms/frame per cost
 * center, game tics/s and free RAM to sopwith.log (launch folder), stdout and a Memory Stick file.
 * The memory figures come from mallinfo() sampling (no probe thread, no
 * allocation while sampling). On non-PSP builds everything compiles to
 * nothing. See sdl/psp_stats.c. */
#ifndef __PSP_STATS_H__
#define __PSP_STATS_H__

#include <stddef.h>

/* Cost centers. Wall-clock time is charged to exactly one of these at any
 * moment (the "current" one), so per-period sums equal the period length and
 * the ms/frame figures in each log line add up to 1000/fps. PSTAT_OTHER is
 * whatever is not inside any other region. Nested regions (Vid_Update called
 * from swdisp) are handled with Enter/Leave: the inner one takes the time
 * and the outer one gets it back afterwards. */
/* The audio callback thread preempts the main thread at any point. Its time
 * is subtracted from whichever main-thread cost center it interrupted and is
 * reported separately as audio_sync / audio_synth / audio_filter / audio_misc,
 * so the columns still add up to total. */
enum pspstat_phase {
	PSTAT_OTHER,   /* game loop glue, menus, net, anything unclassified */
	PSTAT_MOVE,    /* swmove() */
	PSTAT_DISP,    /* swdisp() excluding Vid_Update */
	PSTAT_COLL,    /* swcollsn() */
	PSTAT_SOUND,   /* swsound() / swsndupdate() */
	PSTAT_INPUT,   /* SDL event pump */
	PSTAT_BLIT,    /* 8-bit -> RGBA conversion */
	PSTAT_UPLOAD,  /* SDL_UpdateTexture */
	PSTAT_DRAW,    /* RenderClear + RenderCopy */
	PSTAT_PRESENT, /* RenderPresent (includes vsync wait) */
	PSTAT_SLEEP,   /* Timer_Sleep / SDL_Delay */
	PSTAT_LOG,     /* writing the stats line itself */
	PSTAT_NUM
};

/* -DSOPWITH_NO_STATS (build.sh release) compiles the performance log out. The
 * CPU clock request stays. */
#if defined(SOPWITH_PSP) && !defined(SOPWITH_NO_STATS)
void PspStats_Init(void);     /* once, at the very start of main() */
void PspStats_Frame(void);    /* once per presented video frame */
void PspStats_Tick(void);     /* once per game tic */
unsigned PspStats_Now(void);       /* microsecond timestamp, any thread */
void PspStats_Message(const char *msg); /* one "[event] ..." log line */
unsigned PspStats_CurPhase(void);  /* main thread's current cost center */
/* Called by the audio thread after each callback: the main-thread cost center
 * that was active when it started (the callback preempts that), and the
 * microseconds spent in swsndupdate / synthesis / filtering / whole callback. */
void PspStats_AudioAdd(unsigned phase, unsigned sync_us, unsigned synth_us,
                       unsigned filter_us, unsigned total_us);
/* Switch the current cost center; returns the previous one for Leave(). */
unsigned PspStats_Enter(enum pspstat_phase phase);
void PspStats_Leave(unsigned prev);
void PspStats_Poll(void);     /* call often; logs every 3 seconds */
unsigned PspStats_FreeBytes(void);                       /* 0 if unknown */
void PspStats_GetFreeText(char *text, size_t text_size); /* "12.3 MB" */
void PspStats_Shutdown(void);
/* Set PLL/CPU/bus clocks (MHz) and log the request, the return code and what the
 * hardware reports afterwards. PspStats_Poll() then logs every later change. */
void PspStats_SetClock(int pll, int cpu, int bus);
#else
#define PspStats_Init()                 ((void)0)
#define PspStats_Frame()                ((void)0)
#define PspStats_Tick()                 ((void)0)
#define PspStats_Now()                  (0U)
#define PspStats_Message(m)             ((void)(m))
#define PspStats_CurPhase()             (0U)
#define PspStats_AudioAdd(p, a, b, c, d) ((void)0)
#define PspStats_Enter(p)               (0U)
#define PspStats_Leave(prev)            ((void)(prev))
#define PspStats_Poll()                 ((void)0)
#define PspStats_FreeBytes()            (0U)
#define PspStats_GetFreeText(t, n)      ((void)0)
#define PspStats_Shutdown()             ((void)0)
#ifdef SOPWITH_PSP
#define PspStats_SetClock(p, c, b)      ((void)scePowerSetClockFrequency((p), (c), (b)))
#else
#define PspStats_SetClock(p, c, b)      ((void)0)
#endif
#endif

#endif
