# resource-usage

Minimal, always-on-top, click-through single-line resource usage overlay pinned to the top-right of the primary monitor on low-spec Windows 10/11 (x64). Written in pure C11 directly against Win32 with zero third-party dependencies.

```text
CPU 20% 54° | GPU 45% 70° | RAM 7.3/9.8G | VRAM 1.2/2.0G
```

## Highlights

- **Tiny footprint:** ~75 KB standalone `.exe`, ~2 MB private RAM, `2000 ms` event-driven `WM_TIMER` loop (`0%` CPU when hidden; disabled metrics skip polling).
- **Unobtrusive UI:** Translucent (default `80%`, selectable `70%` / `80%` / `90%` / `100%` via DWM `SourceConstantAlpha`) transparent-background `12px Consolas` Regular monospace (ClearType-to-luma + gamma lift + subtle rim/shadow, readable on light and dark windows), `WS_EX_TRANSPARENT` click-through (never blocks maximized Close buttons), hidden from Taskbar and `Alt+Tab`.
- **System Tray controls:** Right-click tray icon for `Hide/Show Overlay` (pauses timer), `Metrics` toggles (`CPU`, `GPU`, `RAM`, `VRAM` on by default; `Network` and `Battery` off at startup), `Position` (`Top` / `Bottom` + `Left` / `Center` / `Right`, respecting taskbar work area), `Opacity` (`70%`–`100%` in `+10%` steps), and `Exit`. Changes are saved automatically to a portable `resource-usage.ini` next to the `.exe` and restored on startup. Single-instance mutex prevents duplicates.
- **Metrics:**
  - **CPU %, RAM GB, Battery %:** `GetSystemTimes`, `GlobalMemoryStatusEx`, `GetSystemPowerStatus` (`BAT` hidden by default and omitted on desktops).
  - **CPU Temp (Safe / Signed):** Direct `DeviceIoControl` to the Microsoft-signed [PawnIO](https://pawnio.eu) kernel driver using official signed modules (`modules/AMDFamily17.bin` `ioctl_read_smn` with `Global\Access_PCI` lock, `modules/IntelMSR.bin` `ioctl_read_msr`); hidden automatically when non-elevated (`CPU 20%`), auto-retries periodically when elevated.
  - **GPU %, GPU Temp, VRAM GB:** One-shot `DXGI` adapter discovery + `D3DKMTQueryStatistics` (hardware nodes & dedicated segments) + `D3DKMTQueryAdapterInfo` (`KMTQAITYPE_ADAPTERPERFDATA`).
  - **Network ↓/↑:** 64-bit `GetIfTable2` filtered to active physical non-filter NICs (hidden by default; fixed 5-char `0.00K`–`99.9G` width with download/upload sharing the same unit prevents layout shifting).

## Build & Test

Requires portable [Zig](https://ziglang.org/) (`zig cc` targeting `x86_64-windows-gnu`, no Visual Studio install needed):

```powershell
# Run unit tests (and UBSan build in build-san\)
.\build.ps1 -Test
.\build.ps1 -Sanitize

# Build stripped release binary -> build\resource-usage.exe
.\build.ps1
```

## Usage

- **Standard run:** `.\build\resource-usage.exe` (CPU Temp is hidden automatically without elevation).
- **Live CPU Temp (PawnIO):**
  1. Install the signed PawnIO driver once: `winget install --exact --id namazso.PawnIO` (or from [pawnio.eu](https://pawnio.eu)).
  2. Run `.\build\resource-usage.exe` as Administrator (or via Task Scheduler with highest privileges — PawnIO restricts `\Device\PawnIO` to `SYSTEM` and `Administrators` for security).
  3. Signed modules (`AMDFamily17.bin` / `IntelMSR.bin` from `namazso/PawnIO.Modules`, copied to `build\modules\` on build) are resolved in order:
     1. `%PAWNIO_MODULES_DIR%`
     2. `<exe_dir>\modules\` or `<exe_dir>\`
     3. `<exe_dir>\..\modules\`
     4. `C:\Program Files\PawnIO\modules\`

## Layout

- `src/main.c` — `wWinMain`, single-instance mutex, Per-Monitor DPI v2, message loop
- `src/metrics.{h,c}` — `Metrics` struct, math helpers, zero-alloc UTF-16 formatter
- `src/config.{h,c}` — portable `resource-usage.ini` load/save via Win32 `GetPrivateProfileIntW` / `WritePrivateProfileStringW`
- `src/text_alpha.{h,c}` — platform-independent premultiplied BGRA outlined-text compositor
- `src/collect.{h,c}` — collector facade
- `src/collect_sys.c` — CPU %, RAM, battery
- `src/collect_cpu_temp.c` — PawnIO AMD SMN / Intel MSR temperature reader
- `modules/` — official signed `AMDFamily17.bin` & `IntelMSR.bin` (`namazso/PawnIO.Modules` v0.2.12, LGPL-2.1)
- `src/collect_gpu.c` — `DXGI` + `D3DKMT` GPU %, temp, and VRAM
- `src/collect_net.c` — 64-bit network Rx/Tx rates
- `src/surface.{h,c}` — reusable 32-bit BGRA DIB surface and `UpdateLayeredWindow` presenter
- `src/overlay.{h,c}` — click-through layered window, timer loop, metric/opacity command handling
- `src/tray.{h,c}` — `Shell_NotifyIconW` icon, `TaskbarCreated` recovery, Metrics/Position/Opacity context menu
- `tests/test_core.c` — unit tests for formatting, math, and pixel compositing
