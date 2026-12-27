# AGENTS.md

Single-line usage overlay in C11. Windows code is in `src/`, Linux Wayland code in `linux/src/`; they share no source.

## Commands

| | Windows | Linux |
|---|---|---|
| Release | `.\build.ps1` | `./linux/build.sh` |
| Tests | `.\build.ps1 -Test` | `./linux/build.sh --test` |
| UBSan | `.\build.ps1 -Sanitize` | `./linux/build.sh --sanitize` |

Run all three for the platform you changed. Tests cover only `core.c` (and `render.c` on Linux). New source files must be added to the build script.

## Rules

- No warnings under `-Wall -Wextra -Wpedantic`; no `-Wno-*` flags or warning pragmas.
- No third-party dependencies. Linux links only libc; NVML is loaded at runtime.
- Keep files few, short (max 500 lines), and readable. Headers are self-contained with minimal includes.
- Keep `core.{h,c}` and `render.c` free of OS APIs so it stays testable.
- No mutable globals; state lives in owner structs.
- Enum `switch`: list every case, no `default:`; handle invalid values after it.
- Check every allocation, syscall, and library result. Guard size arithmetic against overflow. Use bounded memory/string ops, never `sprintf` or `strcpy`.
- Single thread, no allocations per tick. Stop the timer when hidden.
- Keep tests minimal.

## Files (both platforms)

- `core`: `Metrics`, math, text formatting, text rendering (in `render.c` on Linux)
- `collect`: `Collector`; CPU, RAM, CPU temp. `collect.h` also declares the `gpu.c` API.
- `gpu.c`: `GpuCollector`; GPU %, temp, VRAM
- `main.c`: entry point and event loop (plus window and tray on Windows)

## Windows gotchas

- Release is `-nostdlib`: `crt_min.c` supplies the entry point, `memset`, and `memcpy`. Import only `kernel32`, `user32`, `gdi32`, `shell32`.
- Avoid static pointer tables; they add a `.reloc` section.
- CPU temp uses PawnIO and needs elevation. Hold the `Global\Access_PCI` mutex for AMD SMN reads. Never use WinRing0.
- `D3DKMT` structs in `gpu.c` are hand-written x64 ABI layouts; keep their `_Static_assert`s and offsets.

## Linux gotchas

- No `libwayland`: `wl_wire.c` packs and parses raw socket messages; `wayland.c` holds the opcodes, event handling, and surface.
- No heap use: directory scans go through the stack-buffered `DirIter`, not `opendir`.
- `collect.h` also holds the `WlOverlay` struct and the Wayland API.
- GPU order: NVIDIA (NVML via `dlopen`, only if the driver is present), AMD, Intel. Most VRAM wins within NVIDIA or AMD.
- `SIGUSR1` toggles visibility; `SIGTERM` and `SIGINT` exit.
