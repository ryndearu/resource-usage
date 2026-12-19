# resource-usage (Linux / Wayland)

Minimal, always-on-top, click-through single-line resource usage overlay pinned top-center at `75%` opacity for Wayland compositors implementing `zwlr_layer_shell_v1` (KDE Plasma 6 / KWin on CachyOS & Arch Linux, Hyprland, Sway, River, Niri, Wayfire). Written in pure C11 with zero third-party dependencies and zero heap allocations.

```text
CPU 20% 54° | GPU 45% 70° | RAM 7.3/9.8G | VRAM 1.2/2.0G
```

## Highlights

- **Zero third-party dependencies:** Talks directly to the Wayland compositor over `$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY` (`wl_compositor`, `wl_shm` via `memfd_create`, `zwlr_layer_shell_v1`) and rasterizes the metric charset from a 192-byte embedded `5×8` monospace glyph bitmap with 1px outline rim + drop shadow. Links only `libc` (`dlopen("libnvidia-ml.so.1")` at runtime for NVIDIA).
- **Minimal footprint:** ~22 KB stripped ELF (`0` `.data.rel.ro`, `0` heap VMAs / ~181 KB PSS), zero `malloc`/`calloc`/`opendir`/`stdio` usage, single-threaded `poll()` loop (`timerfd` at `1000 ms` with `200 ms` timer slack + `signalfd` + Wayland fd), timer disarmed when hidden (`0%` CPU), and double-buffered `464×12` `wl_shm` surface (`~44 KB`, dirty-bbox damage).
- **Unobtrusive UI:** `ZWLR_LAYER_OVERLAY`, top-center anchored with `2px` top margin (`exclusive_zone = 0` respects top panels), empty `wl_region` click-through, `keyboard_interactivity = NONE`, permanent `75%` opacity.
- **Metrics (no root required):**
  - **CPU % & RAM GB:** Cached `/proc/stat` and `/proc/meminfo` (`pread` at offset `0`).
  - **CPU Temp:** Auto-discovers `/sys/class/hwmon` (`k10temp`/`zenpower`/`zenpower3` preferring `Tdie`/`Tctl`, `coretemp` preferring `Package id 0`, or `x86_pkg_temp`/`acpitz` fallback). Automatically omitted if no sensor exists.
  - **GPU %, Temp, VRAM GB:**
    - **NVIDIA:** Runtime `dlopen("libnvidia-ml.so.1")` (NVML), skipped unless `/dev/nvidiactl` or `/sys/module/nvidia` is present.
    - **AMD (`amdgpu`):** `/sys/class/drm/card*/device/` (`gpu_busy_percent`, `mem_info_vram_used`/`total`, `hwmon` temp; prefers discrete GPU with largest VRAM over integrated APU).
    - **Intel (`xe` / `i915`):** `idle_residency_ms` / `rc6_residency_ms` delta vs `CLOCK_MONOTONIC` + optional `hwmon` temp.

## Build & Test (CachyOS / Arch Linux)

Requires only a C11 compiler (`gcc`, `clang`, or `zig` — no Wayland, FreeType, Fontconfig, D-Bus, or Qt/GTK packages needed):

```sh
chmod +x linux/build.sh

# Unit tests and UBSan
./linux/build.sh --test
./linux/build.sh --sanitize

# Release binary -> linux/build/resource-usage
./linux/build.sh
```

## Usage & KDE Plasma 6 Shortcuts

- **Start overlay:** `./linux/build/resource-usage &` (single-instance `flock` at `$XDG_RUNTIME_DIR/resource-usage.lock` prevents duplicates).
- **Hide / Show (pauses polling timer):** `pkill -USR1 -x resource-usage`
- **Quit:** `pkill -x resource-usage`
- **KDE Plasma 6 integration:**
  - *Autostart:* System Settings -> Autostart -> Add Application -> select `resource-usage`.
  - *Toggle hotkey:* System Settings -> Keyboard -> Shortcuts -> Add Command -> `pkill -USR1 -x resource-usage`.

## Layout

- `linux/src/core.{h,c}` — OS-independent `Metrics`, `/proc` & millidegree parsers, and UTF-8 overlay formatter
- `linux/src/render.c` — OS-independent embedded `5×8` glyph bitmap, `calc_overlay_damage`, and active-bbox premultiplied ARGB8888 outlined-text compositor
- `linux/src/collect.h` — shared stack `DirIter`, Linux telemetry, and `464×12` Wayland overlay structs/prototypes
- `linux/src/collect.c` — stack-buffered `getdents64` `DirIter`, `/proc/stat`, `/proc/meminfo`, and label-first `/sys/class/hwmon` CPU temp collector
- `linux/src/collect_gpu.c` — NVIDIA (driver-guarded NVML `dlopen`) and single-pass `/sys/class/drm` AMD (`amdgpu`) / Intel (`xe`/`i915`) GPU telemetry
- `linux/src/wayland_proto.h` & `linux/src/wayland_wire.c` — Wayland / `zwlr_layer_shell_v1` protocol opcodes, Unix socket transport, batched `sendmsg`, and event framing
- `linux/src/wayland.c` — Wayland registry/layer-shell lifecycle, `memfd_create` double-buffered `464×12` `wl_shm` setup, and surface presentation
- `linux/src/main.c` — single-instance `flock` guard, `PR_SET_TIMERSLACK` coalescing, and `signalfd`/`timerfd`/`poll` event loop (`SIGUSR1` toggle, `SIGTERM`/`SIGINT` exit)
- `linux/tests/test_core.c` — pure-C unit tests for math, parsers, formatter, and pixel compositor
- `linux/build.sh` — POSIX shell build/test/UBSan script
