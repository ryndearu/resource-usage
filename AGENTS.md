# AGENTS.md

## Commands

- Build release: `.\build.ps1` (outputs `build\resource-usage.exe` via `zig cc -target x86_64-windows-gnu`)
- Run unit tests: `.\build.ps1 -Test`
- Run UBSan tests (separate `build-san/`): `.\build.ps1 -Sanitize`

## Engineering Rules

- Pure C11 targeting Windows 10/11 x64 (`-DUNICODE -D_UNICODE -std=c11 -Wall -Wextra -Wpedantic`), zero third-party dependencies, no `-Wno-*` flags or warning pragmas.
- One component/module per file (<400 lines); keep headers self-contained with minimal includes.
- Isolate OS-independent logic (`src/metrics.{h,c}`, `src/text_alpha.{h,c}`) from Win32 APIs so pure-C unit tests run cleanly under `-Sanitize` (UBSan in `build-san/`).
- No mutable globals or static constructors (collector state and dynamic function pointers live inside owner structs).
- Use exhaustive enum `switch` without `default:` (handle invalid values after the `switch`).
- Check allocation, syscall, and Win32 library return values; use bounded string/memory ops only (`swprintf`/`memcpy`, never `sprintf`/`strcpy`); guard integer/size arithmetic against overflow.
- Keep steady-state `2000 ms` `WM_TIMER` ticks allocation-free on the single UI thread; stop the timer when hidden.
- Parametrize table-driven unit tests in `tests/test_core.c`; run `.\build.ps1 -Test`, `.\build.ps1 -Sanitize`, and `.\build.ps1` after changes.

## Architecture Notes

- `src/metrics.c`: zero-allocation integer UTF-16 formatter (`MetricFlags` bitmask for `" CPU ... | GPU ... | RAM ... | VRAM ... | ↓... ↑... | BAT ... "`; omits `BAT` when no battery is present) and `OpacityStep` (`70%`–`100%`, default `80%` = `204`).
- `src/overlay.c` + `src/surface.c` + `src/text_alpha.c` + `src/tray.c`: click-through layered top-right window (`WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE`) rendering translucent `12px Consolas` (`FW_NORMAL`, `CLEARTYPE_NATURAL_QUALITY` + Rec.601 luma + gamma lift + 4-neighbor rim & 1px drop shadow) via `UpdateLayeredWindow`, with tray `Metrics` toggles (skipping disabled collectors) and `Opacity` (`70%`/`80%`/`90%`/`100%`) presets.
- `src/collect_gpu.c`: one-shot `DXGI` startup adapter discovery (unloads `dxgi.dll`), x64 `D3DKMTQueryStatistics` (`sizeof == 808`, `SEGMENT = 3`, `NODE = 5`, `Aperture` at offset `40`, input union at `800`) with single-counter PDH fallback, and `D3DKMTQueryAdapterInfo(KMTQAITYPE_ADAPTERPERFDATA = 62)` for GPU Temp.
- `src/collect_cpu_temp.c`: direct `DeviceIoControl` to `\\.\WinRing0_1_2_0` (auto-starts `WinRing0x64.sys` from `%WINRING0_DIR%`, exe dir, or `%USERPROFILE%\apps\ryzenadj-win64` via SCM when elevated), serializes AMD SMN `0x60`/`0x64` (`0x00059800`) via `Global\Access_PCI`, and supports Intel MSR `0x19C`/`0x1A2`.
