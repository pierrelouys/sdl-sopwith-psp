# SDL Sopwith PSPLink workflow

This directory contains the PSPLink/USB-host workflow adapted from the supplied
PSPLink project. It keeps the Windows PowerShell USB/IP helper
(`attach-psp-wsl.ps1`) and the Linux/WSL scripts alongside the runner.

## Requirements

- A PSP running the PSPLINK homebrew/module, connected by USB Type-B.
- PSPDEV/PSPSDK with `psp-gcc`, `psp-config`, `psp-prxgen`,
  `psp-fixup-imports`, `usbhostfs_pc`, and `pspsh`.
- On WSL2, `usbipd-win` on Windows. The PowerShell helper performs the
  one-time privileged `usbipd bind` when necessary and attaches the PSP to WSL.
- On Linux/WSL, the runner checks access to the PSP USB device node. It runs
  `usbhostfs_pc` without sudo when the current user can read and write that
  node; otherwise it requests sudo automatically. Install the one-time udev
  rule with `./tools/psplink/install-udev-rule.sh` to avoid sudo on later runs.
- On WSL2, Windows UAC is requested only for the first-time `usbipd bind`
  when Windows reports the PSP as `Not shared`. Normal `usbipd attach --wsl`
  and already-shared devices do not require elevation.

## Run

From the repository root:

```sh
./tools/psplink/run.sh --build-only
./tools/psplink/run.sh
```

The runner configures and builds with CMake into `build-psp/`
(`cmake -S . -B build-psp ... -DPSP=ON`, then
`cmake --build build-psp --parallel "$(nproc)"`), converts the ELF to
`sopwith.prx`, stages the PRX, unstripped ELF and `maps/` tree under
`dist/psplink/`, exposes that directory as `host0:/`, starts the module with
`ldstart host0:/sopwith.prx`, and tails `host0:/sopwith.log`.

Useful overrides:

```sh
PSPDEV=/path/to/pspdev JOBS=4 PSPLINK_PORT=10000 USBHOSTFS_SUDO=auto \
  ./tools/psplink/run.sh
```

The supplied Windows helper remains at
`tools/psplink/attach-psp-wsl.ps1`; it is called automatically by `run.sh` on
WSL2 when the PSP is not already attached inside Linux.
