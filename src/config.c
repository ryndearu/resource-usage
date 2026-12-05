#include "config.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define INI_SEC_CAP  128

static const wchar_t k_section[] = L"overlay";
// Inline key strings avoid pointer tables in .rdata (keeps PE .reloc empty).
static const wchar_t k_keys[4][8] = {
    L"metrics",
    L"opacity",
    L"align_h",
    L"align_v",
};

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
    size_t flen = ARRAY_LEN(k_file) - 1u;
    if (sep == 0 || sep > cap - 1u || flen > cap - 1u - sep) {
        out[0] = L'\0';
        return;
    }
    memcpy(out + sep, k_file, (flen + 1u) * sizeof(wchar_t));
}

void config_load(const wchar_t *path, OverlayConfig *cfg) {
    uint32_t vals[4] = { METRIC_DEFAULT, OPACITY_80, ALIGN_H_RIGHT, ALIGN_V_TOP };
    if (path && path[0] != L'\0') {
        for (size_t i = 0; i < ARRAY_LEN(k_keys); ++i) {
            vals[i] = GetPrivateProfileIntW(k_section, k_keys[i], vals[i], path);
        }
    }
    cfg->metric_mask = vals[0] & METRIC_ALL;
    cfg->opacity = (vals[1] <= (uint32_t)OPACITY_100) ? (OpacityStep)vals[1] : OPACITY_80;
    cfg->align_h = (vals[2] <= (uint32_t)ALIGN_H_RIGHT) ? (AlignH)vals[2] : ALIGN_H_RIGHT;
    cfg->align_v = (vals[3] <= (uint32_t)ALIGN_V_BOTTOM) ? (AlignV)vals[3] : ALIGN_V_TOP;
}

static void append_kv(wchar_t *dst, size_t *pos, size_t cap,
                      const wchar_t *key, uint32_t value) {
    // Reserve room for the trailing NUL and final double-NUL section terminator.
    while (*key && *pos + 2 < cap) {
        dst[(*pos)++] = *key++;
    }
    if (*pos + 2 < cap) {
        dst[(*pos)++] = L'=';
    }
    wchar_t digits[12];
    size_t n = 0;
    do {
        digits[n++] = (wchar_t)(L'0' + (value % 10u));
        value /= 10u;
    } while (value > 0);
    while (n > 0 && *pos + 2 < cap) {
        dst[(*pos)++] = digits[--n];
    }
    if (*pos + 1 < cap) {
        dst[(*pos)++] = L'\0';
    }
}

void config_save(const wchar_t *path, const OverlayConfig *cfg) {
    if (!path || path[0] == L'\0') {
        return;
    }
    uint32_t vals[4] = {
        cfg->metric_mask & METRIC_ALL,
        (uint32_t)cfg->opacity,
        (uint32_t)cfg->align_h,
        (uint32_t)cfg->align_v,
    };
    wchar_t sec[INI_SEC_CAP];
    size_t pos = 0;
    for (size_t i = 0; i < ARRAY_LEN(k_keys); ++i) {
        append_kv(sec, &pos, ARRAY_LEN(sec), k_keys[i], vals[i]);
    }
    sec[pos] = L'\0';
    WritePrivateProfileSectionW(k_section, sec, path);
}
