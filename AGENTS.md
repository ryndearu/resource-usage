# AGENTS.md

## Commands

### Windows (x64)
- Build release: `.\build.ps1` (outputs zero-CRT `build\resource-usage.exe` via `zig cc -target x86_64-windows-gnu -Os -flto -fomit-frame-pointer -nostdlib`)
- Run unit tests: `.\build.ps1 -Test`
- Run UBSan tests (separate `build-san/`): `.\build.ps1 -Sanitize`

### Linux / Wayland (x64)
- Build release: `./linux/build.sh` (outputs stripped `linux/build/resource-usage` via `cc`/`gcc`/`clang`/`zig cc -Os -flto`)
- Run unit tests: `./linux/build.sh --test`
- Run UBSan tests (separate `linux/build-san/`): `./linux/build.sh --sanitize`

## Engineering Rules

- Pure C11 targeting Windows 10/11 x64 (`-DUNICODE -D_UNICODE -std=c11 -Wall -Wextra -Wpedantic`) and Linux Wayland (`-std=c11 -Wall -Wextra -Wpedantic`), zero third-party dependencies, no `-Wno-*` flags or warning pragmas.
- Keep code clean, human-readable, and auditable; keep file count and LOC minimal, every file `<= 500` lines (exempt: tests, migrations, generated, static/i18n), and headers self-contained with minimal includes.
- Isolate OS-independent logic (`src/core.{h,c}`, `linux/src/core.{h,c}`, and `linux/src/render.c`) from OS APIs so pure-C unit tests run cleanly under UBSan (`build-san/` and `linux/build-san/`).
- No mutable globals or static constructors (collector and UI state live inside owner structs).
- Use exhaustive enum `switch` without `default:` (handle invalid values after the `switch`).
- Check allocation, syscall, and OS library return values; use bounded string/memory ops only (`memcpy`, never `sprintf`/`strcpy`); guard integer/size arithmetic against overflow.
- Keep steady-state ticks allocation-free on a single thread (`2000 ms` `WM_TIMER` on Windows, `1000 ms` `poll()` + `timerfd` on Linux); stop/disarm the timer when hidden (`0%` CPU).
- Keep unit tests minimal in `tests/test_core.c` and `linux/tests/test_core.c`; run test, UBSan, and release builds after changes.

## Architecture Notes

### Windows (`src/`)
- `src/crt_min.c`: release-only `-nostdlib` entry (`mainCRTStartup`) and `-fno-builtin` `memset`/`memcpy` (ERMS `__stosb`/`__movsb`); imports only `kernel32`, `user32`, `gdi32`, `shell32` and avoids static pointer tables so PE emits zero `.reloc` section.
- `src/core.{h,c}`: OS-independent `Metrics` struct, `CPU | GPU | RAM | VRAM` integer UTF-16 formatter, `calc_top_center_x`, `calc_usage_pct`, `decode_amd_smn_temp`, and 1-row rolling premultiplied BGRA outlined-text compositor (`composite_outlined_text`).
- `src/collect.{h,c}`: Win32 telemetry owner (`Collector`) — CPU % (`GetSystemTimes`), RAM (`GlobalMemoryStatusEx`), and PawnIO CPU Temp (`TokenElevation` via `kernelbase.dll`, `\Device\PawnIO`, `AMDFamily17.bin` SMN `0x00059800` serialized via `Global\Access_PCI`, `IntelMSR.bin` `0x19C`/`0x1A2`, periodic reconnect; zero WinRing0).
- `src/collect_gpu.c`: direct `gdi32.lib` `D3DKMT` GPU discovery/utilization/temp/VRAM (`KMTQAITYPE_ADAPTERTYPE = 15`, `KMTQAITYPE_ADAPTERPERFDATA = 62`, `D3DKMTQueryStatistics` `sizeof == 808`, `SEGMENT = 3`, `NODE = 5`, `Aperture` at offset `40`, input union at `800`).
- `src/surface.{h,c}`: DPI-scaled `12px Consolas` GDI DIB surface (`OverlaySurface`, cached `rcWork`/`shown`) and `UpdateLayeredWindow` presenter at permanent `80%` opacity.
- `src/main.c`: click-through layered window pinned top-center, startup `SetProcessWorkingSetSize` trim, single-instance mutex (`Local\RU`), Per-Monitor DPI v2, `2000 ms` timer, and minimal tray menu (`Hide/Show Overlay`, `Exit`).

### Linux / Wayland (`linux/src/`)
- `linux/src/core.{h,c}`: OS-independent `Metrics`, `/proc/stat`, early-exit `/proc/meminfo`, and millidegree parsers (fixed-width `.rodata` tables, zero PIE `.data.rel.ro`), and UTF-8 formatter.
- `linux/src/render.c`: OS-independent embedded 192-byte `5x8` monospace glyph bitmap, `calc_overlay_damage`, and active-bbox premultiplied ARGB8888 outlined-text compositor (`render_overlay_line` at `75%` opacity, zero per-pixel divisions).
- `linux/src/collect.h`: shared stack `DirIter`, Linux telemetry (`Collector`, `GpuCollector`), and Wayland overlay (`WlOverlay`, `464x12` double buffer) structs and prototypes.
- `linux/src/collect.c`: stack-buffered `getdents64` `DirIter` (zero `opendir` heap), cached-fd `/proc/stat`, `/proc/meminfo` (`pread` offset `0`), and label-first unprivileged `/sys/class/hwmon` CPU temp discovery (`k10temp`/`zenpower`/`zenpower3`/`coretemp`/`x86_pkg_temp`/`acpitz`).
- `linux/src/collect_gpu.c`: NVIDIA (`/dev/nvidiactl`/`/sys/module/nvidia`-guarded `dlopen("libnvidia-ml.so.1")` NVML) and single-pass `/sys/class/drm` AMD (`amdgpu` sysfs + `hwmon`, preferring discrete VRAM) and Intel (`xe`/`i915` idle residency + `hwmon`) GPU telemetry.
- `linux/src/wayland_proto.h` & `linux/src/wayland_wire.c`: Wayland + `zwlr_layer_shell_v1` protocol opcodes, Unix socket connection, batched `tx_buf` `MSG_DONTWAIT` `sendmsg` (`SCM_RIGHTS`), and `recvmsg` event framing.
- `linux/src/wayland.c`: Wayland registry/layer-shell lifecycle, `memfd_create` double-buffered `464x12` `wl_shm` setup, dirty-bbox `wl_surface::damage`, `ZWLR_LAYER_OVERLAY`, `ANCHOR_TOP`, `2px` top margin, `exclusive_zone = 0`, empty `wl_region` click-through, and unmap/remap hide/show.
- `linux/src/main.c`: true zero-heap/zero-`stdio` entry (`0` `[heap]` VMAs, `WlOverlay` and `Collector` on stack), `$XDG_RUNTIME_DIR/resource-usage.lock` single-instance `flock`, `PR_SET_TIMERSLACK` (`200 ms`) coalescing, and `poll()` + `timerfd` (`1000 ms`, disarmed when hidden) + `signalfd` (`SIGUSR1` toggle, `SIGTERM`/`SIGINT` exit).
