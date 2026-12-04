# resource-usage

Minimal, always-on-top, click-through single-line resource usage overlay pinned to the top-right of the primary monitor on low-spec Windows 10/11 (x64). Written in pure C11 directly against Win32 with zero third-party dependencies.

```text
 CPU 20% 54° | GPU 45% 70° | RAM 7.3/9.8G | VRAM 1.2/2.0G | ↓10K ↑536B | BAT 59%+ 
```

## Highlights

- **Tiny footprint:** ~76 KB standalone `.exe`, ~2 MB private RAM, `2000 ms` event-driven `WM_TIMER` loop (`0%` CPU when hidden; disabled metrics skip polling).
- **Unobtrusive UI:** Translucent (default `80%`, selectable `70%` / `80%` / `90%` / `100%` via DWM `SourceConstantAlpha`) transparent-background `12px Consolas` Regular monospace (ClearType-to-luma + gamma lift + subtle rim/shadow, readable on light and dark windows), `WS_EX_TRANSPARENT` click-through (never blocks maximized Close buttons), hidden from Taskbar and `Alt+Tab`.
- **System Tray controls:** Left-click tray icon to Hide/Show (pauses timer); right-click for `Hide/Show Overlay`, `Metrics` toggles (`CPU`, `GPU`, `RAM`, `VRAM`, `Network`, `Battery`), `Opacity` (`70%`–`100%` in `+10%` steps), and `Exit`. Single-instance mutex prevents duplicates.
- **Metrics:**
  - **CPU %, RAM GB, Battery %:** `GetSystemTimes`, `GlobalMemoryStatusEx`, `GetSystemPowerStatus` (`BAT` omitted on desktops).
  - **CPU Temp:** Direct `DeviceIoControl` to `\\.\WinRing0_1_2_0` (auto-starts `WinRing0x64.sys` when run elevated; AMD SMN `0x00059800` with `Global\Access_PCI` lock, Intel MSR `0x19C`/`0x1A2`); gracefully renders `--°` if unavailable.
  - **GPU %, GPU Temp, VRAM GB:** One-shot `DXGI` adapter discovery + `D3DKMTQueryStatistics` (hardware nodes & dedicated segments, PDH fallback) + `D3DKMTQueryAdapterInfo` (`KMTQAITYPE_ADAPTERPERFDATA`).
  - **Network ↓/↑:** 64-bit `GetIfTable2` filtered to active physical non-filter NICs (skipped when toggled off).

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

- **Standard run:** `.\build\resource-usage.exe` (CPU Temp displays `--°` without elevation).
- **Live CPU Temp:** Run `.\build\resource-usage.exe` as Administrator once (or via Task Scheduler with highest privileges) to start the `WinRing0_1_2_0` driver; once running, standard runs read it directly too. `WinRing0x64.sys` is resolved in order:
  1. `%WINRING0_DIR%`
  2. Executable directory
  3. `%USERPROFILE%\apps\ryzenadj-win64`

## Layout

- `src/main.c` — `wWinMain`, single-instance mutex, Per-Monitor DPI v2, message loop
- `src/metrics.{h,c}` — `Metrics` struct, math helpers, zero-alloc UTF-16 formatter
- `src/text_alpha.{h,c}` — platform-independent premultiplied BGRA outlined-text compositor
- `src/collect.{h,c}` — collector facade
- `src/collect_sys.c` — CPU %, RAM, battery
- `src/collect_cpu_temp.c` — `WinRing0x64` AMD/Intel temperature reader
- `src/collect_gpu.c` — `DXGI` + `D3DKMT` GPU %, temp, and VRAM
- `src/collect_net.c` — 64-bit network Rx/Tx rates
- `src/surface.{h,c}` — reusable 32-bit BGRA DIB surface and `UpdateLayeredWindow` presenter
- `src/overlay.{h,c}` — click-through layered window, timer loop, metric/opacity command handling
- `src/tray.{h,c}` — `Shell_NotifyIconW` icon, `TaskbarCreated` recovery, Metrics/Opacity context menu
- `tests/test_core.c` — unit tests for formatting, math, and pixel compositing
