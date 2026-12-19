#define _GNU_SOURCE
#include "collect.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    char    name[15];
    uint8_t rank;
} NameRank;

// Stack-buffered getdents64 iterator avoids glibc opendir() heap allocations.
bool dir_open(DirIter *iter, const char *path) {
    if (!iter || !path) {
        return false;
    }
    iter->pos = 0u;
    iter->len = 0u;
    do {
        iter->fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    } while (iter->fd < 0 && errno == EINTR);
    return iter->fd >= 0;
}

const char *dir_next(DirIter *iter) {
    const size_t name_off = offsetof(struct dirent64, d_name);
    for (;;) {
        if (iter->pos >= iter->len) {
            ssize_t bytes_read;
            do {
                bytes_read = getdents64(iter->fd, iter->buf, sizeof(iter->buf));
            } while (bytes_read < 0 && errno == EINTR);
            if (bytes_read <= 0) {
                iter->pos = 0u;
                iter->len = 0u;
                return NULL;
            }
            iter->pos = 0u;
            iter->len = (size_t)bytes_read;
        }

        if (iter->len - iter->pos <= name_off) {
            iter->pos = iter->len;
            continue;
        }

        const uint8_t *entry = (const uint8_t *)iter->buf + iter->pos;
        uint16_t reclen = 0u;
        memcpy(&reclen, entry + offsetof(struct dirent64, d_reclen), sizeof(reclen));
        if (reclen <= name_off || reclen > iter->len - iter->pos) {
            iter->pos = iter->len;
            return NULL;
        }

        iter->pos += reclen;
        const char *name = (const char *)(entry + name_off);
        if (memchr(name, '\0', reclen - name_off) != NULL) {
            return name;
        }
    }
}

void dir_close(DirIter *iter) {
    if (iter && iter->fd >= 0) {
        close(iter->fd);
        iter->fd = -1;
    }
}

bool sys_join3(char *out, size_t cap, const char *a, const char *b, const char *c) {
    if (!out || cap == 0u || !a || !b || !c) {
        return false;
    }
    const char *parts[3] = { a, b, c };
    size_t pos = 0u;
    for (size_t i = 0u; i < 3u; ++i) {
        size_t part_len = strlen(parts[i]);
        if (part_len > cap - 1u - pos) {
            out[0] = '\0';
            return false;
        }
        memcpy(out + pos, parts[i], part_len);
        pos += part_len;
    }
    out[pos] = '\0';
    return true;
}

bool sys_join(char *out, size_t cap, const char *a, const char *b) {
    return sys_join3(out, cap, a, b, "");
}

int sys_open_ro(const char *path) {
    if (!path) {
        return -1;
    }
    int fd;
    do {
        fd = open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    return fd;
}

bool sys_read_fd(int fd, char *buf, size_t cap) {
    if (fd < 0 || !buf || cap < 2u) {
        return false;
    }
    ssize_t bytes_read;
    do {
        bytes_read = pread(fd, buf, cap - 1u, 0);
    } while (bytes_read < 0 && errno == EINTR);
    if (bytes_read <= 0) {
        buf[0] = '\0';
        return false;
    }
    buf[(size_t)bytes_read] = '\0';
    return true;
}

bool sys_read_path(const char *path, char *buf, size_t cap) {
    int fd = sys_open_ro(path);
    if (fd < 0) {
        return false;
    }
    bool ok = sys_read_fd(fd, buf, cap);
    close(fd);
    return ok;
}

bool sys_read_u64_fd(int fd, uint64_t *out) {
    char buf[64];
    if (!sys_read_fd(fd, buf, sizeof(buf))) {
        return false;
    }
    return parse_u64(buf, out);
}

static void trim_trailing_eol(char *str) {
    size_t len = strlen(str);
    while (len > 0u) {
        char last = str[len - 1u];
        if (last != '\n' && last != '\r' && last != ' ') {
            break;
        }
        len -= 1u;
        str[len] = '\0';
    }
}

static int lookup_rank(const char *name, const NameRank *table, size_t count, int fallback_rank) {
    for (size_t i = 0u; i < count; ++i) {
        if (strcmp(name, table[i].name) == 0) {
            return (int)table[i].rank;
        }
    }
    return fallback_rank;
}

static bool pick_hwmon_temp_path(const char *hwmon_dir, char *best_path, size_t cap) {
    enum {
        LABEL_RANK_DEFAULT = 1,
        LABEL_RANK_CPU = 2,
        LABEL_RANK_TDIE = 3,
    };
    static const NameRank k_labels[] = {
        { "Tdie",         LABEL_RANK_TDIE },
        { "Tctl",         LABEL_RANK_CPU },
        { "Package id 0", LABEL_RANK_CPU },
        { "CPU",          LABEL_RANK_CPU },
    };
    const size_t label_count = sizeof(k_labels) / sizeof(k_labels[0]);

    int best_rank = 0;
    for (int idx = 1; idx <= 8; ++idx) {
        char label_rel[16] = "/temp0_label";
        char input_rel[16] = "/temp0_input";
        label_rel[5] = (char)('0' + idx);
        input_rel[5] = (char)('0' + idx);

        char path[256];
        char text[64];
        int rank = LABEL_RANK_DEFAULT;
        if (sys_join(path, sizeof(path), hwmon_dir, label_rel) &&
            sys_read_path(path, text, sizeof(text))) {
            trim_trailing_eol(text);
            rank = lookup_rank(text, k_labels, label_count, LABEL_RANK_DEFAULT);
        }
        if (rank <= best_rank) {
            continue;
        }

        uint64_t raw_millideg = 0u;
        if (!sys_join(path, sizeof(path), hwmon_dir, input_rel)) {
            continue;
        }
        if (!sys_read_path(path, text, sizeof(text))) {
            continue;
        }
        if (!parse_u64(text, &raw_millideg) || millideg_to_c(raw_millideg) < 0) {
            continue;
        }

        best_rank = rank;
        if (!sys_join(best_path, cap, path, "")) {
            return false;
        }
        if (best_rank == LABEL_RANK_TDIE) {
            break;
        }
    }
    return best_rank > 0;
}

static int open_hwmon_cpu_temp_fd(void) {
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

    DirIter dir;
    if (!dir_open(&dir, "/sys/class/hwmon")) {
        return -1;
    }

    char best_path[256] = { 0 };
    int best_prio = 0;

    const char *entry_name = dir_next(&dir);
    while (entry_name != NULL) {
        if (strncmp(entry_name, "hwmon", 5) == 0) {
            char hwmon_dir[256];
            char name_path[256];
            char driver_name[64];
            if (sys_join(hwmon_dir, sizeof(hwmon_dir), "/sys/class/hwmon/", entry_name) &&
                sys_join(name_path, sizeof(name_path), hwmon_dir, "/name") &&
                sys_read_path(name_path, driver_name, sizeof(driver_name))) {
                trim_trailing_eol(driver_name);
                int prio = lookup_rank(driver_name, k_drivers, driver_count, 0);
                if (prio > best_prio) {
                    char candidate[256];
                    if (pick_hwmon_temp_path(hwmon_dir, candidate, sizeof(candidate))) {
                        best_prio = prio;
                        memcpy(best_path, candidate, sizeof(best_path));
                    }
                }
            }
        }
        entry_name = dir_next(&dir);
    }
    dir_close(&dir);

    if (best_prio > 0) {
        return sys_open_ro(best_path);
    }
    return -1;
}

static int open_thermal_zone_cpu_temp_fd(void) {
    DirIter dir;
    if (!dir_open(&dir, "/sys/class/thermal")) {
        return -1;
    }

    int fd = -1;
    const char *entry_name = dir_next(&dir);
    while (entry_name != NULL) {
        if (strncmp(entry_name, "thermal_zone", 12) == 0) {
            char path[256];
            char zone_type[64];
            if (sys_join3(path, sizeof(path), "/sys/class/thermal/", entry_name, "/type") &&
                sys_read_path(path, zone_type, sizeof(zone_type))) {
                trim_trailing_eol(zone_type);
                if (strcmp(zone_type, "x86_pkg_temp") == 0 &&
                    sys_join3(path, sizeof(path), "/sys/class/thermal/", entry_name, "/temp")) {
                    fd = sys_open_ro(path);
                    if (fd >= 0) {
                        break;
                    }
                }
            }
        }
        entry_name = dir_next(&dir);
    }

    dir_close(&dir);
    return fd;
}

static int open_cpu_temp_fd(void) {
    int fd = open_hwmon_cpu_temp_fd();
    if (fd >= 0) {
        return fd;
    }
    // Fallback to x86_pkg_temp thermal zone when hwmon exposes no CPU driver.
    return open_thermal_zone_cpu_temp_fd();
}

void collector_init(Collector *collector) {
    memset(collector, 0, sizeof(*collector));
    collector->stat_fd = sys_open_ro("/proc/stat");
    collector->meminfo_fd = sys_open_ro("/proc/meminfo");
    collector->cpu_temp_fd = open_cpu_temp_fd();

    char stat_buf[256];
    if (sys_read_fd(collector->stat_fd, stat_buf, sizeof(stat_buf)) &&
        parse_proc_stat(stat_buf, &collector->prev_idle, &collector->prev_total)) {
        collector->has_prev_cpu = true;
    }
    gpu_init(&collector->gpu);
}

void collector_sample(Collector *collector, Metrics *metrics) {
    *metrics = (Metrics){
        .show_cpu_temp = (collector->cpu_temp_fd >= 0),
        .cpu_temp_c = -1,
        .gpu_pct = -1,
        .gpu_temp_c = -1,
        .vram_used_mb = -1,
        .vram_total_mb = -1,
    };

    char stat_buf[256];
    uint64_t idle = 0u;
    uint64_t total = 0u;
    if (sys_read_fd(collector->stat_fd, stat_buf, sizeof(stat_buf)) &&
        parse_proc_stat(stat_buf, &idle, &total)) {
        if (collector->has_prev_cpu) {
            metrics->cpu_pct = calc_usage_pct(collector->prev_idle, collector->prev_total,
                                              idle, total);
        }
        collector->prev_idle = idle;
        collector->prev_total = total;
        collector->has_prev_cpu = true;
    }

    char mem_buf[256];
    if (sys_read_fd(collector->meminfo_fd, mem_buf, sizeof(mem_buf))) {
        (void)parse_proc_meminfo(mem_buf, &metrics->ram_used_mb, &metrics->ram_total_mb);
    }

    uint64_t temp_raw = 0u;
    if (collector->cpu_temp_fd >= 0 && sys_read_u64_fd(collector->cpu_temp_fd, &temp_raw)) {
        metrics->cpu_temp_c = millideg_to_c(temp_raw);
    }

    gpu_sample(&collector->gpu, metrics);
}

void collector_shutdown(Collector *collector) {
    gpu_shutdown(&collector->gpu);
    if (collector->stat_fd >= 0) {
        close(collector->stat_fd);
    }
    if (collector->meminfo_fd >= 0) {
        close(collector->meminfo_fd);
    }
    if (collector->cpu_temp_fd >= 0) {
        close(collector->cpu_temp_fd);
    }
    collector->stat_fd = -1;
    collector->meminfo_fd = -1;
    collector->cpu_temp_fd = -1;
}
