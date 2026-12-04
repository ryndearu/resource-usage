#ifndef TRAY_H
#define TRAY_H

#define WIN32_LEAN_AND_MEAN
#include "metrics.h"
#include <stdbool.h>
#include <stdint.h>
#include <windows.h>

#define WM_TRAYICON      (WM_APP + 1)
#define IDM_TRAY_TOGGLE  1001
#define IDM_TRAY_EXIT    1002
#define IDM_METRIC_CPU   1100
#define IDM_METRIC_GPU   1101
#define IDM_METRIC_RAM   1102
#define IDM_METRIC_VRAM  1103
#define IDM_METRIC_NET   1104
#define IDM_METRIC_BAT   1105
#define IDM_OPACITY_70   1200
#define IDM_OPACITY_80   1201
#define IDM_OPACITY_90   1202
#define IDM_OPACITY_100  1203
#define IDM_ALIGN_TOP    1300
#define IDM_ALIGN_BOTTOM 1301
#define IDM_ALIGN_LEFT   1310
#define IDM_ALIGN_CENTER 1311
#define IDM_ALIGN_RIGHT  1312

typedef struct {
    HWND hwnd;
    UINT taskbar_msg;
    bool added;
} Tray;

void tray_init(Tray *t, HWND hwnd);
void tray_restore(Tray *t);
void tray_show_menu(const Tray *t, bool overlay_visible,
                    uint32_t metric_mask, OpacityStep opacity,
                    AlignH align_h, AlignV align_v);
void tray_remove(Tray *t);

#endif
