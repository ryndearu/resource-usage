#include "metrics.h"
#include "text_alpha.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

static void test_opacity_step(void) {
    static const struct {
        OpacityStep step;
        uint8_t     want;
    } cases[] = {
        { OPACITY_70,  179u },
        { OPACITY_80,  204u },
        { OPACITY_90,  230u },
        { OPACITY_100, 255u },
        { (OpacityStep)99, 204u },
    };
    for (size_t i = 0; i < ARRAY_LEN(cases); ++i) {
        CHECK(opacity_step_to_alpha(cases[i].step) == cases[i].want);
    }
}

static void test_overlay_pos(void) {
    static const struct {
        int32_t    l, t, r, b, w, h, mx, my;
        AlignH     ah;
        AlignV     av;
        int32_t    want_x, want_y;
    } cases[] = {
        { 0, 0, 1920, 1040, 400, 20, 8, 4, ALIGN_H_LEFT,   ALIGN_V_TOP,    8,    4 },
        { 0, 0, 1920, 1040, 400, 20, 8, 4, ALIGN_H_CENTER, ALIGN_V_TOP,    760,  4 },
        { 0, 0, 1920, 1040, 400, 20, 8, 4, ALIGN_H_RIGHT,  ALIGN_V_TOP,    1512, 4 },
        { 0, 0, 1920, 1040, 400, 20, 8, 4, ALIGN_H_LEFT,   ALIGN_V_BOTTOM, 8,    1016 },
        { 0, 0, 1920, 1040, 400, 20, 8, 4, ALIGN_H_CENTER, ALIGN_V_BOTTOM, 760,  1016 },
        { 0, 0, 1920, 1040, 400, 20, 8, 4, ALIGN_H_RIGHT,  ALIGN_V_BOTTOM, 1512, 1016 },
        // Oversized window clamps to work-area origin rather than going negative/off-screen.
        { 100, 50, 300, 100, 500, 80, 8, 4, ALIGN_H_RIGHT, ALIGN_V_BOTTOM, 100,  50 },
        { 100, 50, 300, 100, 500, 80, 8, 4, ALIGN_H_CENTER, ALIGN_V_TOP,   100,  54 },
    };
    for (size_t i = 0; i < ARRAY_LEN(cases); ++i) {
        OverlayPos p = calc_overlay_pos(cases[i].l, cases[i].t, cases[i].r, cases[i].b,
                                        cases[i].w, cases[i].h, cases[i].mx, cases[i].my,
                                        cases[i].ah, cases[i].av);
        CHECK(p.x == cases[i].want_x);
        CHECK(p.y == cases[i].want_y);
    }
}

static void test_usage_pct(void) {
    static const struct {
        uint64_t prev_idle, prev_total, curr_idle, curr_total;
        uint8_t  want;
    } cases[] = {
        { 0, 100, 50, 200, 50 },
        { 100, 200, 200, 300, 0 },
        { 100, 200, 100, 300, 100 },
        { 100, 200, 100, 200, 0 },
        { 100, 500, 50, 400, 0 },
        { 0, 1000, 875, 2000, 13 },
        // Large counter delta exceeding UINT64_MAX / 100 must not overflow.
        { 0, 0, UINT64_MAX / 4, UINT64_MAX, 75 },
    };
    for (size_t i = 0; i < ARRAY_LEN(cases); ++i) {
        uint8_t got = calc_usage_pct(cases[i].prev_idle, cases[i].prev_total,
                                     cases[i].curr_idle, cases[i].curr_total);
        CHECK(got == cases[i].want);
    }
}

static void test_amd_smn_temp(void) {
    static const struct {
        uint32_t raw;
        int16_t  want;
    } cases[] = {
        { 432u << 21, 54 },                 // 54.0 C, range_sel = 0
        { (784u << 21) | 0x00080000u, 49 }, // 49.0 C, range_sel = 1 (-49 C shift)
        { 0u, -1 },                         // uninitialized / invalid
        { 0xFFFFFFFFu, -1 },                // bus read error
    };
    for (size_t i = 0; i < ARRAY_LEN(cases); ++i) {
        CHECK(decode_amd_smn_temp(cases[i].raw) == cases[i].want);
    }
}

static void test_format_rate(void) {
    static const struct {
        uint64_t       bps;
        const wchar_t *want;
    } cases[] = {
        { 0, L"0.00K" },
        { 595, L"0.58K" },
        { 10239, L"10.0K" },
        { 18ull * 1024, L"18.0K" },
        { 102348, L"99.9K" },
        { 102349, L"0.10M" },
        { 100ull * 1024 - 1, L"0.10M" },
        { 124ull * 1024, L"0.12M" },
        { 4ull * 1024 * 1024 + 512ull * 1024, L"4.50M" },
        { 24ull * 1024 * 1024 + 307ull * 1024, L"24.3M" },
        { 100ull * 1024 * 1024, L"0.10G" },
        { 2ull * 1024 * 1024 * 1024, L"2.00G" },
        { UINT64_MAX, L"99.9G" },
    };
    for (size_t i = 0; i < ARRAY_LEN(cases); ++i) {
        wchar_t buf[32];
        format_rate_w(cases[i].bps, buf, ARRAY_LEN(buf));
        CHECK(wcslen(buf) == 5);
        CHECK(wcscmp(buf, cases[i].want) == 0);
    }
}

static void test_format_overlay_line(void) {
    static const Metrics full = {
        .cpu_pct = 12, .show_cpu_temp = true, .cpu_temp_c = 54,
        .ram_used_mb = 6554, .ram_total_mb = 15667,
        .gpu_pct = 8, .gpu_temp_c = 49,
        .vram_used_mb = 1229, .vram_total_mb = 2048,
        .battery_pct = 84, .ac_plugged = true,
        .net_down_bps = 124 * 1024, .net_up_bps = 18 * 1024,
    };
    static const Metrics non_admin = {
        .cpu_pct = 12, .show_cpu_temp = false, .cpu_temp_c = -1,
        .ram_used_mb = 6554, .ram_total_mb = 15667,
        .gpu_pct = 8, .gpu_temp_c = 49,
        .vram_used_mb = 1229, .vram_total_mb = 2048,
        .battery_pct = 84, .ac_plugged = true,
        .net_down_bps = 124 * 1024, .net_up_bps = 18 * 1024,
    };
    static const Metrics desktop_missing = {
        .cpu_pct = 12, .show_cpu_temp = true, .cpu_temp_c = -1,
        .ram_used_mb = 6554, .ram_total_mb = 15667,
        .gpu_pct = -1, .gpu_temp_c = -1,
        .vram_used_mb = -1, .vram_total_mb = 2048,
        .battery_pct = -1, .ac_plugged = false,
        .net_down_bps = 0, .net_up_bps = 0,
    };
    static const Metrics up_heavy = {
        .net_down_bps = 0, .net_up_bps = 24ull * 1024 * 1024 + 307ull * 1024,
    };
    static const Metrics gig_pair = {
        .net_down_bps = 2ull * 1024 * 1024 * 1024, .net_up_bps = 24ull * 1024 * 1024,
    };
    static const Metrics boundary_pair = {
        .net_down_bps = 102349, .net_up_bps = 50ull * 1024,
    };
    static const Metrics kb_pair = {
        .net_down_bps = 18ull * 1024, .net_up_bps = 5ull * 1024,
    };
    static const struct {
        const Metrics *m;
        uint32_t       mask;
        const wchar_t *want;
    } cases[] = {
        { &full, METRIC_ALL, L"CPU 12% 54\x00B0 | GPU 8% 49\x00B0 | RAM 6.4/15.3G | VRAM 1.2/2.0G | \x2193" L"0.12M \x2191" L"0.02M | BAT 84%+" },
        { &full, METRIC_DEFAULT, L"CPU 12% 54\x00B0 | GPU 8% 49\x00B0 | RAM 6.4/15.3G | VRAM 1.2/2.0G" },
        { &non_admin, METRIC_DEFAULT, L"CPU 12% | GPU 8% 49\x00B0 | RAM 6.4/15.3G | VRAM 1.2/2.0G" },
        { &full, METRIC_ALL & ~METRIC_NET, L"CPU 12% 54\x00B0 | GPU 8% 49\x00B0 | RAM 6.4/15.3G | VRAM 1.2/2.0G | BAT 84%+" },
        { &full, METRIC_CPU | METRIC_BAT, L"CPU 12% 54\x00B0 | BAT 84%+" },
        { &full, METRIC_NET, L"\x2193" L"0.12M \x2191" L"0.02M" },
        { &up_heavy, METRIC_NET, L"\x2193" L"0.00M \x2191" L"24.3M" },
        { &gig_pair, METRIC_NET, L"\x2193" L"2.00G \x2191" L"0.02G" },
        { &boundary_pair, METRIC_NET, L"\x2193" L"0.10M \x2191" L"0.05M" },
        { &kb_pair, METRIC_NET, L"\x2193" L"18.0K \x2191" L"5.00K" },
        { &full, 0u, L"" },
        { &desktop_missing, METRIC_ALL, L"CPU 12% --\x00B0 | GPU --% --\x00B0 | RAM 6.4/15.3G | VRAM -- | \x2193" L"0.00K \x2191" L"0.00K" },
        { &desktop_missing, METRIC_BAT, L"" },
    };
    for (size_t i = 0; i < ARRAY_LEN(cases); ++i) {
        wchar_t buf[160];
        size_t len = format_overlay_line(cases[i].m, cases[i].mask, buf, ARRAY_LEN(buf));
        CHECK(len == wcslen(cases[i].want));
        CHECK(wcscmp(buf, cases[i].want) == 0);
    }
}

static void test_composite_outlined_text(void) {
    uint32_t pixels[5 * 5];
    uint8_t row_buf[3 * 16];
    memset(pixels, 0, sizeof(pixels));
    pixels[2 * 5 + 2] = 0x00FFFFFFu;

    composite_outlined_rect(pixels, row_buf, 5, 0, 5, 5);

    CHECK(pixels[2 * 5 + 2] == 0xFFFFFFFFu);
    // Orthogonal neighbor gets subtle outline; bottom-right gets drop shadow; top-left diagonal stays clear.
    uint32_t ortho = pixels[2 * 5 + 1];
    CHECK((ortho & 0x00FFFFFFu) == 0u);
    CHECK((ortho >> 24) == 129u);
    uint32_t drop = pixels[3 * 5 + 3];
    CHECK((drop & 0x00FFFFFFu) == 0u);
    CHECK((drop >> 24) == 214u);
    CHECK(pixels[1 * 5 + 1] == 0u);
    CHECK(pixels[0] == 0u);
    CHECK(pixels[4 * 5 + 4] == 0u);

    // Corner + adjacent grayscale pixels verify 3-row streaming state matches full-buffer neighbors.
    memset(pixels, 0, sizeof(pixels));
    pixels[0 * 5 + 0] = 0x00808080u;
    pixels[0 * 5 + 1] = 0x00FFFFFFu;
    pixels[1 * 5 + 0] = 0x00404040u;
    composite_outlined_rect(pixels, row_buf, 5, 0, 5, 5);
    CHECK(pixels[0 * 5 + 1] == 0xFFFFFFFFu);
    CHECK((pixels[1 * 5 + 2] >> 24) == 214u); // drop shadow of (1, 0) = 255
    CHECK((pixels[1 * 5 + 1] >> 24) == 129u); // max(ortho=255->129, drop=128->107)

    // Partial dirty rect [4, 10) must match full-width composite inside [4, 10) and leave outside untouched.
    uint32_t full[16 * 5];
    uint32_t part[16 * 5];
    memset(full, 0, sizeof(full));
    for (size_t i = 0; i < ARRAY_LEN(part); ++i) {
        part[i] = 0x12345678u;
    }
    for (int y = 0; y < 5; ++y) {
        for (int x = 4; x < 10; ++x) {
            part[y * 16 + x] = 0u;
        }
    }
    full[2 * 16 + 6] = 0x00FFFFFFu;
    full[1 * 16 + 7] = 0x00808080u;
    part[2 * 16 + 6] = 0x00FFFFFFu;
    part[1 * 16 + 7] = 0x00808080u;

    composite_outlined_rect(full, row_buf, 16, 0, 16, 5);
    composite_outlined_rect(part, row_buf, 16, 4, 10, 5);
    for (int y = 0; y < 5; ++y) {
        for (int x = 0; x < 16; ++x) {
            if (x >= 4 && x < 10) {
                CHECK(part[y * 16 + x] == full[y * 16 + x]);
            } else {
                CHECK(part[y * 16 + x] == 0x12345678u);
            }
        }
    }

    // Invalid dimensions and NULL buffers must be no-ops; out-of-range x0/x1 clamp cleanly.
    composite_outlined_rect(NULL, row_buf, 5, 0, 5, 5);
    composite_outlined_rect(pixels, NULL, 5, 0, 5, 5);
    composite_outlined_rect(pixels, row_buf, 0, 0, 5, 5);
    composite_outlined_rect(pixels, row_buf, 5, 3, 3, 5);
    composite_outlined_rect(pixels, row_buf, 5, 4, 2, 5);
    composite_outlined_rect(pixels, row_buf, 5, 0, 5, 0);
    memset(pixels, 0, sizeof(pixels));
    pixels[2 * 5 + 2] = 0x00FFFFFFu;
    composite_outlined_rect(pixels, row_buf, 5, -2, 10, 5);
    CHECK(pixels[2 * 5 + 2] == 0xFFFFFFFFu);
}

int main(void) {
    test_opacity_step();
    test_overlay_pos();
    test_usage_pct();
    test_amd_smn_temp();
    test_format_rate();
    test_format_overlay_line();
    test_composite_outlined_text();
    puts("All unit tests passed.");
    return 0;
}
