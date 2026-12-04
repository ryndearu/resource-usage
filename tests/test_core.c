#include "metrics.h"
#include "overlay.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void test_usage_pct(void) {
    CHECK(calc_usage_pct(0, 100, 50, 200) == 50);
    CHECK(calc_usage_pct(100, 200, 200, 300) == 0);
    CHECK(calc_usage_pct(100, 200, 100, 300) == 100);
    CHECK(calc_usage_pct(100, 200, 100, 200) == 0);
    CHECK(calc_usage_pct(100, 500, 50, 400) == 0);
    CHECK(calc_usage_pct(0, 1000, 875, 2000) == 13);
}

static void test_amd_smn_temp(void) {
    // 54.0 C = 432 * 0.125 C (range_sel = 0)
    CHECK(decode_amd_smn_temp(432u << 21) == 54);
    // 49.0 C with CUR_TEMP_RANGE_SEL = 1 -> raw = (49 + 49) / 0.125 = 784
    CHECK(decode_amd_smn_temp((784u << 21) | 0x00080000u) == 49);
    // Out-of-range / uninitialized reads return -1
    CHECK(decode_amd_smn_temp(0u) == -1);
    CHECK(decode_amd_smn_temp(0xFFFFFFFFu) == -1);
}

static void test_format_rate(void) {
    wchar_t buf[32];
    format_rate_w(0, buf, 32);
    CHECK(wcscmp(buf, L"0B") == 0);
    format_rate_w(950, buf, 32);
    CHECK(wcscmp(buf, L"950B") == 0);
    format_rate_w(124 * 1024, buf, 32);
    CHECK(wcscmp(buf, L"124K") == 0);
    format_rate_w(4 * 1024 * 1024 + 512 * 1024, buf, 32);
    CHECK(wcscmp(buf, L"4.5M") == 0);
    format_rate_w(25ull * 1024 * 1024, buf, 32);
    CHECK(wcscmp(buf, L"25M") == 0);
    format_rate_w(2ull * 1024 * 1024 * 1024, buf, 32);
    CHECK(wcscmp(buf, L"2.0G") == 0);
}

static void test_format_overlay_line(void) {
    Metrics m = {
        .cpu_pct = 12,
        .cpu_temp_c = 54,
        .ram_used_mb = 6554,
        .ram_total_mb = 15667,
        .gpu_pct = 8,
        .gpu_temp_c = 49,
        .vram_used_mb = 1229,
        .vram_total_mb = 2048,
        .battery_pct = 84,
        .ac_plugged = true,
        .net_down_bps = 124 * 1024,
        .net_up_bps = 18 * 1024,
    };
    wchar_t buf[160];
    size_t len = format_overlay_line(&m, buf, 160);
    CHECK(len > 0);
    CHECK(wcscmp(buf, L"CPU 12% 54\x00B0 | RAM 6.4/15.3G | GPU 8% 49\x00B0 | VRAM 1.2/2.0G | BAT 84%+ | \x2193" L"124K \x2191" L"18K") == 0);

    // Desktop without battery, unavailable temps/GPU
    m.cpu_temp_c = -1;
    m.gpu_pct = -1;
    m.gpu_temp_c = -1;
    m.vram_used_mb = -1;
    m.battery_pct = -1;
    m.net_down_bps = 0;
    m.net_up_bps = 0;
    format_overlay_line(&m, buf, 160);
    CHECK(wcscmp(buf, L"CPU 12% --\x00B0 | RAM 6.4/15.3G | GPU --% --\x00B0 | VRAM -- | \x2193" L"0B \x2191" L"0B") == 0);
}

static void test_composite_outlined_text(void) {
    uint32_t pixels[5 * 5];
    uint8_t scratch[5 * 5];
    memset(pixels, 0, sizeof(pixels));
    // Single bright white glyph pixel at (2, 2)
    pixels[2 * 5 + 2] = 0x00FFFFFFu;

    composite_outlined_text(pixels, scratch, 5, 5, 5);

    // Center glyph stays opaque premultiplied white
    CHECK(pixels[2 * 5 + 2] == 0xFFFFFFFFu);
    // 1px neighbors become dark translucent outline (RGB == 0, A > 0)
    uint32_t nb = pixels[2 * 5 + 1];
    CHECK((nb & 0x00FFFFFFu) == 0u);
    CHECK((nb >> 24) == 219u);
    // Corners outside 1px halo stay completely transparent
    CHECK(pixels[0] == 0u);
    CHECK(pixels[4 * 5 + 4] == 0u);
}

int main(void) {
    test_usage_pct();
    test_amd_smn_temp();
    test_format_rate();
    test_format_overlay_line();
    test_composite_outlined_text();
    puts("All unit tests passed.");
    return 0;
}
