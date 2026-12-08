#include "config.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define INI_SEC_CAP  128

static const wchar_t k_section[] = L"overlay";
// Inline key strings avoid pointer tables in .rdata (keeps PE .reloc empty).
static const wchar_t k_keys[4][8] = { L"metrics", L"opacity", L"align_h", L"align_v" };

static bool append_wstr(wchar_t *dst, size_t *pos, size_t cap, const wchar_t *s) {
    while (*s) {
        if (*pos + 1u >= cap) return false;
        dst[(*pos)++] = *s++;
    }
    dst[*pos] = L'\0';
    return true;
}

bool exe_dir_join(wchar_t *out, size_t cap, const wchar_t *sub, const wchar_t *file) {
    if (!out || cap == 0 || !file) return false;
    out[0] = L'\0';
    DWORD n = GetModuleFileNameW(NULL, out, (cap > 32768u) ? 32768u : (DWORD)cap);
    if (n == 0 || (size_t)n >= cap) {
        out[0] = L'\0';
        return false;
    }
    size_t pos = (size_t)n;
    while (pos > 0 && out[pos - 1] != L'\\' && out[pos - 1] != L'/') --pos;
    if (pos == 0 || (sub && !append_wstr(out, &pos, cap, sub)) || !append_wstr(out, &pos, cap, file)) {
        out[0] = L'\0';
        return false;
    }
    return true;
}

void config_init_path(wchar_t *out, size_t cap) {
    (void)exe_dir_join(out, cap, NULL, L"resource-usage.ini");
}

void config_load(const wchar_t *path, OverlayConfig *cfg) {
    uint32_t v[4] = { METRIC_DEFAULT, OPACITY_80, ALIGN_H_RIGHT, ALIGN_V_TOP };
    if (path && path[0] != L'\0') {
        for (size_t i = 0; i < ARRAY_LEN(k_keys); ++i) {
            v[i] = GetPrivateProfileIntW(k_section, k_keys[i], v[i], path);
        }
    }
    cfg->metric_mask = v[0] & METRIC_ALL;
    cfg->opacity = (v[1] <= (uint32_t)OPACITY_100) ? (OpacityStep)v[1] : OPACITY_80;
    cfg->align_h = (v[2] <= (uint32_t)ALIGN_H_RIGHT) ? (AlignH)v[2] : ALIGN_H_RIGHT;
    cfg->align_v = (v[3] <= (uint32_t)ALIGN_V_BOTTOM) ? (AlignV)v[3] : ALIGN_V_TOP;
}

void config_save(const wchar_t *path, const OverlayConfig *cfg) {
    if (!path || path[0] == L'\0') return;
    uint32_t vals[4] = {
        cfg->metric_mask & METRIC_ALL, (uint32_t)cfg->opacity,
        (uint32_t)cfg->align_h, (uint32_t)cfg->align_v,
    };
    wchar_t sec[INI_SEC_CAP];
    size_t pos = 0;
    for (size_t i = 0; i < ARRAY_LEN(k_keys); ++i) {
        // Reserve room for trailing NUL and final double-NUL section terminator.
        for (const wchar_t *k = k_keys[i]; *k && pos + 2 < INI_SEC_CAP; ++k) sec[pos++] = *k;
        if (pos + 2 < INI_SEC_CAP) sec[pos++] = L'=';
        wchar_t d[12];
        size_t dn = 0;
        uint32_t v = vals[i];
        do {
            d[dn++] = (wchar_t)(L'0' + (v % 10u));
            v /= 10u;
        } while (v > 0);
        while (dn > 0 && pos + 2 < INI_SEC_CAP) sec[pos++] = d[--dn];
        if (pos + 1 < INI_SEC_CAP) sec[pos++] = L'\0';
    }
    sec[pos] = L'\0';
    WritePrivateProfileSectionW(k_section, sec, path);
}
