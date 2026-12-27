#include "core.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);          \
            exit(1);                                                    \
        }                                                               \
    } while (0)

#define ARRAY_LEN(arr) (sizeof(arr) / sizeof((arr)[0]))

static void test_positioning_and_math(void) {
    CHECK(calc_top_center_x(0, 1920, 400) == 760);
    CHECK(calc_top_center_x(100, 300, 500) == 100);

    CHECK(calc_usage_pct(0, 100, 50, 200) == 50);
    CHECK(calc_usage_pct(100, 200, 100, 200) == 0);
    CHECK(calc_usage_pct(0, 0, UINT64_MAX / 4, UINT64_MAX) == 75);

    CHECK(decode_amd_smn_temp(432u << 21) == 54);
    CHECK(decode_amd_smn_temp((784u << 21) | 0x00080000u) == 49);
    CHECK(decode_amd_smn_temp(0u) == -1);
    CHECK(decode_amd_smn_temp(0xFFFFFFFFu) == -1);
}

static void test_line_formatting(void) {
    Metrics full = { 12, true, 54, 6554, 15667, 8, 49, 1229, 2048 };
    Metrics no_admin = { 12, false, -1, 6554, 15667, 8, 49, 1229, 2048 };
    Metrics missing = { 12, true, -1, 6554, 15667, -1, -1, -1, 2048 };

    const struct {
        const Metrics *metrics;
        const wchar_t *expected;
    } cases[] = {
        { &full,     L"CPU 12% 54\x00B0 | GPU 8% 49\x00B0 | RAM 6.4/15.3G | VRAM 1.2/2.0G" },
        { &no_admin, L"CPU 12% | GPU 8% 49\x00B0 | RAM 6.4/15.3G | VRAM 1.2/2.0G" },
        { &missing,  L"CPU 12% --\x00B0 | GPU --% --\x00B0 | RAM 6.4/15.3G | VRAM --" },
    };

    for (size_t i = 0u; i < ARRAY_LEN(cases); ++i) {
        wchar_t buf[96];
        size_t len = format_overlay_line(cases[i].metrics, buf, ARRAY_LEN(buf));
        CHECK(len == wcslen(cases[i].expected));
        CHECK(wcscmp(buf, cases[i].expected) == 0);
    }
}

static void test_compositor(void) {
    uint32_t pixels[25] = { 0 };
    uint8_t row_buf[5];
    pixels[12] = 0x00FFFFFFu;

    composite_outlined_text(pixels, row_buf, 5, 5, 5);
    CHECK(pixels[12] == 0xFFFFFFFFu);
    CHECK(pixels[11] == 0x81000000u);
    CHECK(pixels[18] == 0xD6000000u);
    CHECK(pixels[6] == 0u);

    composite_outlined_text(NULL, row_buf, 5, 5, 5);
    composite_outlined_text(pixels, row_buf, 5, -1, 5);
}

int main(void) {
    test_positioning_and_math();
    test_line_formatting();
    test_compositor();
    puts("All unit tests passed.");
    return 0;
}
