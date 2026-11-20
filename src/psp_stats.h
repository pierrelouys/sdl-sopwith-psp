/* PSP performance/memory logger: once a second it writes FPS, game tics/s and
 * free RAM to host0:/sopwith.log, stdout and a Memory Stick file.
 * The memory figures come from mallinfo() sampling (no probe thread, no
 * allocation while sampling). On non-PSP builds everything compiles to
 * nothing. See sdl/psp_stats.c. */
#ifndef __PSP_STATS_H__
#define __PSP_STATS_H__

#include <stddef.h>

#ifdef SOPWITH_PSP
void PspStats_Init(void);     /* once, at the very start of main() */
void PspStats_Frame(void);    /* once per presented video frame */
void PspStats_Tick(void);     /* once per game tic */
void PspStats_Poll(void);     /* call often; logs once per second */
unsigned PspStats_FreeBytes(void);                       /* 0 if unknown */
void PspStats_GetFreeText(char *text, size_t text_size); /* "12.3 MB" */
void PspStats_Shutdown(void);
#else
#define PspStats_Init()                 ((void)0)
#define PspStats_Frame()                ((void)0)
#define PspStats_Tick()                 ((void)0)
#define PspStats_Poll()                 ((void)0)
#define PspStats_FreeBytes()            (0U)
#define PspStats_GetFreeText(t, n)      ((void)0)
#define PspStats_Shutdown()             ((void)0)
#endif

#endif
