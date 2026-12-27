# resource-usage for Linux (Wayland)

A tiny, click-through overlay that shows system usage in one line at the top center of your screen. It is written in pure C11 and does not need root.

```text
CPU 20% 54° | GPU 45% 70° | RAM 7.3/9.8G | VRAM 1.2/2.0G
```

It works on Wayland compositors that support `zwlr_layer_shell_v1`, such as KDE Plasma 6, Hyprland, Sway, River, Niri, and Wayfire.

## Features

- **Small:** a ~27 KB binary with a built-in font. No Qt, GTK, or FreeType.
- **Light:** updates every second and stops its timer when hidden.
- **Out of the way:** 75% opacity, ignores mouse and keyboard input, and sits below top panels.
- **Single instance:** only one copy runs at a time.

## Build

You need a C11 compiler (`gcc`, `clang`, or `zig`) and a few system libraries. On Arch or CachyOS:

```sh
sudo pacman -S --needed wayland procps-ng lm_sensors libdrm
```

Then, from the repository root:

```sh
./linux/build.sh              # release build: linux/build/resource-usage
./linux/build.sh --test       # unit tests
./linux/build.sh --sanitize   # unit tests with UBSan
```

## Run

| Action | Command |
|---|---|
| Start | `./linux/build/resource-usage &` |
| Hide or show | `pkill -USR1 -x resource-usage` |
| Quit | `pkill -x resource-usage` |

### KDE Plasma 6 setup

- **Start at login:** System Settings → Autostart → Add Application, then select `resource-usage`.
- **Hide/show shortcut:** System Settings → Keyboard → Shortcuts → Add Command, then enter `pkill -USR1 -x resource-usage`.

## Where the numbers come from

| Metric | Source |
|---|---|
| CPU % and RAM | `libproc2` |
| CPU temperature | `libsensors`; left out if no sensor is found |
| NVIDIA GPU | NVML, loaded only when the NVIDIA driver is present |
| AMD GPU | `libdrm_amdgpu` |
| Intel GPU | Idle time from sysfs and temperature from `libsensors`; no VRAM |

The overlay shows one GPU. NVIDIA is tried first, then AMD, then Intel. If you have several GPUs from NVIDIA or AMD, it picks the one with the most VRAM.

## Project layout

| Path | Purpose |
|---|---|
| `src/main.c` | Startup, signals, and the main loop |
| `src/wayland.c` | Overlay window |
| `src/collect.c` | CPU, RAM, and CPU temperature |
| `src/gpu.c` | GPU usage, temperature, and VRAM |
| `src/core.c` | Text formatting, math, font, and drawing |
| `tests/` | Unit tests |
| `build.sh` | Build and test script |
