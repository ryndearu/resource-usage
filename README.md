# resource-usage

A tiny, click-through overlay that shows system usage in one line at the top center of your screen. It is written in pure C11 and runs on Windows 10/11 (x64) and Linux Wayland.

```text
CPU 20% 54° | GPU 45% 70° | RAM 7.3/9.8G | VRAM 1.2/2.0G
```

This page covers Windows. For Linux, see [linux/README.md](linux/README.md).

## Features

- **Small:** a ~13.5 KB `.exe` with no C runtime or third-party libraries, using about 1.3 MB of private RAM.
- **Light:** updates every 2 seconds and stops its timer when hidden.
- **Out of the way:** 80% opacity, ignores mouse clicks, and stays out of the taskbar and `Alt+Tab`.
- **Simple controls:** right-click the tray icon to hide, show, or exit. Only one copy runs at a time.

## Build

Install [Zig](https://ziglang.org/) and make sure `zig` is in your `PATH`. Visual Studio is not needed.

```powershell
.\build.ps1             # release build: build\resource-usage.exe
.\build.ps1 -Test       # unit tests
.\build.ps1 -Sanitize   # unit tests with UBSan
```

## Run

```powershell
.\build\resource-usage.exe
```

### Show CPU temperature

CPU temperature needs administrator rights and the signed [PawnIO](https://pawnio.eu) driver. Without administrator rights, the overlay leaves it out.

1. Install the driver once: `winget install --exact --id namazso.PawnIO`
2. Run `resource-usage.exe` as Administrator, or start it from Task Scheduler with highest privileges.

The build copies the signed PawnIO modules to `build\modules\`. If you move the `.exe`, keep the modules in one of these places (searched in order):

1. `modules\` next to the `.exe`, or the same folder as the `.exe`
2. `..\modules\` relative to the `.exe`
3. `C:\Program Files\PawnIO\modules\`

## Where the numbers come from

| Metric | Source |
|---|---|
| CPU % | `GetSystemTimes` |
| RAM | `GlobalMemoryStatusEx` |
| CPU temperature | PawnIO driver (AMD and Intel) |
| GPU %, temperature, VRAM | `D3DKMT` functions in `gdi32.dll` |

## Project layout

| Path | Purpose |
|---|---|
| `src/main.c` | Window, tray menu, and timer |
| `src/collect.c` | CPU, RAM, and CPU temperature |
| `src/gpu.c` | GPU usage, temperature, and VRAM |
| `src/core.c` | Text formatting, math, and drawing |
| `src/crt_min.c` | Minimal startup code that replaces the C runtime |
| `modules/` | Signed PawnIO modules (`namazso/PawnIO.Modules` v0.2.12, LGPL-2.1) |
| `tests/` | Unit tests |
| `linux/` | Linux Wayland version |
