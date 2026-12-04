# AGENTS.md

## Commands

- Build release: `.\build.ps1` (outputs `build\resource-usage.exe` via `zig cc -target x86_64-windows-gnu`)
- Run unit tests: `.\build.ps1 -Test`
- Run UBSan tests (separate `build-san/`): `.\build.ps1 -Sanitize`

## Architecture Notes

- Pure C11 targeting Windows 10/11 x64 (`-DUNICODE -D_UNICODE -std=c11 -Wall -Wextra -Wpedantic`), zero external dependencies.
- Keep steady-state timer ticks allocation-free (`2000 ms` `WM_TIMER`, single UI thread).
- `src/collect_gpu.c` uses Windows 10/11 x64 `D3DKMTQueryStatistics` (`sizeof == 808`, `SEGMENT = 3`, `NODE = 5`, `Aperture` at offset `40`).
- `src/collect_cpu_temp.c` talks directly to `\\.\WinRing0_1_2_0` via `DeviceIoControl` (auto-starting `WinRing0x64.sys` via SCM when elevated) and serializes AMD SMN `0x60`/`0x64` access via `Global\Access_PCI`.
