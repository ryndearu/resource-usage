# resource-usage

Minimal, always-on-top, click-through single-line resource usage overlay pinned top-center on Windows 10/11 (x64, `80%` opacity) and Linux Wayland (`linux/`, `75%` opacity). Written in pure C11 with zero third-party dependencies.

```text
CPU 20% 54° | GPU 45% 70° | RAM 7.3/9.8G | VRAM 1.2/2.0G
```

## Highlights

- **Tiny footprint:** ~13.5 KB standalone zero-CRT `.exe` (`-Os -flto -nostdlib`, imports only `kernel32`, `user32`, `gdi32`, `shell32`; zero `.reloc`), ~1.3 MB private RAM / <1 MB working set, `2000 ms` event-driven `WM_TIMER` loop (`0%` CPU when hidden).
- **Unobtrusive UI:** Fixed `80%` translucent top-center `12px Consolas` Regular monospace (ClearType-to-luma + gamma lift + subtle rim/shadow, readable on light and dark windows), `WS_EX_TRANSPARENT` click-through, hidden from Taskbar and `Alt+Tab`.
- **Minimal System Tray:** Right-click tray icon for `Hide/Show Overlay` (pauses polling timer) and `Exit`. Single-instance mutex prevents duplicates.
- **Metrics:**
  - **CPU % & RAM GB:** `GetSystemTimes` and `GlobalMemoryStatusEx`.
  - **CPU Temp (Safe / Signed):** Direct `DeviceIoControl` to the Microsoft-signed [PawnIO](https://pawnio.eu) kernel driver using official signed modules (`modules/AMDFamily17.bin` `ioctl_read_smn` with `Global\Access_PCI` lock, `modules/IntelMSR.bin` `ioctl_read_msr`). Elevation is checked via `kernelbase.dll` (zero `advapi32.dll`); CPU temp is hidden automatically when non-elevated (`CPU 20%`) and auto-retries periodically when elevated.
  - **GPU %, GPU Temp, VRAM GB:** Direct `gdi32.dll` `D3DKMTEnumAdapters2`, `D3DKMTQueryAdapterInfo` (`KMTQAITYPE_ADAPTERTYPE`, `KMTQAITYPE_ADAPTERPERFDATA`), and `D3DKMTQueryStatistics` (hardware nodes & dedicated segments) — zero `dxgi.dll` or COM usage.

## Build & Test (Windows)

Requires portable [Zig](https://ziglang.org/) (`zig cc` targeting `x86_64-windows-gnu`, no Visual Studio install needed):

```powershell
# Run unit tests (and UBSan build in build-san\)
.\build.ps1 -Test
.\build.ps1 -Sanitize

# Build stripped zero-CRT release binary -> build\resource-usage.exe
.\build.ps1
```

## Usage (Windows)

- **Standard run:** `.\build\resource-usage.exe` (CPU Temp is hidden automatically without elevation).
- **Live CPU Temp (PawnIO):**
  1. Install the signed PawnIO driver once: `winget install --exact --id namazso.PawnIO` (or from [pawnio.eu](https://pawnio.eu)).
  2. Run `.\build\resource-usage.exe` as Administrator (or via Task Scheduler with highest privileges — PawnIO restricts `\Device\PawnIO` to `SYSTEM` and `Administrators` for security).
  3. Signed modules (`AMDFamily17.bin` / `IntelMSR.bin` from `namazso/PawnIO.Modules`, copied to `build\modules\` on build) are resolved in order:
     1. `<exe_dir>\modules\` or `<exe_dir>\`
     2. `<exe_dir>\..\modules\`
     3. `C:\Program Files\PawnIO\modules\`

## Linux / Wayland

A standalone pure-C11 Wayland port (`zwlr_layer_shell_v1` for KDE Plasma 6 / KWin, Hyprland, Sway, River, Niri, Wayfire) lives in [`linux/`](linux/README.md) (~22 KB stripped ELF, `0` heap VMAs / ~181 KB PSS, zero third-party deps, zero `stdio` usage, unprivileged `hwmon` CPU temp + NVIDIA/AMD/Intel GPU telemetry):

```sh
./linux/build.sh --test && ./linux/build.sh --sanitize && ./linux/build.sh
./linux/build/resource-usage &
pkill -USR1 -x resource-usage   # toggle hide/show (0% CPU when hidden)
pkill -x resource-usage         # quit
```

## Layout

- `src/crt_min.c` — zero-CRT release entry (`mainCRTStartup`) and ERMS `__stosb`/`__movsb` `memset`/`memcpy`
- `src/core.{h,c}` — OS-independent `Metrics` struct, math helpers, UTF-16 formatter, and premultiplied BGRA outlined-text compositor
- `src/collect.{h,c}` — CPU %, RAM, and PawnIO CPU temp telemetry (`Collector`)
- `src/collect_gpu.c` — direct `gdi32.dll` `D3DKMT` GPU utilization, temperature, and VRAM telemetry
- `src/surface.{h,c}` — DPI-scaled `12px Consolas` GDI DIB surface and `UpdateLayeredWindow` presenter (`80%` opacity)
- `src/main.c` — click-through layered window lifecycle, single-instance mutex, `2000 ms` timer, and minimal tray (`Hide/Show Overlay`, `Exit`)
- `modules/` — official signed `AMDFamily17.bin` & `IntelMSR.bin` (`namazso/PawnIO.Modules` v0.2.12, LGPL-2.1)
- `tests/test_core.c` — minimal unit tests for formatting, positioning, math, and pixel compositing
- `linux/` — standalone Linux / Wayland (`zwlr_layer_shell_v1`) port; see [linux/README.md](linux/README.md)
