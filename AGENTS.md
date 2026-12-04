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

- `src/metrics.c`: zero-allocation integer UTF-16 formatter (`MetricFlags` bitmask, `METRIC_DEFAULT = CPU | GPU | RAM | VRAM` with `Network` and `Battery` hidden at startup; fixed 5-char `0.00K`–`99.9G` network rates sharing one `K`/`M`/`G` unit across download/upload; omits `BAT` when no battery is present), `OpacityStep` (`70%`–`100%`, default `80%` = `204`), and `calc_overlay_pos` (`AlignH` `Left`/`Center`/`Right` × `AlignV` `Top`/`Bottom`).
- `src/config.c`: portable `resource-usage.ini` next to the `.exe` via Win32 `GetPrivateProfileIntW` / `WritePrivateProfileStringW` (`[overlay]` keys `metrics`, `opacity`, `align_h`, `align_v`), loaded once at startup and saved on tray setting changes.
- `src/overlay.c` + `src/surface.c` + `src/text_alpha.c` + `src/tray.c`: click-through layered window (`WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE`) anchored within `rcWork` (default top-right), rendering translucent `12px Consolas` (`FW_NORMAL`, `CLEARTYPE_NATURAL_QUALITY` + Rec.601 luma + gamma lift + 4-neighbor rim & 1px drop shadow) via `UpdateLayeredWindow`, with tray `Metrics` toggles (skipping disabled collectors), `Position` (`Top`/`Bottom` + `Left`/`Center`/`Right`), and `Opacity` (`70%`/`80%`/`90%`/`100%`) presets.
- `src/collect_gpu.c`: one-shot `DXGI` startup adapter discovery (unloads `dxgi.dll`), x64 `D3DKMTQueryStatistics` (`sizeof == 808`, `SEGMENT = 3`, `NODE = 5`, `Aperture` at offset `40`, input union at `800`), and `D3DKMTQueryAdapterInfo(KMTQAITYPE_ADAPTERPERFDATA = 62)` for GPU Temp.
- `src/collect_cpu_temp.c`: checks `TokenElevation` at startup (skips PawnIO and hides CPU temp when non-elevated); when elevated, uses direct `DeviceIoControl` to `\Device\PawnIO` (`PAWNIO_DEVICE_TYPE = 41394`, `IOCTL_PIO_LOAD_BINARY = 0x821`, `IOCTL_PIO_EXECUTE_FN = 0x841`) loading signed `modules/AMDFamily17.bin` (`ioctl_read_smn` `0x00059800` serialized via `Global\Access_PCI`) or `modules/IntelMSR.bin` (`ioctl_read_msr` `0x19C`/`0x1A2`) with periodic reconnect; zero WinRing0 code.
