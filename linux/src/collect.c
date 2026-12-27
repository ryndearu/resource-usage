#define _GNU_SOURCE
#include "collect.h"
#include <libproc2/meminfo.h>
#include <libproc2/stat.h>
#include <sensors/sensors.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char    name[15];
    uint8_t rank;
} NameRank;

bool sys_join(char *out, size_t cap, const char *a, const char *b) {
    if (out == NULL || cap == 0u || a == NULL || b == NULL) {
        return false;
    }
    size_t len_a = strlen(a);
    size_t len_b = strlen(b);
    if (len_a >= cap || len_b > cap - 1u - len_a) {
        out[0] = '\0';
        return false;
    }
    memcpy(out, a, len_a);
    memcpy(out + len_a, b, len_b);
    out[len_a + len_b] = '\0';
    return true;
}

static int lookup_rank(const char *name, const NameRank *table, size_t count, int fallback_rank) {
    for (size_t i = 0u; i < count; ++i) {
        if (strcmp(name, table[i].name) == 0) {
            return (int)table[i].rank;
        }
    }
    return fallback_rank;
}

static int16_t clamp_temp_double(double raw_c) {
    // Reject NaN and out-of-range readings via negated range check.
    if (!(raw_c >= 0.5 && raw_c <= 130.4)) {
        return -1;
    }
    return (int16_t)(raw_c + 0.5);
}

int16_t read_sensor_temp_c(const SensorHandle *sensor) {
    if (sensor->chip == NULL || sensor->subfeature_nr < 0) {
        return -1;
    }
    double raw_c = 0.0;
    if (sensors_get_value(sensor->chip, sensor->subfeature_nr, &raw_c) != 0) {
        return -1;
    }
    return clamp_temp_double(raw_c);
}

bool pick_chip_temp_subfeature(const sensors_chip_name *chip, int *out_subfeature) {
    enum { LABEL_RANK_DEFAULT = 1, LABEL_RANK_CPU = 2, LABEL_RANK_TDIE = 3 };
    static const NameRank k_labels[] = {
        { "Tdie",         LABEL_RANK_TDIE },
        { "Tctl",         LABEL_RANK_CPU },
        { "Package id 0", LABEL_RANK_CPU },
        { "CPU",          LABEL_RANK_CPU },
    };
    const size_t label_count = sizeof(k_labels) / sizeof(k_labels[0]);

    int best_rank = 0;
    int best_nr = -1;
    int feat_nr = 0;
    const sensors_feature *feat = NULL;
    while ((feat = sensors_get_features(chip, &feat_nr)) != NULL) {
        if (feat->type != SENSORS_FEATURE_TEMP) {
            continue;
        }
        const sensors_subfeature *sub =
            sensors_get_subfeature(chip, feat, SENSORS_SUBFEATURE_TEMP_INPUT);
        if (sub == NULL) {
            continue;
        }

        int rank = LABEL_RANK_DEFAULT;
        char *label = sensors_get_label(chip, feat);
        if (label != NULL) {
            rank = lookup_rank(label, k_labels, label_count, LABEL_RANK_DEFAULT);
            free(label);
        }
        if (rank <= best_rank) {
            continue;
        }

        double sample_c = 0.0;
        if (sensors_get_value(chip, sub->number, &sample_c) != 0 ||
            clamp_temp_double(sample_c) < 0) {
            continue;
        }

        best_rank = rank;
        best_nr = sub->number;
        if (best_rank == LABEL_RANK_TDIE) {
            break;
        }
    }

    if (best_rank <= 0) {
        return false;
    }
    *out_subfeature = best_nr;
    return true;
}

static void find_cpu_temp_sensor(SensorHandle *out) {
    static const NameRank k_drivers[] = {
        { "k10temp",      5 },
        { "zenpower",     5 },
        { "zenpower3",    5 },
        { "coretemp",     5 },
        { "cpu_thermal",  4 },
        { "amdcpu",       4 },
        { "x86_pkg_temp", 4 },
        { "thinkpad",     2 },
        { "dell_smm",     2 },
        { "acpitz",       1 },
    };
    const size_t driver_count = sizeof(k_drivers) / sizeof(k_drivers[0]);

    int best_prio = 0;
    int chip_nr = 0;
    const sensors_chip_name *chip = NULL;
    while ((chip = sensors_get_detected_chips(NULL, &chip_nr)) != NULL) {
        if (chip->prefix == NULL) {
            continue;
        }
        int prio = lookup_rank(chip->prefix, k_drivers, driver_count, 0);
        if (prio <= best_prio) {
            continue;
        }
        int sub_nr = -1;
        if (pick_chip_temp_subfeature(chip, &sub_nr)) {
            best_prio = prio;
            out->chip = chip;
            out->subfeature_nr = sub_nr;
        }
    }
}

static bool sample_cpu_ticks(struct stat_info *stat_info, uint64_t *idle, uint64_t *total) {
    if (stat_info == NULL) {
        return false;
    }
    enum stat_item items[2] = { STAT_TIC_SUM_IDLE, STAT_TIC_SUM_TOTAL };
    struct stat_stack *stack = procps_stat_select(stat_info, items, 2);
    if (stack == NULL) {
        return false;
    }
    *idle = (uint64_t)stack->head[0].result.ull_int;
    *total = (uint64_t)stack->head[1].result.ull_int;
    return true;
}

static void sample_ram_mb(struct meminfo_info *mem_info,
                          uint32_t *used_mb, uint32_t *total_mb) {
    if (mem_info == NULL) {
        return;
    }
    enum meminfo_item items[2] = { MEMINFO_MEM_USED, MEMINFO_MEM_TOTAL };
    struct meminfo_stack *stack = procps_meminfo_select(mem_info, items, 2);
    if (stack == NULL) {
        return;
    }
    *used_mb = kb_to_mb((uint64_t)stack->head[0].result.ul_int);
    *total_mb = kb_to_mb((uint64_t)stack->head[1].result.ul_int);
}

void collector_init(Collector *collector) {
    memset(collector, 0, sizeof(*collector));
    collector->cpu_temp_sensor.subfeature_nr = -1;

    if (procps_stat_new(&collector->stat_info) == 0 &&
        sample_cpu_ticks(collector->stat_info, &collector->prev_idle, &collector->prev_total)) {
        collector->has_prev_cpu = true;
    }
    (void)procps_meminfo_new(&collector->mem_info);

    if (sensors_init(NULL) == 0) {
        collector->sensors_ready = true;
        find_cpu_temp_sensor(&collector->cpu_temp_sensor);
    }
    gpu_init(&collector->gpu, collector->sensors_ready);
}

void collector_sample(Collector *collector, Metrics *metrics) {
    *metrics = (Metrics){
        .show_cpu_temp = (collector->cpu_temp_sensor.chip != NULL),
        .cpu_temp_c = -1, .gpu_pct = -1, .gpu_temp_c = -1,
        .vram_used_mb = -1, .vram_total_mb = -1,
    };

    uint64_t idle = 0u;
    uint64_t total = 0u;
    if (sample_cpu_ticks(collector->stat_info, &idle, &total)) {
        if (collector->has_prev_cpu) {
            metrics->cpu_pct = calc_usage_pct(collector->prev_idle, collector->prev_total,
                                              idle, total);
        }
        collector->prev_idle = idle;
        collector->prev_total = total;
        collector->has_prev_cpu = true;
    }

    sample_ram_mb(collector->mem_info, &metrics->ram_used_mb, &metrics->ram_total_mb);
    metrics->cpu_temp_c = read_sensor_temp_c(&collector->cpu_temp_sensor);
    gpu_sample(&collector->gpu, metrics);
}

void collector_shutdown(Collector *collector) {
    gpu_shutdown(&collector->gpu);
    collector->cpu_temp_sensor = (SensorHandle){ .chip = NULL, .subfeature_nr = -1 };
    if (collector->sensors_ready) {
        sensors_cleanup();
        collector->sensors_ready = false;
    }
    if (collector->mem_info != NULL) {
        (void)procps_meminfo_unref(&collector->mem_info);
    }
    if (collector->stat_info != NULL) {
        (void)procps_stat_unref(&collector->stat_info);
    }
}
