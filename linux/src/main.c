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

#define OVERLAY_POLL_MS        1000
#define OVERLAY_TIMER_SLACK_NS 200000000L // 200 ms slack coalesces wakeups for deeper C-states.
#define LINE_BUF_CAP           96

typedef enum {
    LOCK_ACQUIRED = 0,
    LOCK_ALREADY_RUNNING,
    LOCK_ERROR,
} LockResult;

static LockResult acquire_instance_lock(int *out_fd) {
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    char lock_path[256];
    if (!xdg || xdg[0] == '\0' ||
        !sys_join(lock_path, sizeof(lock_path), xdg, "/resource-usage.lock")) {
        return LOCK_ERROR;
    }

    int fd = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) {
        return LOCK_ERROR;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int err = errno;
        close(fd);
        if (err == EWOULDBLOCK || err == EAGAIN) {
            return LOCK_ALREADY_RUNNING;
        }
        return LOCK_ERROR;
    }

    *out_fd = fd;
    return LOCK_ACQUIRED;
}

static int create_signal_fd(void) {
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGUSR1);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) != 0) {
        return -1;
    }
    return signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
}

static bool set_poll_timer(int timer_fd, bool active) {
    struct itimerspec spec = { 0 };
    if (active) {
        spec.it_value.tv_sec = OVERLAY_POLL_MS / 1000;
        spec.it_value.tv_nsec = (OVERLAY_POLL_MS % 1000) * 1000000L;
        spec.it_interval = spec.it_value;
    }
    return timerfd_settime(timer_fd, 0, &spec, NULL) == 0;
}

static void sample_and_present(Collector *collector, WlOverlay *overlay,
                               char *last_line, size_t *last_len, bool force) {
    Metrics metrics;
    char line[LINE_BUF_CAP];
    collector_sample(collector, &metrics);
    size_t len = format_overlay_line(&metrics, line, sizeof(line));
    if (!force && len == *last_len && memcmp(line, last_line, len) == 0) {
        return;
    }
    if (wl_overlay_present(overlay, line)) {
        memcpy(last_line, line, len + 1u);
        *last_len = len;
    }
}

static void handle_signals(int sig_fd, int timer_fd, WlOverlay *overlay,
                           bool *timer_active, size_t *last_len, bool *running) {
    struct signalfd_siginfo info;
    while (read(sig_fd, &info, sizeof(info)) == (ssize_t)sizeof(info)) {
        if (info.ssi_signo == (uint32_t)SIGUSR1) {
            bool show_next = !overlay->visible;
            if (!show_next) {
                (void)set_poll_timer(timer_fd, false);
                *timer_active = false;
            } else {
                *last_len = 0u;
            }
            if (!wl_overlay_set_visible(overlay, show_next)) {
                *running = false;
            }
        } else {
            *running = false;
        }
    }
}

int main(void) {
    int lock_fd = -1;
    LockResult lock_result = acquire_instance_lock(&lock_fd);
    switch (lock_result) {
    case LOCK_ACQUIRED:
        break;
    case LOCK_ALREADY_RUNNING:
        return 0;
    case LOCK_ERROR:
        return 1;
    }

    int sig_fd = create_signal_fd();
    int timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    WlOverlay overlay;
    Collector collector;

    if (sig_fd < 0 || timer_fd < 0 || !wl_overlay_init(&overlay)) {
        if (timer_fd >= 0) {
            close(timer_fd);
        }
        if (sig_fd >= 0) {
            close(sig_fd);
        }
        close(lock_fd);
        return 1;
    }

    (void)prctl(PR_SET_TIMERSLACK, OVERLAY_TIMER_SLACK_NS, 0, 0, 0);

    collector_init(&collector);
    char last_line[LINE_BUF_CAP] = { 0 };
    size_t last_len = 0u;
    bool timer_active = false;
    bool running = true;

    while (running && !overlay.closed && !overlay.failed) {
        if (overlay.visible && overlay.configured && overlay.needs_redraw) {
            sample_and_present(&collector, &overlay, last_line, &last_len, true);
            if (overlay.failed || overlay.closed) {
                break;
            }
            if (!timer_active) {
                timer_active = set_poll_timer(timer_fd, true);
            }
        }

        short wl_events = 0;
        if (!wl_overlay_prepare_poll(&overlay, &wl_events)) {
            break;
        }
        if (overlay.closed || overlay.failed ||
            (overlay.visible && overlay.configured && overlay.needs_redraw)) {
            wl_overlay_cancel_poll(&overlay);
            continue;
        }

        enum { FD_WAYLAND = 0, FD_TIMER = 1, FD_SIGNAL = 2 };
        struct pollfd fds[3] = {
            [FD_WAYLAND] = { .fd = overlay.fd, .events = wl_events },
            [FD_TIMER]   = { .fd = timer_fd,   .events = POLLIN },
            [FD_SIGNAL]  = { .fd = sig_fd,     .events = POLLIN },
        };

        if (poll(fds, 3, -1) < 0) {
            wl_overlay_cancel_poll(&overlay);
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (!wl_overlay_finish_poll(&overlay, fds[FD_WAYLAND].revents)) {
            break;
        }

        if ((fds[FD_TIMER].revents & POLLIN) != 0) {
            uint64_t expirations = 0u;
            while (read(timer_fd, &expirations, sizeof(expirations)) == (ssize_t)sizeof(expirations)) {
            }
            if (overlay.visible && overlay.configured) {
                sample_and_present(&collector, &overlay, last_line, &last_len, false);
            }
        }

        if ((fds[FD_SIGNAL].revents & POLLIN) != 0) {
            handle_signals(sig_fd, timer_fd, &overlay, &timer_active, &last_len, &running);
        }
    }

    bool failed = overlay.failed;
    collector_shutdown(&collector);
    wl_overlay_shutdown(&overlay);
    close(timer_fd);
    close(sig_fd);
    close(lock_fd);

    if (failed) {
        return 1;
    }
    return 0;
}
