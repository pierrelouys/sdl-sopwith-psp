//
// Copyright(C) 2001-2005 Simon Howard
//
// You can redistribute and/or modify this program under the terms of the
// GNU General Public License version 2 as published by the Free Software
// Foundation, or any later version. This program is distributed WITHOUT
// ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
// FITNESS FOR A PARTICULAR PURPOSE.
//
// Program entry point.
//
#include <SDL.h>
#include "swmain.h"
#include "psp_stats.h"

#ifdef SOPWITH_PSP
#include <pspkernel.h>
#include <psppower.h>

// Set by the exit callback; polled by the event loop in sdl/video.c, which
// then shuts the game down cleanly. Works in the menus and in the game.
volatile int psp_exit_requested = 0;

// Runs in the callback thread when the HOME button -> "Exit Game" is chosen.
static int PspExitCallback(int arg1, int arg2, void *common)
{
    psp_exit_requested = 1;

    // The main thread normally notices the flag within a frame and exits
    // itself. If it is stuck (e.g. loading), force the exit anyway: the SDK
    // notes the PSP may crash if the callback never calls sceKernelExitGame.
    sceKernelDelayThread(1500 * 1000);
    sceKernelExitGame();
    return 0;
}

static int PspCallbackThread(SceSize args, void *argp)
{
    int cbid = sceKernelCreateCallback("Exit Callback", PspExitCallback, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

static void PspSetupExitCallback(void)
{
    int thid = sceKernelCreateThread("exit_callback_thread", PspCallbackThread,
                                     0x11, 0xFA0, 0, NULL);
    if (thid >= 0) {
        sceKernelStartThread(thid, 0, NULL);
    }
}
#endif

int main(int argc, char *argv[])
{
#ifdef SOPWITH_PSP
    PspSetupExitCallback();
#endif
    // Measure the heap before SDL or the game allocate anything.
    PspStats_Init();
#ifdef SOPWITH_PSP
    // CPU 75 MHz. The PLL cannot go below 190 MHz and the bus is always exactly
    // PLL/2 (Power-Reference: scePowerSetClockFrequency; Power-Overview 10.1),
    // so the valid way to ask for a 75 MHz CPU is 190/75/95. (75/75/37 was
    // accepted with ret=0 but the log read back cpu 74, bus 95.) Set after
    // PspStats_Init() so the change is logged; watch audio_* and user_main
    // in sopwith.log, they scale up as the CPU clock goes down.
    PspStats_SetClock(190, 75, 95);
#endif
    return swmain(argc, argv);
}
