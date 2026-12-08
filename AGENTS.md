# AGENTS.md

## Commands

- Build release: `.\build.ps1` (outputs zero-CRT `build\resource-usage.exe` via `zig cc -target x86_64-windows-gnu -Os -flto -fomit-frame-pointer -nostdlib`)
- Run unit tests: `.\build.ps1 -Test`
- Run UBSan tests (separate `build-san/`): `.\build.ps1 -Sanitize`

## Engineering Rules

- Pure C11 targeting Windows 10/11 x64 (`-DUNICODE -D_UNICODE -std=c11 -Wall -Wextra -Wpedantic`), zero third-party dependencies, no `-Wno-*` flags or warning pragmas.
- One component/module per file (<400 lines); keep headers self-contained with minimal includes.
- Isolate OS-independent logic (`src/metrics.{h,c}`, `src/text_alpha.{h,c}`) from Win32 APIs so pure-C unit tests run cleanly under `-Sanitize` (UBSan in `build-san/`).
- No mutable globals or static constructors (collector state and dynamic function pointers live inside owner structs).
- Use exhaustive enum `switch` without `default:` (handle invalid values after the `switch`).
- Check allocation, syscall, and Win32 library return values; use bounded string/memory ops only (`memcpy`, never `sprintf`/`strcpy`); guard integer/size arithmetic against overflow.
- Keep steady-state `2000 ms` coalesced `WM_TIMER` ticks allocation-free on the single UI thread.
- Parametrize table-driven unit tests in `tests/test_core.c`; run `.\build.ps1 -Test`, `.\build.ps1 -Sanitize`, and `.\build.ps1` after changes.

## Architecture Notes

- `src/crt_min.c`: release-only `-nostdlib` entry (`mainCRTStartup`) and `-fno-builtin` `memset`/`memcpy` (ERMS `__stosb`/`__movsb`); imports only `kernel32`, `user32`, `gdi32`, `shell32` and avoids static pointer tables so PE emits zero `.reloc` section.
- `src/metrics.c`: zero-allocation integer UTF-16 formatter (`CPU | GPU | RAM | VRAM | Net | BAT`), power-of-2 shift network rate scaling (fixed 5-char `D.DDu`/`DD.Du` synced down/up units), `opacity_step_to_alpha`, and `calc_overlay_pos`.
- `src/config.c`: shared `exe_dir_join` path helper and portable `resource-usage.ini` next to the `.exe` via `GetPrivateProfileIntW` and single-write `WritePrivateProfileSectionW`.
- `src/overlay.c` + `src/surface.c` + `src/text_alpha.c` + `src/tray.c`: click-through layered window (`WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE`) with 6-position alignment within cached `rcWork`, `70%`–`100%` opacity (`surface_reposition` skips GDI redraw and DWM upload when pixels are unchanged), translucent `12px Consolas` (`FW_NORMAL`, `CLEARTYPE_NATURAL_QUALITY` + 3-row streaming Rec.601 luma + zero-skip + gamma lift + 4-neighbor rim & 1px drop shadow) with space-bounded monospace dirty-span redraw via `ExtTextOutW` + `UpdateLayeredWindowIndirect` (`prcDirty`), coalesced `2000 ms` timer (`250 ms` tolerance), EcoQoS + startup working-set trim, and table-driven tray menu (`Hide/Show`, `Metrics`, `Position`, `Opacity`, `Exit`).
- `src/collect.c`: lazy-initializing collector facade plus CPU %, RAM, and Battery sampling.
- `src/collect_gpu.c`: direct `gdi32.lib` `D3DKMTEnumAdapters2` hardware GPU discovery (`KMTQAITYPE_ADAPTERTYPE = 15`), x64 `D3DKMTQueryStatistics` (`sizeof == 808`, `SEGMENT = 3`, `NODE = 5`, `Aperture` at offset `40`, input union at `800`, hoisted max-delta percentage), and `D3DKMTQueryAdapterInfo(KMTQAITYPE_ADAPTERPERFDATA = 62)` for GPU Temp — zero `dxgi.dll` or COM usage.
- `src/collect_net.c`: lazy-loaded `iphlpapi.dll` (unloaded via `FreeLibrary` when `METRIC_NET` is disabled) using cached physical hardware `NET_LUID`s polled allocation-free via `GetIfEntry2` on steady-state ticks with periodic `GetIfTable2` rescan (`NET_RESCAN_TICKS = 15`) for hot-plug.
- `src/collect_cpu_temp.c`: lazy-initialized when `METRIC_CPU` is active; checks `TokenElevation` via `kernelbase.dll` (avoids `-ladvapi32`, hides CPU temp when non-elevated); when elevated, opens `\Device\PawnIO` before probing module paths and uses `DeviceIoControl` (`PAWNIO_DEVICE_TYPE = 41394`, `IOCTL_PIO_LOAD_BINARY = 0x821`, `IOCTL_PIO_EXECUTE_FN = 0x841`) loading signed `modules/AMDFamily17.bin` (`ioctl_read_smn` `0x00059800` serialized via `Global\Access_PCI`) or `modules/IntelMSR.bin` (`ioctl_read_msr` `0x19C`/`0x1A2`) with periodic reconnect; zero WinRing0 code.
