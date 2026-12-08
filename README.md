# resource-usage

Minimal, always-on-top, click-through single-line resource usage overlay for low-spec Windows 10/11 (x64). Written in pure C11 directly against Win32 with zero third-party or CRT runtime dependencies.

```text
CPU 20% 54° | GPU 45% 70° | RAM 7.3/9.8G | VRAM 1.2/2.0G
```

## Highlights

- **Tiny footprint:** ~20 KB standalone zero-CRT `.exe` (imports only `kernel32`, `user32`, `gdi32`, `shell32`; zero `.reloc`), ~1.4 MB private RAM (~0.2–0.6 MB working set after startup trim), coalesced `2000 ms` `WM_TIMER` loop (`250 ms` tolerance) running in Windows EcoQoS (`BELOW_NORMAL_PRIORITY_CLASS`), `0%` CPU when hidden, and lazy collector initialization for disabled metrics.
- **Unobtrusive UI:** Translucent (default `80%`, selectable `70%` / `80%` / `90%` / `100%` via DWM `SourceConstantAlpha`) transparent-background `12px Consolas` Regular monospace (single-pass 3-row streaming ClearType-to-luma + zero-skip + gamma lift + subtle rim/shadow, readable on light and dark windows), `WS_EX_TRANSPARENT` click-through (never blocks maximized Close buttons), hidden from Taskbar and `Alt+Tab`. Same-length updates redraw and DWM-upload only changed monospace tokens via `UpdateLayeredWindowIndirect` (`prcDirty`); position and opacity updates skip GDI redraws and DWM bitmap re-uploads.
- **System Tray & Portable Config:** Right-click tray icon for `Hide/Show Overlay` (pauses polling), `Metrics` toggles (`CPU`, `GPU`, `RAM`, `VRAM` on by default; `Network` and `Battery` off at startup), `Position` (`Top` / `Bottom` × `Left` / `Center` / `Right`, respecting cached taskbar work area), `Opacity` (`70%`–`100%`), and `Exit`. Settings save in a single `WritePrivateProfileSectionW` write to `resource-usage.ini` next to the `.exe` and restore on startup. Single-instance mutex prevents duplicates.
- **Metrics:**
  - **CPU %, RAM GB, Battery %:** `GetSystemTimes`, `GlobalMemoryStatusEx`, `GetSystemPowerStatus` (`BAT` hidden by default and omitted on desktops).
  - **CPU Temp (Safe / Signed):** Direct `DeviceIoControl` to the Microsoft-signed [PawnIO](https://pawnio.eu) kernel driver using official signed modules (`modules/AMDFamily17.bin` `ioctl_read_smn` with `Global\Access_PCI` lock, `modules/IntelMSR.bin` `ioctl_read_msr`). Elevation is checked via `kernelbase.dll` (zero `advapi32.dll`); CPU temp is hidden automatically when non-elevated (`CPU 20%`) and auto-retries periodically when elevated.
  - **GPU %, GPU Temp, VRAM GB:** Direct `gdi32.dll` `D3DKMTEnumAdapters2`, `D3DKMTQueryAdapterInfo` (`KMTQAITYPE_ADAPTERTYPE`, `KMTQAITYPE_ADAPTERPERFDATA`), and `D3DKMTQueryStatistics` (hardware nodes & dedicated segments) — zero `dxgi.dll` or COM usage.
  - **Network ↓/↑:** Lazy-loaded `iphlpapi.dll` (unloaded when disabled) using cached physical NIC `NET_LUID`s polled allocation-free via `GetIfEntry2` on steady-state ticks, with periodic `GetIfTable2` rescan for hot-plug. Fixed 5-char `0.00K`–`99.9G` width with synced download/upload units prevents layout shifting.

## Build & Test

Requires portable [Zig](https://ziglang.org/) (`zig cc` targeting `x86_64-windows-gnu`, no Visual Studio install needed):

```powershell
# Run unit tests (and UBSan build in build-san\)
.\build.ps1 -Test
.\build.ps1 -Sanitize

# Build stripped zero-CRT release binary -> build\resource-usage.exe
.\build.ps1
```

## Usage

- **Standard run:** `.\build\resource-usage.exe` (CPU Temp is hidden automatically without elevation).
- **Live CPU Temp (PawnIO):**
  1. Install the signed PawnIO driver once: `winget install --exact --id namazso.PawnIO` (or from [pawnio.eu](https://pawnio.eu)).
  2. Run `.\build\resource-usage.exe` as Administrator (or via Task Scheduler with highest privileges — PawnIO restricts `\Device\PawnIO` to `SYSTEM` and `Administrators` for security).
  3. Signed modules (`AMDFamily17.bin` / `IntelMSR.bin` from `namazso/PawnIO.Modules`, copied to `build\modules\` on build) are resolved in order:
     1. `<exe_dir>\modules\` or `<exe_dir>\`
     2. `<exe_dir>\..\modules\`
     3. `C:\Program Files\PawnIO\modules\`

## Layout

- `src/crt_min.c` — zero-CRT release entry (`mainCRTStartup`) and ERMS `__stosb`/`__movsb` `memset`/`memcpy`
- `src/main.c` — `wWinMain`, single-instance mutex, EcoQoS/priority, Per-Monitor DPI v2, working-set trim, message loop
- `src/metrics.{h,c}` — `Metrics` struct, bit-shift rate/math helpers, zero-alloc UTF-16 formatter
- `src/config.{h,c}` — shared `<exe_dir>` path join and portable `resource-usage.ini` load/save (`GetPrivateProfileIntW` / single-write `WritePrivateProfileSectionW`)
- `src/text_alpha.{h,c}` — platform-independent single-pass streaming premultiplied BGRA dirty-rect outlined-text compositor
- `src/collect.{h,c}` — lazy-initializing collector facade plus CPU %, RAM, and battery sampling
- `src/collect_cpu_temp.c` — PawnIO AMD SMN / Intel MSR temperature reader (`kernelbase.dll` elevation check)
- `modules/` — official signed `AMDFamily17.bin` & `IntelMSR.bin` (`namazso/PawnIO.Modules` v0.2.12, LGPL-2.1)
- `src/collect_gpu.c` — direct `D3DKMT` GPU discovery, utilization, temp, and VRAM
- `src/collect_net.c` — lazy-loaded `iphlpapi.dll` cached-NIC 64-bit Rx/Tx rates
- `src/surface.{h,c}` — reusable 32-bit BGRA DIB surface, cached work area, monospace dirty-span redraw, zero-redraw `surface_reposition`, and `UpdateLayeredWindowIndirect` presenter
- `src/overlay.{h,c}` — click-through layered window, coalesced timer loop, metric/position/opacity command handling
- `src/tray.{h,c}` — `Shell_NotifyIconW` icon, `TaskbarCreated` recovery, Metrics/Position/Opacity context menu
- `tests/test_core.c` — unit tests for formatting, positioning, math, and pixel compositing
