#include "tray.h"
#include <shellapi.h>
#include <string.h>

#define TRAY_UID     1u
#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

// Inline labels avoid pointer arrays in .rdata (keeps PE .reloc empty).
typedef struct {
    uint16_t id;
    wchar_t  label[8];
} MenuItem;

static void fill_nid(NOTIFYICONDATAW *nid, HWND hwnd) {
    memset(nid, 0, sizeof(*nid));
    nid->cbSize = sizeof(*nid);
    nid->hWnd = hwnd;
    nid->uID = TRAY_UID;
}

void tray_restore(Tray *t) {
    static const wchar_t k_tip[] = L"Resource Usage";
    NOTIFYICONDATAW nid;
    fill_nid(&nid, t->hwnd);
    _Static_assert(sizeof(k_tip) <= sizeof(nid.szTip), "tray tip exceeds szTip buffer");

    HICON icon = LoadIconW(NULL, IDI_APPLICATION);
    nid.uFlags = NIF_MESSAGE | NIF_TIP | (icon ? NIF_ICON : 0u);
    nid.uCallbackMessage = WM_TRAYICON;
    nid.hIcon = icon;
    memcpy(nid.szTip, k_tip, sizeof(k_tip));
    t->added = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
}

void tray_init(Tray *t, HWND hwnd) {
    t->hwnd = hwnd;
    t->taskbar_msg = RegisterWindowMessageW(L"TaskbarCreated");
    t->added = false;
    tray_restore(t);
}

static HMENU build_submenu(const MenuItem *items, size_t count, uint32_t check_mask) {
    HMENU sub = CreatePopupMenu();
    if (!sub) return NULL;
    for (size_t i = 0; i < count; ++i) {
        BOOL ok = (items[i].id == 0u)
                      ? AppendMenuW(sub, MF_SEPARATOR, 0, NULL)
                      : AppendMenuW(sub, MF_STRING | ((check_mask & (1u << i)) ? MF_CHECKED : MF_UNCHECKED),
                                    items[i].id, items[i].label);
        if (!ok) {
            DestroyMenu(sub);
            return NULL;
        }
    }
    return sub;
}

static bool attach_submenu(HMENU parent, HMENU *sub, const wchar_t *label) {
    if (!*sub || !AppendMenuW(parent, MF_POPUP, (UINT_PTR)*sub, label)) return false;
    *sub = NULL; // Owned by parent menu once attached.
    return true;
}

void tray_show_menu(const Tray *t, bool overlay_visible,
                    uint32_t metric_mask, OpacityStep opacity,
                    AlignH align_h, AlignV align_v) {
    _Static_assert(METRIC_CPU == (1u << 0) && METRIC_GPU == (1u << 1) &&
                   METRIC_RAM == (1u << 2) && METRIC_VRAM == (1u << 3) &&
                   METRIC_NET == (1u << 4) && METRIC_BAT == (1u << 5),
                   "MetricFlags bit order must match tray menu order");
    _Static_assert(IDM_OPACITY_100 == IDM_OPACITY_70 + OPACITY_100 &&
                   IDM_ALIGN_BOTTOM == IDM_ALIGN_TOP + ALIGN_V_BOTTOM &&
                   IDM_ALIGN_RIGHT == IDM_ALIGN_LEFT + ALIGN_H_RIGHT,
                   "radio menu IDs must be contiguous");

    static const MenuItem k_metrics[] = {
        { IDM_METRIC_CPU, L"CPU" },     { IDM_METRIC_GPU, L"GPU" },
        { IDM_METRIC_RAM, L"RAM" },     { IDM_METRIC_VRAM, L"VRAM" },
        { IDM_METRIC_NET, L"Network" }, { IDM_METRIC_BAT, L"Battery" },
    };
    static const MenuItem k_pos[] = {
        { IDM_ALIGN_TOP, L"Top" },   { IDM_ALIGN_BOTTOM, L"Bottom" }, { 0u, L"" },
        { IDM_ALIGN_LEFT, L"Left" }, { IDM_ALIGN_CENTER, L"Center" }, { IDM_ALIGN_RIGHT, L"Right" },
    };
    static const MenuItem k_opacity[] = {
        { IDM_OPACITY_70, L"70%" }, { IDM_OPACITY_80, L"80%" },
        { IDM_OPACITY_90, L"90%" }, { IDM_OPACITY_100, L"100%" },
    };

    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    HMENU m_sub = build_submenu(k_metrics, ARRAY_LEN(k_metrics), metric_mask);
    HMENU p_sub = build_submenu(k_pos, ARRAY_LEN(k_pos), 0u);
    HMENU o_sub = build_submenu(k_opacity, ARRAY_LEN(k_opacity), 0u);
    if (p_sub) {
        UINT av = (align_v <= ALIGN_V_BOTTOM) ? (IDM_ALIGN_TOP + (UINT)align_v) : IDM_ALIGN_TOP;
        UINT ah = (align_h <= ALIGN_H_RIGHT) ? (IDM_ALIGN_LEFT + (UINT)align_h) : IDM_ALIGN_RIGHT;
        CheckMenuRadioItem(p_sub, IDM_ALIGN_TOP, IDM_ALIGN_BOTTOM, av, MF_BYCOMMAND);
        CheckMenuRadioItem(p_sub, IDM_ALIGN_LEFT, IDM_ALIGN_RIGHT, ah, MF_BYCOMMAND);
    }
    if (o_sub) {
        UINT op = (opacity <= OPACITY_100) ? (IDM_OPACITY_70 + (UINT)opacity) : IDM_OPACITY_80;
        CheckMenuRadioItem(o_sub, IDM_OPACITY_70, IDM_OPACITY_100, op, MF_BYCOMMAND);
    }

    bool built = m_sub && p_sub && o_sub &&
                 AppendMenuW(menu, MF_STRING, IDM_TRAY_TOGGLE,
                             overlay_visible ? L"Hide Overlay" : L"Show Overlay") &&
                 AppendMenuW(menu, MF_SEPARATOR, 0, NULL) &&
                 attach_submenu(menu, &m_sub, L"Metrics") &&
                 attach_submenu(menu, &p_sub, L"Position") &&
                 attach_submenu(menu, &o_sub, L"Opacity") &&
                 AppendMenuW(menu, MF_SEPARATOR, 0, NULL) &&
                 AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"Exit");

    if (m_sub) DestroyMenu(m_sub);
    if (p_sub) DestroyMenu(p_sub);
    if (o_sub) DestroyMenu(o_sub);

    POINT pt = { 0, 0 };
    if (built && GetCursorPos(&pt)) {
        // Required by Win32 shell so clicking outside dismisses the tray popup menu.
        SetForegroundWindow(t->hwnd);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN,
                       pt.x, pt.y, 0, t->hwnd, NULL);
        PostMessageW(t->hwnd, WM_NULL, 0, 0);
    }
    DestroyMenu(menu);
}

void tray_remove(Tray *t) {
    if (!t->added) return;
    NOTIFYICONDATAW nid;
    fill_nid(&nid, t->hwnd);
    Shell_NotifyIconW(NIM_DELETE, &nid);
    t->added = false;
}
