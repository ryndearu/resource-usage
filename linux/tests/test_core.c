#include "core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define N(a) (sizeof(a) / sizeof((a)[0]))

int main(void) {
    CHECK(calc_usage_pct(0, 100, 50, 200) == 50);
    CHECK(calc_usage_pct(100, 200, 100, 200) == 0);
    CHECK(calc_usage_pct(0, 0, UINT64_MAX / 4, UINT64_MAX) == 75);

    uint64_t u = 0;
    CHECK(parse_u64("  4294967296\n", &u) && u == 4294967296ULL);
    CHECK(!parse_u64("99999999999999999999999", &u));
    CHECK(!parse_u64("-1", &u));

    int64_t s = 0;
    CHECK(parse_i64(" -54000", &s) && s == -54000);
    CHECK(parse_i64("-9223372036854775808", &s) && s == INT64_MIN);
    CHECK(!parse_i64("9223372036854775808", &s));

    CHECK(millideg_to_c(54400) == 54 && millideg_to_c(54600) == 55);
    CHECK(millideg_to_c(0) == -1 && millideg_to_c(-5000) == -1 && millideg_to_c(131000) == -1);

    uint64_t idle = 0, total = 0;
    CHECK(parse_proc_stat("cpu  100 10 40 800 50 0 0 0 99 99\ncpu0 1 2 3 4\n", &idle, &total));
    CHECK(idle == 850 && total == 1000);
    CHECK(!parse_proc_stat("cpu0 1 2 3 4\n", &idle, &total));

    uint32_t used_mb = 0, total_mb = 0;
    CHECK(parse_proc_meminfo(
        "MemTotal:       16384000 kB\nMemFree:         2048000 kB\nMemAvailable:    9830400 kB\n",
        &used_mb, &total_mb));
    CHECK(total_mb == 16000 && used_mb == 6400);
    CHECK(parse_proc_meminfo(
        "MemTotal:       10240000 kB\nMemFree:         1024000 kB\nBuffers:         1024000 kB\nCached:          2048000 kB\n",
        &used_mb, &total_mb));
    CHECK(total_mb == 10000 && used_mb == 6000);

    Metrics full = { 12, true, 54, 6554, 15667, 8, 49, 1229, 2048 };
    Metrics no_temp = { 12, false, -1, 6554, 15667, 8, 49, 1229, 2048 };
    Metrics missing = { 12, true, -1, 6554, 15667, -1, -1, -1, 2048 };
    const struct { const Metrics *m; const char *s; } lines[] = {
        { &full,    "CPU 12% 54\xC2\xB0 | GPU 8% 49\xC2\xB0 | RAM 6.4/15.3G | VRAM 1.2/2.0G" },
        { &no_temp, "CPU 12% | GPU 8% 49\xC2\xB0 | RAM 6.4/15.3G | VRAM 1.2/2.0G" },
        { &missing, "CPU 12% --\xC2\xB0 | GPU --% --\xC2\xB0 | RAM 6.4/15.3G | VRAM --" },
    };
    for (size_t i = 0; i < N(lines); ++i) {
        char buf[96];
        CHECK(format_overlay_line(lines[i].m, buf, N(buf)) == strlen(lines[i].s));
        CHECK(strcmp(buf, lines[i].s) == 0);
    }
    CHECK(measure_overlay_line_px("CPU 54\xC2\xB0") == 47);

    uint32_t px[9 * 13];
    uint8_t rb[9];
    render_overlay_line(px, rb, 9, 9, 13, "|", 255u);
    CHECK(px[6 * 9 + 4] == 0xFFFFFFFFu && px[6 * 9 + 3] == 0x81000000u &&
          px[6 * 9 + 5] == 0xD6000000u && px[11 * 9 + 5] == 0xD6000000u && px[0] == 0u);
    render_overlay_line(px, rb, 9, 9, 13, "|", OVERLAY_ALPHA);
    CHECK(px[6 * 9 + 4] == 0xCCCCCCCCu && px[6 * 9 + 3] == 0x67000000u &&
          px[6 * 9 + 5] == 0xAB000000u && px[11 * 9 + 5] == 0xAB000000u && px[0] == 0u);
    render_overlay_line(NULL, rb, 9, 9, 13, "|", OVERLAY_ALPHA);
    render_overlay_line(px, rb, 9, -1, 13, "|", OVERLAY_ALPHA);

    puts("All unit tests passed.");
    return 0;
}
