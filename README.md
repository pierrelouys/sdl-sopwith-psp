# sdl-sopwith (PSP)

Sopwith on the PSP, made by porting fragglet's [SDL Sopwith](https://github.com/fragglet/sdl-sopwith) to the PSPSDK. It is a straight port: the game is the same SDL Sopwith, with a PSP video, audio, input and network layer under it.

Sopwith itself is the 1984 biplane shooter by David L. Clark and BMB Compuscience Canada. Clark released the source under the GPL, and Simon Howard built SDL Sopwith from it.

## Why

Sopwith on DOSBox always meant fiddling with the controls. On the PSP the buttons are bound once and it just starts.

## Status

Runs on real hardware (PSP-1000). Ad hoc multiplayer is written but untested.

![Title screen and main menu](doc/img/20261202033352.png)

*The title screen: SDL Sopwith version 2.9.0, the copyright lines for BMB Compuscience, David L. Clark and Simon Howard and Jesse Smith, and the GPL line. The menu below it offers single player (selected), single player versus computer, network game, game options and quit game.*

![In-game screen](doc/img/20261202033443.png)

*In game, in the 480x272 PSP frame: a plane in the middle of an explosion, with debris flying around it, over the white ground line. The score, 250, is at the bottom left, and the radar strip runs along the bottom right.*

## What the port changes

- **Video:** the game's 8-bit frame is scaled in software with nearest-neighbour sampling and drawn 1:1, so no filter blurs it. Three modes: 1x scale, Fit height (default, keeps the aspect ratio) and Fill screen (stretched). The choice is saved in the config.
- **Controls:** PSP buttons are bound by default (list below) and can be rebound in the menu by pressing the PSP button you want. Home exits from the menus and from the game.
- **CPU clock:** the game asks for a 75 MHz CPU (PLL 190, bus 95) at start-up to save battery. The PLL cannot go below 190 MHz, and the bus is always half the PLL. Everything else is unchanged.
- **Audio:** the PC speaker emulation is kept, with a reduced oversampling factor so the audio callback does not eat the CPU.
- **Multiplayer:** TCP/IP is replaced by ad hoc Wi-Fi (`src/sdl/psp_adhoc.c`). One PSP picks "host ad hoc game", the other "join ad hoc game"; there is no address to type. PDP datagrams are unreliable and Sopwith needs an ordered stream, so a small acknowledgement layer on top retransmits whatever the peer has not confirmed.
- **Performance log:** once a second, FPS, game tics per second (the game targets 10), free RAM and the time spent in each phase (draw, game logic, blit, upload, sleep, audio) go to `sopwith.log` in the launch folder, to stdout and to `sopwith-stats.log`. The 75 MHz clock and any later clock change are logged too.

Everything else (the game, the AI, medals, palettes, custom mission loader, the SDL/Windows/Linux/macOS/web code) is upstream SDL Sopwith and is still in the tree. Custom missions load with the `-m` command-line option, which the PSP launcher cannot pass.

## Controls

| PSP | Action |
|---|---|
| D-pad up / down | pull down / pull up |
| Left stick up / down | same as D-pad |
| Left stick right / left | accelerate / decelerate |
| Cross / Square | accelerate / decelerate |
| Triangle | flip the plane |
| L / R | drop bomb / fire |
| Select | fly home |
| Start | pause |
| Home | exit |

Bindings saved in an existing config override these.

## Build

Needs [pspdev](https://github.com/pspdev/pspdev) (PSPSDK with SDL2 and CMake).

```sh
./build.sh            # EBOOT with the performance log -> build-psp/debug/EBOOT.PBP
./build.sh release    # EBOOT without the performance log; packages SDL_SOPWITH_YYYYMMDD/
./build.sh all        # performance log on; packages the folder, links the PRX and runs it through PSPLink
./build.sh clean
```

`release` produces `SDL_SOPWITH_YYYYMMDD/` at the repo root with `EBOOT.PBP`, `README.md`, `LICENSE` and `THIRD_PARTY_NOTICES.md`. The PSPLink PRX is never in it; it is staged in `SDL_SOPWITH_YYYYMMDD_PSPLINK/` at the repo root, together with `maps/`. The release is a plain (non-PRX) EBOOT. The PRX exists only for PSPLink. All commands share `build-psp/`: each source is compiled once and reused, and only the few files that depend on the performance log exist in two variants, so running `release` after `all` (or the other way round) recompiles only those. PSPLink setup, including WSL2 USB passthrough, is in `tools/psplink/README.md`.

The CMake build is the PSP one; the original autotools build for the other platforms is untouched.

## Licence

GNU GPL version 2 or later, same as upstream. See `COPYING.md` for the text and `AUTHORS` for the people. Third-party parts are listed in `tools/release/THIRD_PARTY_NOTICES.md`.
