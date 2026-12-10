#define _GNU_SOURCE
#include "collect.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static bool append_str(char *out, size_t *pos, size_t cap, const char *s) {
    size_t n = strlen(s);
    if (n >= cap || *pos >= cap || n > cap - 1u - *pos) return false;
    memcpy(out + *pos, s, n);
    *pos += n;
    out[*pos] = '\0';
    return true;
}

bool sys_join(char *out, size_t cap, const char *a, const char *b) {
    if (!out || cap == 0u || !a || !b) return false;
    size_t pos = 0;
    out[0] = '\0';
    return append_str(out, &pos, cap, a) && append_str(out, &pos, cap, b);
}

bool sys_join3(char *out, size_t cap, const char *a, const char *b, const char *c) {
    if (!out || cap == 0u || !a || !b || !c) return false;
    size_t pos = 0;
    out[0] = '\0';
    return append_str(out, &pos, cap, a) &&
           append_str(out, &pos, cap, b) &&
           append_str(out, &pos, cap, c);
}

int sys_open_ro(const char *path) {
    if (!path) return -1;
    int fd;
    do {
        fd = open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    return fd;
}

bool sys_read_fd(int fd, char *buf, size_t cap) {
    if (fd < 0 || !buf || cap < 2u) return false;
    ssize_t n;
    do {
        n = pread(fd, buf, cap - 1u, 0);
    } while (n < 0 && errno == EINTR);
    if (n <= 0) {
        buf[0] = '\0';
        return false;
    }
    buf[(size_t)n] = '\0';
    return true;
}

bool sys_read_path(const char *path, char *buf, size_t cap) {
    int fd = sys_open_ro(path);
    if (fd < 0) return false;
    bool ok = sys_read_fd(fd, buf, cap);
    close(fd);
    return ok;
}

bool sys_read_u64_fd(int fd, uint64_t *out) {
    char buf[64];
    return sys_read_fd(fd, buf, sizeof(buf)) && parse_u64(buf, out);
}

bool sys_read_i64_fd(int fd, int64_t *out) {
    char buf[64];
    return sys_read_fd(fd, buf, sizeof(buf)) && parse_i64(buf, out);
}

static void trim_eol(char *s) {
    size_t n = strlen(s);
    while (n > 0u && (s[n - 1u] == '\n' || s[n - 1u] == '\r' || s[n - 1u] == ' ')) {
        s[--n] = '\0';
    }
}

static int cpu_hwmon_priority(const char *name) {
    if (strcmp(name, "k10temp") == 0 || strcmp(name, "zenpower") == 0 ||
        strcmp(name, "zenpower3") == 0 || strcmp(name, "coretemp") == 0) {
        return 5;
    }
    if (strcmp(name, "cpu_thermal") == 0 || strcmp(name, "amdcpu") == 0 ||
        strcmp(name, "x86_pkg_temp") == 0) {
        return 4;
    }
    if (strcmp(name, "thinkpad") == 0 || strcmp(name, "dell_smm") == 0) return 2;
    if (strcmp(name, "acpitz") == 0) return 1;
    return 0;
}

static int temp_label_rank(const char *label) {
    if (strcmp(label, "Tdie") == 0) return 3;
    if (strcmp(label, "Tctl") == 0 || strcmp(label, "Package id 0") == 0 ||
        strcmp(label, "CPU") == 0) {
        return 2;
    }
    return 1;
}

static bool pick_hwmon_temp_path(const char *hwdir, char *best_path, size_t cap) {
    int best_rank = 0;
    for (int idx = 1; idx <= 8; ++idx) {
        char input_name[16] = "/temp0_input";
        char label_name[16] = "/temp0_label";
        input_name[5] = (char)('0' + idx);
        label_name[5] = (char)('0' + idx);

        char input_path[256];
        char val_buf[64];
        int64_t raw = 0;
        if (!sys_join(input_path, sizeof(input_path), hwdir, input_name) ||
            !sys_read_path(input_path, val_buf, sizeof(val_buf)) ||
            !parse_i64(val_buf, &raw) || millideg_to_c(raw) < 0) {
            continue;
        }

        int rank = 1;
        char label_path[256];
        char label_buf[64];
        if (sys_join(label_path, sizeof(label_path), hwdir, label_name) &&
            sys_read_path(label_path, label_buf, sizeof(label_buf))) {
            trim_eol(label_buf);
            rank = temp_label_rank(label_buf);
        }
        if (rank > best_rank) {
            best_rank = rank;
            if (!sys_join(best_path, cap, input_path, "")) return false;
        }
    }
    return best_rank > 0;
}

static int open_cpu_temp_fd(void) {
    char best_path[256] = { 0 };
    int best_prio = 0;

    DIR *dir = opendir("/sys/class/hwmon");
    if (dir) {
        struct dirent *de;
        while ((de = readdir(dir)) != NULL) {
            if (strncmp(de->d_name, "hwmon", 5) != 0) continue;
            char hwdir[256];
            char name_path[256];
            char name[64];
            if (!sys_join(hwdir, sizeof(hwdir), "/sys/class/hwmon/", de->d_name) ||
                !sys_join(name_path, sizeof(name_path), hwdir, "/name") ||
                !sys_read_path(name_path, name, sizeof(name))) {
                continue;
            }
            trim_eol(name);
            int prio = cpu_hwmon_priority(name);
            if (prio <= best_prio) continue;

            char cand[256] = { 0 };
            if (pick_hwmon_temp_path(hwdir, cand, sizeof(cand))) {
                best_prio = prio;
                memcpy(best_path, cand, sizeof(best_path));
            }
        }
        closedir(dir);
    }

    if (best_prio > 0) return sys_open_ro(best_path);

    // Fallback to x86_pkg_temp thermal zone when hwmon exposes no CPU driver.
    dir = opendir("/sys/class/thermal");
    if (!dir) return -1;
    int fd = -1;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "thermal_zone", 12) != 0) continue;
        char type_path[256];
        char temp_path[256];
        char type[64];
        if (!sys_join3(type_path, sizeof(type_path), "/sys/class/thermal/", de->d_name, "/type") ||
            !sys_read_path(type_path, type, sizeof(type))) {
            continue;
        }
        trim_eol(type);
        if (strcmp(type, "x86_pkg_temp") == 0 &&
            sys_join3(temp_path, sizeof(temp_path), "/sys/class/thermal/", de->d_name, "/temp")) {
            fd = sys_open_ro(temp_path);
            if (fd >= 0) break;
        }
    }
    closedir(dir);
    return fd;
}

void collector_init(Collector *c) {
    memset(c, 0, sizeof(*c));
    c->stat_fd = sys_open_ro("/proc/stat");
    c->meminfo_fd = sys_open_ro("/proc/meminfo");
    c->cpu_temp_fd = open_cpu_temp_fd();

    char buf[256];
    if (sys_read_fd(c->stat_fd, buf, sizeof(buf)) &&
        parse_proc_stat(buf, &c->prev_idle, &c->prev_total)) {
        c->has_prev_cpu = true;
    }
    gpu_init(&c->gpu);
}

void collector_sample(Collector *c, Metrics *m) {
    memset(m, 0, sizeof(*m));
    m->show_cpu_temp = (c->cpu_temp_fd >= 0);
    m->cpu_temp_c = -1;
    m->gpu_pct = -1;
    m->gpu_temp_c = -1;
    m->vram_used_mb = -1;
    m->vram_total_mb = -1;

    char stat_buf[256];
    uint64_t idle = 0, total = 0;
    if (sys_read_fd(c->stat_fd, stat_buf, sizeof(stat_buf)) &&
        parse_proc_stat(stat_buf, &idle, &total)) {
        if (c->has_prev_cpu) {
            m->cpu_pct = calc_usage_pct(c->prev_idle, c->prev_total, idle, total);
        }
        c->prev_idle = idle;
        c->prev_total = total;
        c->has_prev_cpu = true;
    }

    char mem_buf[512];
    if (sys_read_fd(c->meminfo_fd, mem_buf, sizeof(mem_buf))) {
        (void)parse_proc_meminfo(mem_buf, &m->ram_used_mb, &m->ram_total_mb);
    }

    int64_t temp_raw = 0;
    if (c->cpu_temp_fd >= 0 && sys_read_i64_fd(c->cpu_temp_fd, &temp_raw)) {
        m->cpu_temp_c = millideg_to_c(temp_raw);
    }

    gpu_sample(&c->gpu, m);
}

void collector_shutdown(Collector *c) {
    gpu_shutdown(&c->gpu);
    if (c->stat_fd >= 0) close(c->stat_fd);
    if (c->meminfo_fd >= 0) close(c->meminfo_fd);
    if (c->cpu_temp_fd >= 0) close(c->cpu_temp_fd);
    c->stat_fd = -1;
    c->meminfo_fd = -1;
    c->cpu_temp_fd = -1;
}
