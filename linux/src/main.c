#define _GNU_SOURCE
#include "collect.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

#define OVERLAY_POLL_MS 1500
#define LINE_BUF_CAP    96

static bool set_poll_timer(int tfd, bool active) {
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    if (active) {
        its.it_value.tv_sec = OVERLAY_POLL_MS / 1000;
        its.it_value.tv_nsec = (OVERLAY_POLL_MS % 1000) * 1000000L;
        its.it_interval = its.it_value;
    }
    return timerfd_settime(tfd, 0, &its, NULL) == 0;
}

static void sample_and_present(Collector *col, WlOverlay *wl,
                               char *last_line, size_t *last_len, bool force) {
    Metrics m;
    char line[LINE_BUF_CAP];
    collector_sample(col, &m);
    size_t len = format_overlay_line(&m, line, sizeof(line));
    if (!force && len == *last_len && memcmp(line, last_line, len) == 0) return;
    if (wl_overlay_present(wl, line)) {
        memcpy(last_line, line, len + 1u);
        *last_len = len;
    }
}

int main(void) {
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    char lock_path[256];
    if (!xdg || !xdg[0] || !sys_join(lock_path, sizeof(lock_path), xdg, "/resource-usage.lock")) {
        return 1;
    }

    int lock_fd = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock_fd < 0) return 1;
    if (flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        close(lock_fd);
        return (errno == EWOULDBLOCK || errno == EAGAIN) ? 0 : 1;
    }

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGUSR1);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) != 0) {
        close(lock_fd);
        return 1;
    }

    int sig_fd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    int timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    WlOverlay wl;
    Collector col;
    if (sig_fd < 0 || timer_fd < 0 || !wl_overlay_init(&wl)) {
        if (timer_fd >= 0) close(timer_fd);
        if (sig_fd >= 0) close(sig_fd);
        close(lock_fd);
        return 1;
    }

    // 150 ms slack (1500 / 10) lets the kernel coalesce wakeups for deeper CPU C-states.
    (void)prctl(PR_SET_TIMERSLACK, 150000000L, 0, 0, 0);

    collector_init(&col);
    char last_line[LINE_BUF_CAP] = { 0 };
    size_t last_len = 0;
    bool timer_active = false;
    bool running = true;

    while (running && !wl.closed && !wl.failed) {
        if (wl.visible && wl.configured && wl.needs_redraw) {
            sample_and_present(&col, &wl, last_line, &last_len, true);
            if (wl.failed) break;
            if (!timer_active) timer_active = set_poll_timer(timer_fd, true);
        }

        struct pollfd fds[3] = {
            { .fd = wl.fd, .events = POLLIN, .revents = 0 },
            { .fd = timer_fd, .events = POLLIN, .revents = 0 },
            { .fd = sig_fd, .events = POLLIN, .revents = 0 },
        };
        int rc = poll(fds, 3, -1);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (fds[0].revents & POLLIN) {
            if (!wl_overlay_dispatch(&wl)) break;
        }
        if (fds[0].revents & (POLLERR | POLLHUP)) break;

        if (fds[1].revents & POLLIN) {
            uint64_t exp = 0;
            while (read(timer_fd, &exp, sizeof(exp)) == (ssize_t)sizeof(exp)) {}
            if (wl.visible && wl.configured) {
                sample_and_present(&col, &wl, last_line, &last_len, false);
            }
        }

        if (fds[2].revents & POLLIN) {
            struct signalfd_siginfo si;
            while (read(sig_fd, &si, sizeof(si)) == (ssize_t)sizeof(si)) {
                if (si.ssi_signo == (uint32_t)SIGUSR1) {
                    bool next = !wl.visible;
                    if (!next) {
                        (void)set_poll_timer(timer_fd, false);
                        timer_active = false;
                    } else {
                        last_len = 0;
                    }
                    if (!wl_overlay_set_visible(&wl, next)) running = false;
                } else {
                    running = false;
                }
            }
        }
    }

    bool failed = wl.failed;
    collector_shutdown(&col);
    wl_overlay_shutdown(&wl);
    close(timer_fd);
    close(sig_fd);
    close(lock_fd);
    return failed ? 1 : 0;
}
