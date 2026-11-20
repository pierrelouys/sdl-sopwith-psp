
SDL Sopwith is a port of the game "Sopwith", which was originally
by BMB Compuscience Canada. The original author David L. Clark
has kindly released the source code under the GNU GPL.

Features:

* Uses LibSDL, so will run on most modern operating systems, and also
  the web (via emscripten)
* Support for loading custom levels
* TCP/IP multiplayer
* PC speaker emulation
* Multiple palettes that emulate a selection of old monitors
* Medals feature

## PSP port

Build with CMake (`-DPSP=ON`, add `-DBUILD_PRX=ON` for PSPLINK); see
`tools/psplink/README.md` for the PSPLINK workflow.

**CPU clock:** the game never changes the PSP's CPU, RAM or bus clock. It runs
at whatever clock the system or launcher (or a plugin such as a clock
manager) has set. This is deliberate; do not add `scePowerSetClockFrequency()`
calls.

Controls:

* D-pad up/down - pull down / pull up
* Left stick up/down - same as the D-pad; left stick right/left - accelerate /
  decelerate (the stick cannot flip the plane)
* Cross - accelerate, Square - decelerate, Triangle - flip the plane
* L - drop bomb, R - fire
* Select - fly home, Start - pause / resume
* Home - exit (works in the menus and in the game)

Saved controller bindings in an existing config file override these defaults.

Performance log: once a second the game writes a line with frames per second,
game tics per second (the game targets 10), free RAM and the average time spent
in each drawing/game phase. It goes to `host0:/sopwith.log` (the file the
PSPLINK runner tails), to stdout, and to `sopwith-stats.log` on the Memory
Stick. Free RAM is read from `mallinfo()` and the heap size measured once at
startup (`src/sdl/psp_stats.c`).

## More Info

More information about SDL Sopwith is available in some of the files
included here:

* AUTHORS - People responsible for this
* COPYING - License information (GNU GPL)
* FAQ - Frequently asked questions about SDL Sopwith
* NEWS - What's new, ChangeLog

You can find lots more information about the original Sopwith here:

* http://www.sopwith.org/
* https://fragglet.github.io/sdl-sopwith
* https://en.wikipedia.org/wiki/Sopwith_(video_game)

## Feedback

If you like SDL Sopwith, email me and let me know!

Simon Howard <fraggle@gmail.com>

