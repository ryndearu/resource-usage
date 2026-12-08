# AGENTS.md

## Commands

- Build release: `.\build.ps1` (outputs zero-CRT `build\resource-usage.exe` via `zig cc -target x86_64-windows-gnu -Os -flto -fomit-frame-pointer -nostdlib`)
- Run unit tests: `.\build.ps1 -Test`
- Run UBSan tests (separate `build-san/`): `.\build.ps1 -Sanitize`

## Engineering Rules

- Pure C11 targeting Windows 10/11 x64 (`-DUNICODE -D_UNICODE -std=c11 -Wall -Wextra -Wpedantic`), zero third-party dependencies, no `-Wno-*` flags or warning pragmas.
- Keep code clean, human-readable, and auditable; keep every file `<= 400` lines and headers self-contained with minimal includes.
- Isolate OS-independent logic (`src/core.{h,c}`) from Win32 APIs so pure-C unit tests run cleanly under `-Sanitize` (UBSan in `build-san/`).
- No mutable globals or static constructors (collector and UI state live inside owner structs).
- Use exhaustive enum `switch` without `default:` (handle invalid values after the `switch`).
- Check allocation, syscall, and Win32 library return values; use bounded string/memory ops only (`memcpy`, never `sprintf`/`strcpy`); guard integer/size arithmetic against overflow.
- Keep steady-state `2000 ms` `WM_TIMER` ticks allocation-free on the single UI thread; stop the timer when hidden.
- Keep unit tests minimal in `tests/test_core.c`; run `.\build.ps1 -Test`, `.\build.ps1 -Sanitize`, and `.\build.ps1` after changes.

## Architecture Notes

- `src/crt_min.c`: release-only `-nostdlib` entry (`mainCRTStartup`) and `-fno-builtin` `memset`/`memcpy` (ERMS `__stosb`/`__movsb`); imports only `kernel32`, `user32`, `gdi32`, `shell32` and avoids static pointer tables so PE emits zero `.reloc` section.
- `src/core.{h,c}`: OS-independent `Metrics` struct, `CPU | GPU | RAM | VRAM` integer UTF-16 formatter, `calc_top_center_x`, `calc_usage_pct`, `decode_amd_smn_temp`, and 1-row rolling premultiplied BGRA outlined-text compositor (`composite_outlined_text`).
- `src/collect.{h,c}`: Win32 telemetry owner (`Collector`) — CPU % (`GetSystemTimes`), RAM (`GlobalMemoryStatusEx`), and PawnIO CPU Temp (`TokenElevation` via `kernelbase.dll`, `\Device\PawnIO`, `AMDFamily17.bin` SMN `0x00059800` serialized via `Global\Access_PCI`, `IntelMSR.bin` `0x19C`/`0x1A2`, periodic reconnect; zero WinRing0).
- `src/collect_gpu.c`: direct `gdi32.lib` `D3DKMT` GPU discovery/utilization/temp/VRAM (`KMTQAITYPE_ADAPTERTYPE = 15`, `KMTQAITYPE_ADAPTERPERFDATA = 62`, `D3DKMTQueryStatistics` `sizeof == 808`, `SEGMENT = 3`, `NODE = 5`, `Aperture` at offset `40`, input union at `800`).
- `src/main.c`: click-through layered window pinned top-center at permanent `80%` opacity (`12px Consolas` DIB via `UpdateLayeredWindow`, cached `rcWork`/`shown`, startup `SetProcessWorkingSetSize` trim), single-instance mutex (`Local\RU`), Per-Monitor DPI v2, `2000 ms` timer, and minimal tray menu (`Hide/Show Overlay`, `Exit`).
