#include "collect.h"
#include <string.h>

void collector_init(Collector *c) {
    memset(c, 0, sizeof(*c));
}

void collector_sample(Collector *c, uint64_t now_ms, uint32_t mask, Metrics *out) {
    memset(out, 0, sizeof(*out));
    out->cpu_temp_c = -1;
    out->gpu_pct = -1;
    out->gpu_temp_c = -1;
    out->vram_used_mb = -1;
    out->vram_total_mb = -1;
    out->battery_pct = -1;

    if (mask & (METRIC_CPU | METRIC_RAM | METRIC_BAT)) {
        sys_collect_sample(&c->sys, mask, out);
    } else {
        c->sys.has_prev = false;
    }

    if (mask & METRIC_CPU) {
        if (!c->cpu_temp.initialized) {
            cpu_temp_init(&c->cpu_temp);
        }
        out->show_cpu_temp = c->cpu_temp.elevated;
        if (c->cpu_temp.elevated) {
            out->cpu_temp_c = cpu_temp_read(&c->cpu_temp);
        }
    }

    if (mask & (METRIC_GPU | METRIC_VRAM)) {
        if (!c->gpu.initialized) {
            gpu_collect_init(&c->gpu);
        }
        gpu_collect_sample(&c->gpu, mask, out);
    } else {
        c->gpu.has_prev_node = false;
    }

    if (mask & METRIC_NET) {
        net_collect_sample(&c->net, now_ms, out);
    } else if (c->net.iphlp_mod || c->net.has_prev) {
        net_collect_shutdown(&c->net);
    }
}

void collector_shutdown(Collector *c) {
    net_collect_shutdown(&c->net);
    gpu_collect_shutdown(&c->gpu);
    cpu_temp_shutdown(&c->cpu_temp);
}
