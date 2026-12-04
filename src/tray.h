#ifndef TRAY_H
#define TRAY_H

#define WIN32_LEAN_AND_MEAN
#include <stdbool.h>
#include <windows.h>

#define WM_TRAYICON     (WM_APP + 1)
#define IDM_TRAY_TOGGLE 1001
#define IDM_TRAY_EXIT   1002

typedef struct {
    HWND hwnd;
    UINT taskbar_msg;
    bool added;
} Tray;

void tray_init(Tray *t, HWND hwnd);
void tray_restore(Tray *t);
void tray_show_menu(const Tray *t, bool overlay_visible);
void tray_remove(Tray *t);

#endif
