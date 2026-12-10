#define _GNU_SOURCE
#include "collect.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

// Stack-buffered getdents64 iterator avoids glibc opendir() heap allocations.
bool dir_open(DirIter *it, const char *path) {
    if (!it || !path) return false;
    it->pos = 0;
    it->len = 0;
    do {
        it->fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    } while (it->fd < 0 && errno == EINTR);
    return it->fd >= 0;
}

const char *dir_next(DirIter *it) {
    const size_t name_off = offsetof(struct dirent64, d_name);
    for (;;) {
        if (it->pos >= it->len) {
            ssize_t n;
            do {
                n = getdents64(it->fd, it->buf, sizeof(it->buf));
            } while (n < 0 && errno == EINTR);
            if (n <= 0) {
                it->pos = 0;
                it->len = 0;
                return NULL;
            }
            it->pos = 0;
            it->len = (size_t)n;
        }
        if (it->len - it->pos <= name_off) {
            it->pos = it->len;
            continue;
        }
        const uint8_t *entry = (const uint8_t *)it->buf + it->pos;
        uint16_t reclen = 0;
        memcpy(&reclen, entry + offsetof(struct dirent64, d_reclen), sizeof(reclen));
        if (reclen <= name_off || reclen > it->len - it->pos) {
            it->pos = it->len;
            return NULL;
        }
        it->pos += reclen;
        const char *name = (const char *)(entry + name_off);
        if (memchr(name, '\0', reclen - name_off)) return name;
    }
}

void dir_close(DirIter *it) {
    if (it && it->fd >= 0) {
        close(it->fd);
        it->fd = -1;
    }
}

bool sys_join3(char *out, size_t cap, const char *a, const char *b, const char *c) {
    if (!out || cap == 0u || !a || !b || !c) return false;
    const char *parts[3] = { a, b, c };
    size_t pos = 0;
    for (size_t i = 0; i < 3u; ++i) {
        size_t n = strlen(parts[i]);
        if (n > cap - 1u - pos) {
            out[0] = '\0';
            return false;
        }
        memcpy(out + pos, parts[i], n);
        pos += n;
    }
    out[pos] = '\0';
    return true;
}

bool sys_join(char *out, size_t cap, const char *a, const char *b) {
    return sys_join3(out, cap, a, b, "");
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

static void trim_eol(char *s) {
    size_t n = strlen(s);
    while (n > 0u && (s[n - 1u] == '\n' || s[n - 1u] == '\r' || s[n - 1u] == ' ')) {
        s[--n] = '\0';
    }
}

typedef struct {
    char    name[13];
    uint8_t rank;
} NameRank;

static int lookup_rank(const char *s, const NameRank *tbl, size_t n, int def) {
    for (size_t i = 0; i < n; ++i) {
        if (strcmp(s, tbl[i].name) == 0) return (int)tbl[i].rank;
    }
    return def;
}

static bool pick_hwmon_temp_path(const char *hwdir, char *best_path, size_t cap) {
    static const NameRank k_labels[] = {
        { "Tdie", 3 }, { "Tctl", 2 }, { "Package id 0", 2 }, { "CPU", 2 },
    };
    int best_rank = 0;
    for (int idx = 1; idx <= 8; ++idx) {
        char rel[16] = "/temp0_label";
        rel[5] = (char)('0' + idx);

        char path[256], buf[64];
        int rank = 1;
        if (sys_join(path, sizeof(path), hwdir, rel) &&
            sys_read_path(path, buf, sizeof(buf))) {
            trim_eol(buf);
            rank = lookup_rank(buf, k_labels, sizeof(k_labels) / sizeof(k_labels[0]), 1);
        }
        if (rank <= best_rank) continue;

        uint64_t raw = 0;
        memcpy(rel + 7, "input", 5);
        if (!sys_join(path, sizeof(path), hwdir, rel) ||
            !sys_read_path(path, buf, sizeof(buf)) ||
            !parse_u64(buf, &raw) || millideg_to_c(raw) < 0) {
            continue;
        }
        best_rank = rank;
        if (!sys_join(best_path, cap, path, "")) return false;
        if (best_rank == 3) break;
    }
    return best_rank > 0;
}

static int open_cpu_temp_fd(void) {
    static const NameRank k_drivers[] = {
        { "k10temp", 5 },     { "zenpower", 5 }, { "zenpower3", 5 }, { "coretemp", 5 },
        { "cpu_thermal", 4 }, { "amdcpu", 4 },   { "x86_pkg_temp", 4 },
        { "thinkpad", 2 },    { "dell_smm", 2 }, { "acpitz", 1 },
    };
    char best_path[256] = { 0 };
    int best_prio = 0;

    DirIter dir;
    if (dir_open(&dir, "/sys/class/hwmon")) {
        const char *dname;
        while ((dname = dir_next(&dir)) != NULL) {
            if (strncmp(dname, "hwmon", 5) != 0) continue;
            char hwdir[256], path[256], name[64];
            if (!sys_join(hwdir, sizeof(hwdir), "/sys/class/hwmon/", dname) ||
                !sys_join(path, sizeof(path), hwdir, "/name") ||
                !sys_read_path(path, name, sizeof(name))) {
                continue;
            }
            trim_eol(name);
            int prio = lookup_rank(name, k_drivers, sizeof(k_drivers) / sizeof(k_drivers[0]), 0);
            if (prio <= best_prio) continue;
            if (pick_hwmon_temp_path(hwdir, path, sizeof(path))) {
                best_prio = prio;
                memcpy(best_path, path, sizeof(best_path));
            }
        }
        dir_close(&dir);
    }

    if (best_prio > 0) return sys_open_ro(best_path);

    // Fallback to x86_pkg_temp thermal zone when hwmon exposes no CPU driver.
    if (!dir_open(&dir, "/sys/class/thermal")) return -1;
    int fd = -1;
    const char *dname;
    while ((dname = dir_next(&dir)) != NULL) {
        if (strncmp(dname, "thermal_zone", 12) != 0) continue;
        char path[256], type[64];
        if (!sys_join3(path, sizeof(path), "/sys/class/thermal/", dname, "/type") ||
            !sys_read_path(path, type, sizeof(type))) {
            continue;
        }
        trim_eol(type);
        if (strcmp(type, "x86_pkg_temp") == 0 &&
            sys_join3(path, sizeof(path), "/sys/class/thermal/", dname, "/temp")) {
            fd = sys_open_ro(path);
            if (fd >= 0) break;
        }
    }
    dir_close(&dir);
    return fd;
}

void collector_init(Collector *c) {
    memset(c, 0, sizeof(*c));
    c->stat_fd = sys_open_ro("/proc/stat");
    c->meminfo_fd = sys_open_ro("/proc/meminfo");
    c->cpu_temp_fd = open_cpu_temp_fd();

    char buf[128];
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

    char stat_buf[128];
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

    char mem_buf[256];
    if (sys_read_fd(c->meminfo_fd, mem_buf, sizeof(mem_buf))) {
        (void)parse_proc_meminfo(mem_buf, &m->ram_used_mb, &m->ram_total_mb);
    }

    uint64_t temp_raw = 0;
    if (c->cpu_temp_fd >= 0 && sys_read_u64_fd(c->cpu_temp_fd, &temp_raw)) {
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
