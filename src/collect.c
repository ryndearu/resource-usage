#include "collect.h"
#include <string.h>

void collector_init(Collector *c) {
    memset(c, 0, sizeof(*c));
    cpu_temp_init(&c->cpu_temp);
    gpu_collect_init(&c->gpu);
}

void collector_sample(Collector *c, uint64_t now_ms, Metrics *out) {
    memset(out, 0, sizeof(*out));
    out->cpu_temp_c = -1;
    out->gpu_pct = -1;
    out->gpu_temp_c = -1;
    out->vram_used_mb = -1;
    out->vram_total_mb = -1;
    out->battery_pct = -1;

    sys_collect_sample(&c->sys, out);
    out->cpu_temp_c = cpu_temp_read(&c->cpu_temp);
    net_collect_sample(&c->net, now_ms, out);
    gpu_collect_sample(&c->gpu, out);
}

void collector_shutdown(Collector *c) {
    gpu_collect_shutdown(&c->gpu);
    cpu_temp_shutdown(&c->cpu_temp);
}
