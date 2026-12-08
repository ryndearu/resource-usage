#include "core.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define N(a) (sizeof(a) / sizeof((a)[0]))

int main(void) {
    CHECK(calc_top_center_x(0, 1920, 400) == 760);
    CHECK(calc_top_center_x(100, 300, 500) == 100);

    CHECK(calc_usage_pct(0, 100, 50, 200) == 50);
    CHECK(calc_usage_pct(100, 200, 100, 200) == 0);
    CHECK(calc_usage_pct(0, 0, UINT64_MAX / 4, UINT64_MAX) == 75);

    CHECK(decode_amd_smn_temp(432u << 21) == 54);
    CHECK(decode_amd_smn_temp((784u << 21) | 0x00080000u) == 49);
    CHECK(decode_amd_smn_temp(0u) == -1 && decode_amd_smn_temp(0xFFFFFFFFu) == -1);

    Metrics full = { 12, true, 54, 6554, 15667, 8, 49, 1229, 2048 };
    Metrics no_admin = { 12, false, -1, 6554, 15667, 8, 49, 1229, 2048 };
    Metrics missing = { 12, true, -1, 6554, 15667, -1, -1, -1, 2048 };
    const struct { const Metrics *m; const wchar_t *w; } lines[] = {
        { &full, L"CPU 12% 54\x00B0 | GPU 8% 49\x00B0 | RAM 6.4/15.3G | VRAM 1.2/2.0G" },
        { &no_admin, L"CPU 12% | GPU 8% 49\x00B0 | RAM 6.4/15.3G | VRAM 1.2/2.0G" },
        { &missing, L"CPU 12% --\x00B0 | GPU --% --\x00B0 | RAM 6.4/15.3G | VRAM --" },
    };
    for (size_t i = 0; i < N(lines); ++i) {
        wchar_t buf[96];
        CHECK(format_overlay_line(lines[i].m, buf, N(buf)) == wcslen(lines[i].w));
        CHECK(wcscmp(buf, lines[i].w) == 0);
    }

    uint32_t px[25] = { 0 };
    uint8_t rb[5];
    px[12] = 0x00FFFFFFu;
    composite_outlined_text(px, rb, 5, 5, 5);
    CHECK(px[12] == 0xFFFFFFFFu && px[11] == 0x81000000u && px[18] == 0xD6000000u && px[6] == 0u);
    composite_outlined_text(NULL, rb, 5, 5, 5);
    composite_outlined_text(px, rb, 5, -1, 5);

    puts("All unit tests passed.");
    return 0;
}
