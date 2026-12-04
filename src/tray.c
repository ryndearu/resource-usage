#include "tray.h"
#include <shellapi.h>
#include <string.h>

#define TRAY_UID 1u

static void fill_nid(NOTIFYICONDATAW *nid, HWND hwnd) {
    memset(nid, 0, sizeof(*nid));
    nid->cbSize = sizeof(*nid);
    nid->hWnd = hwnd;
    nid->uID = TRAY_UID;
}

void tray_restore(Tray *t) {
    NOTIFYICONDATAW nid;
    fill_nid(&nid, t->hwnd);
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_TRAYICON;
    nid.hIcon = LoadIconW(NULL, MAKEINTRESOURCEW(32512));
    wcsncpy(nid.szTip, L"Resource Usage", 127);
    nid.szTip[127] = L'\0';
    t->added = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
}

void tray_init(Tray *t, HWND hwnd) {
    t->hwnd = hwnd;
    t->taskbar_msg = RegisterWindowMessageW(L"TaskbarCreated");
    t->added = false;
    tray_restore(t);
}

void tray_show_menu(const Tray *t, bool overlay_visible) {
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    AppendMenuW(menu, MF_STRING, IDM_TRAY_TOGGLE,
                overlay_visible ? L"Hide Overlay" : L"Show Overlay");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"Exit");

    POINT pt;
    GetCursorPos(&pt);
    // Required by Win32 shell so clicking outside dismisses the tray popup menu.
    SetForegroundWindow(t->hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN,
                   pt.x, pt.y, 0, t->hwnd, NULL);
    PostMessageW(t->hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void tray_remove(Tray *t) {
    if (!t->added) {
        return;
    }
    NOTIFYICONDATAW nid;
    fill_nid(&nid, t->hwnd);
    Shell_NotifyIconW(NIM_DELETE, &nid);
    t->added = false;
}
