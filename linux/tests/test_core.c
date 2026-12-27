#include "core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);          \
            exit(1);                                                    \
        }                                                               \
    } while (0)

#define ARRAY_LEN(arr) (sizeof(arr) / sizeof((arr)[0]))

static void test_math_and_parsers(void) {
    CHECK(calc_usage_pct(0, 100, 50, 200) == 50);
    CHECK(calc_usage_pct(100, 200, 100, 200) == 0);
    CHECK(calc_usage_pct(0, 0, UINT64_MAX / 4, UINT64_MAX) == 75);

    uint64_t parsed = 0u;
    CHECK(parse_u64("  4294967296\n", &parsed));
    CHECK(parsed == 4294967296ULL);
    CHECK(!parse_u64("99999999999999999999999", &parsed));
    CHECK(!parse_u64("-5000", &parsed));

    CHECK(millideg_to_c(54400u) == 54);
    CHECK(millideg_to_c(54600u) == 55);
    CHECK(millideg_to_c(0u) == -1);
    CHECK(millideg_to_c(131000u) == -1);
    CHECK(millideg_to_c(UINT64_MAX) == -1);

    uint64_t idle = 0u;
    uint64_t total = 0u;
    CHECK(parse_proc_stat("cpu  100 10 40 800 50 0 0 0 99 99\ncpu0 1 2 3 4\n", &idle, &total));
    CHECK(idle == 850u);
    CHECK(total == 1000u);
    CHECK(!parse_proc_stat("cpu0 1 2 3 4\n", &idle, &total));

    uint32_t used_mb = 0u;
    uint32_t total_mb = 0u;
    CHECK(parse_proc_meminfo(
        "MemTotal:       16384000 kB\n"
        "MemFree:         2048000 kB\n"
        "MemAvailable:    9830400 kB\n",
        &used_mb, &total_mb));
    CHECK(total_mb == 16000u);
    CHECK(used_mb == 6400u);

    CHECK(parse_proc_meminfo(
        "MemTotal:       10240000 kB\n"
        "MemFree:         1024000 kB\n"
        "Buffers:         1024000 kB\n"
        "Cached:          2048000 kB\n",
        &used_mb, &total_mb));
    CHECK(total_mb == 10000u);
    CHECK(used_mb == 6000u);
}

static void test_line_formatting(void) {
    Metrics full = { 12, true, 54, 6554, 15667, 8, 49, 1229, 2048 };
    Metrics no_temp = { 12, false, -1, 6554, 15667, 8, 49, 1229, 2048 };
    Metrics missing = { 12, true, -1, 6554, 15667, -1, -1, -1, 2048 };

    const struct {
        const Metrics *metrics;
        const char    *expected;
    } cases[] = {
        { &full,    "CPU 12% 54\xC2\xB0 | GPU 8% 49\xC2\xB0 | RAM 6.4/15.3G | VRAM 1.2/2.0G" },
        { &no_temp, "CPU 12% | GPU 8% 49\xC2\xB0 | RAM 6.4/15.3G | VRAM 1.2/2.0G" },
        { &missing, "CPU 12% --\xC2\xB0 | GPU --% --\xC2\xB0 | RAM 6.4/15.3G | VRAM --" },
    };

    for (size_t i = 0u; i < ARRAY_LEN(cases); ++i) {
        char buf[96];
        size_t len = format_overlay_line(cases[i].metrics, buf, ARRAY_LEN(buf));
        CHECK(len == strlen(cases[i].expected));
        CHECK(strcmp(buf, cases[i].expected) == 0);
    }
    CHECK(measure_overlay_line_px("CPU 54\xC2\xB0") == 47);
}

static void test_damage_and_renderer(void) {
    int prev_x0 = 0;
    int prev_x1 = 464;
    uint32_t damage[4];

    calc_overlay_damage(464, 12, 464, 12, "CPU 100% | RAM 10.0/16.0G",
                        &prev_x0, &prev_x1, damage);
    CHECK(damage[0] == 0u);
    CHECK(damage[1] == 1u);
    CHECK(damage[2] == 464u);
    CHECK(damage[3] == 10u);

    int wide_x0 = prev_x0;
    int wide_x1 = prev_x1;
    calc_overlay_damage(464, 12, 464, 12, "CPU 1%", &prev_x0, &prev_x1, damage);
    CHECK(damage[0] == (uint32_t)wide_x0);
    CHECK(damage[2] == (uint32_t)(wide_x1 - wide_x0));
    CHECK(prev_x0 > wide_x0);

    calc_overlay_damage(464, 12, 200, 10, "CPU 1%", &prev_x0, &prev_x1, damage);
    CHECK(damage[0] == 0u);
    CHECK(damage[1] == 0u);
    CHECK(damage[2] == 464u);
    CHECK(damage[3] == 12u);

    uint32_t pixels[9 * 12];
    uint8_t row_buf[9];

    render_overlay_line(pixels, row_buf, 9, 9, 12, "|", 255u);
    CHECK(pixels[6 * 9 + 4] == 0xFFFFFFFFu);
    CHECK(pixels[6 * 9 + 3] == 0x81000000u);
    CHECK(pixels[6 * 9 + 5] == 0xD6000000u);
    CHECK(pixels[10 * 9 + 5] == 0xD6000000u);
    CHECK(pixels[0] == 0u);

    render_overlay_line(pixels, row_buf, 9, 9, 12, "|", OVERLAY_ALPHA);
    CHECK(pixels[6 * 9 + 4] == 0xBFBFBFBFu);
    CHECK(pixels[6 * 9 + 3] == 0x61000000u);
    CHECK(pixels[6 * 9 + 5] == 0xA0000000u);
    CHECK(pixels[10 * 9 + 5] == 0xA0000000u);
    CHECK(pixels[0] == 0u);

    render_overlay_line(NULL, row_buf, 9, 9, 12, "|", OVERLAY_ALPHA);
    render_overlay_line(pixels, row_buf, 9, -1, 12, "|", OVERLAY_ALPHA);
}

int main(void) {
    test_math_and_parsers();
    test_line_formatting();
    test_damage_and_renderer();
    puts("All unit tests passed.");
    return 0;
}
