#include "config.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>

static const wchar_t k_sec[] = L"overlay";

void config_init_path(wchar_t *out, size_t cap) {
    if (!out || cap == 0) {
        return;
    }
    out[0] = L'\0';
    DWORD req = (cap > 32768u) ? 32768u : (DWORD)cap;
    DWORD n = GetModuleFileNameW(NULL, out, req);
    if (n == 0 || (size_t)n >= cap) {
        out[0] = L'\0';
        return;
    }
    size_t sep = (size_t)n;
    while (sep > 0 && out[sep - 1] != L'\\' && out[sep - 1] != L'/') {
        --sep;
    }
    static const wchar_t k_file[] = L"resource-usage.ini";
    size_t flen = (sizeof(k_file) / sizeof(k_file[0])) - 1u;
    if (sep == 0 || sep > cap - 1u || flen > cap - 1u - sep) {
        out[0] = L'\0';
        return;
    }
    memcpy(out + sep, k_file, (flen + 1u) * sizeof(wchar_t));
}

void config_load(const wchar_t *path, OverlayConfig *cfg) {
    cfg->metric_mask = METRIC_DEFAULT;
    cfg->opacity = OPACITY_80;
    cfg->align_h = ALIGN_H_RIGHT;
    cfg->align_v = ALIGN_V_TOP;
    if (!path || path[0] == L'\0') {
        return;
    }
    UINT m  = GetPrivateProfileIntW(k_sec, L"metrics", METRIC_DEFAULT, path);
    UINT op = GetPrivateProfileIntW(k_sec, L"opacity", OPACITY_80, path);
    UINT ah = GetPrivateProfileIntW(k_sec, L"align_h", ALIGN_H_RIGHT, path);
    UINT av = GetPrivateProfileIntW(k_sec, L"align_v", ALIGN_V_TOP, path);
    cfg->metric_mask = m & METRIC_ALL;
    if (op <= (UINT)OPACITY_100)    cfg->opacity = (OpacityStep)op;
    if (ah <= (UINT)ALIGN_H_RIGHT)  cfg->align_h = (AlignH)ah;
    if (av <= (UINT)ALIGN_V_BOTTOM) cfg->align_v = (AlignV)av;
}

static void write_u32(const wchar_t *path, const wchar_t *key, uint32_t v) {
    wchar_t buf[12];
    size_t n = 0;
    do {
        buf[n++] = (wchar_t)(L'0' + (v % 10u));
        v /= 10u;
    } while (v > 0);
    for (size_t i = 0; i < n / 2; ++i) {
        wchar_t t = buf[i];
        buf[i] = buf[n - 1 - i];
        buf[n - 1 - i] = t;
    }
    buf[n] = L'\0';
    WritePrivateProfileStringW(k_sec, key, buf, path);
}

void config_save(const wchar_t *path, const OverlayConfig *cfg) {
    if (!path || path[0] == L'\0') {
        return;
    }
    write_u32(path, L"metrics", cfg->metric_mask & METRIC_ALL);
    write_u32(path, L"opacity", (uint32_t)cfg->opacity);
    write_u32(path, L"align_h", (uint32_t)cfg->align_h);
    write_u32(path, L"align_v", (uint32_t)cfg->align_v);
}
