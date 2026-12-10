#define _GNU_SOURCE
#include "collect.h"
#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define WL_DISPLAY_ID          1u
#define WL_SHM_FORMAT_ARGB8888 0u
#define ZWLR_LAYER_OVERLAY     3u
#define ZWLR_ANCHOR_TOP        1u
#define ZWLR_KB_NONE           0u

static void write_err(const char *s, size_t len) {
    if (len == 0u) return;
    ssize_t n = write(STDERR_FILENO, s, len);
    (void)n;
}

static bool wl_send_raw(WlOverlay *wl, void *data, size_t len, int pass_fd) {
    uint8_t *p = (uint8_t *)data;
    size_t sent = 0;
    while (sent < len) {
        struct iovec iov = { .iov_base = p + sent, .iov_len = len - sent };
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;

        union {
            char           buf[CMSG_SPACE(sizeof(int))];
            struct cmsghdr align;
        } ctrl;
        if (pass_fd >= 0 && sent == 0u) {
            memset(&ctrl, 0, sizeof(ctrl));
            msg.msg_control = ctrl.buf;
            msg.msg_controllen = sizeof(ctrl.buf);
            struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
            if (!cm) { wl->failed = true; return false; }
            cm->cmsg_level = SOL_SOCKET;
            cm->cmsg_type = SCM_RIGHTS;
            cm->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(cm), &pass_fd, sizeof(int));
        }

        ssize_t n = sendmsg(wl->fd, &msg, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd = { .fd = wl->fd, .events = POLLOUT, .revents = 0 };
                if (poll(&pfd, 1, 500) > 0) continue;
            }
            wl->failed = true;
            return false;
        }
        if (n == 0) { wl->failed = true; return false; }
        sent += (size_t)n;
    }
    return true;
}

static bool wl_send_words(WlOverlay *wl, uint32_t obj, uint16_t op,
                          const uint32_t *args, size_t nargs, int pass_fd) {
    if (nargs > 16u) return false;
    uint32_t pkt[18];
    uint32_t bytes = (uint32_t)((2u + nargs) * sizeof(uint32_t));
    pkt[0] = obj;
    pkt[1] = (bytes << 16) | (uint32_t)op;
    if (nargs > 0u) memcpy(&pkt[2], args, nargs * sizeof(uint32_t));
    return wl_send_raw(wl, pkt, bytes, pass_fd);
}

static size_t pack_wl_str(uint32_t *dst, size_t max_words, const char *s) {
    size_t slen = strlen(s) + 1u;
    size_t swords = (slen + 3u) / 4u;
    if (1u + swords > max_words) return 0;
    dst[0] = (uint32_t)slen;
    memset(&dst[1], 0, swords * sizeof(uint32_t));
    memcpy(&dst[1], s, slen);
    return 1u + swords;
}

static bool wl_bind_global(WlOverlay *wl, uint32_t name, const char *iface,
                           uint32_t ver, uint32_t *out_id) {
    uint32_t args[16];
    args[0] = name;
    size_t sw = pack_wl_str(&args[1], 13u, iface);
    if (sw == 0u) return false;
    uint32_t id = wl->next_id++;
    args[1u + sw] = ver;
    args[2u + sw] = id;
    *out_id = id;
    return wl_send_words(wl, wl->registry_id, 0u, args, 3u + sw, -1);
}

static bool wl_configure_layer_props(WlOverlay *wl) {
    uint32_t sz[2] = { (uint32_t)OVERLAY_W, (uint32_t)OVERLAY_H };
    uint32_t anchor = ZWLR_ANCHOR_TOP, excl = 0u, kb = ZWLR_KB_NONE;
    uint32_t margin[4] = { 0u, 0u, 0u, 0u };
    return wl_send_words(wl, wl->layer_id, 0u, sz, 2u, -1) &&
           wl_send_words(wl, wl->layer_id, 1u, &anchor, 1u, -1) &&
           wl_send_words(wl, wl->layer_id, 2u, &excl, 1u, -1) &&
           wl_send_words(wl, wl->layer_id, 3u, margin, 4u, -1) &&
           wl_send_words(wl, wl->layer_id, 4u, &kb, 1u, -1) &&
           wl_send_words(wl, wl->surf_id, 6u, NULL, 0u, -1);
}

static void wl_handle_event(WlOverlay *wl, uint32_t obj, uint16_t op,
                            const uint32_t *args, size_t nwords) {
    if (obj == WL_DISPLAY_ID) {
        if (op == 0u && nwords >= 3u) {
            uint32_t slen = args[2];
            size_t swords = ((size_t)slen + 3u) / 4u;
            write_err("wayland error: ", 15u);
            if (slen > 1u && 3u + swords <= nwords) {
                write_err((const char *)&args[3], (size_t)(slen - 1u));
            } else {
                write_err("protocol error", 14u);
            }
            write_err("\n", 1u);
            wl->failed = true;
        }
        return;
    }

    if (obj == wl->registry_id && op == 0u && nwords >= 4u) {
        uint32_t name = args[0], slen = args[1];
        size_t swords = ((size_t)slen + 3u) / 4u;
        if (slen == 0u || 2u + swords >= nwords) return;
        const char *iface = (const char *)&args[2];
        if (iface[slen - 1u] != '\0' || args[2u + swords] < 1u) return;
        if (strcmp(iface, "wl_compositor") == 0) wl->comp_name = name;
        else if (strcmp(iface, "wl_shm") == 0) wl->shm_name = name;
        else if (strcmp(iface, "zwlr_layer_shell_v1") == 0) wl->shell_name = name;
        return;
    }

    if (wl->sync_cb_id != 0u && obj == wl->sync_cb_id && op == 0u) {
        wl->sync_done = true;
        return;
    }

    if (wl->layer_id != 0u && obj == wl->layer_id) {
        if (op == 0u && nwords >= 3u) {
            uint32_t serial = args[0], w = args[1], h = args[2];
            wl->draw_w = (w > 0u && w < (uint32_t)OVERLAY_W) ? (int)w : OVERLAY_W;
            wl->draw_h = (h > 0u && h < (uint32_t)OVERLAY_H) ? (int)h : OVERLAY_H;
            if (wl_send_words(wl, wl->layer_id, 6u, &serial, 1u, -1)) {
                wl->configured = true;
                wl->needs_redraw = true;
            }
        } else if (op == 1u) {
            wl->closed = true;
        }
        return;
    }

    if (op == 0u) {
        if (wl->buf_id[0] != 0u && obj == wl->buf_id[0]) wl->buf_busy[0] = false;
        if (wl->buf_id[1] != 0u && obj == wl->buf_id[1]) wl->buf_busy[1] = false;
    }
}

static bool wl_read_events(WlOverlay *wl, bool blocking) {
    for (;;) {
        if (wl->rx_len >= sizeof(wl->rx_buf)) { wl->failed = true; return false; }
        struct iovec iov = {
            .iov_base = wl->rx_buf + wl->rx_len,
            .iov_len = sizeof(wl->rx_buf) - wl->rx_len
        };
        union {
            char           buf[CMSG_SPACE(sizeof(int) * 8)];
            struct cmsghdr align;
        } ctrl;
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = ctrl.buf;
        msg.msg_controllen = sizeof(ctrl.buf);

        ssize_t n = recvmsg(wl->fd, &msg, MSG_CMSG_CLOEXEC | (blocking ? 0 : MSG_DONTWAIT));
        if (n < 0) {
            if (errno == EINTR) continue;
            if (!blocking && (errno == EAGAIN || errno == EWOULDBLOCK)) return !wl->failed;
            wl->failed = true;
            return false;
        }
        // Close any unexpected ancillary fds sent by the compositor to prevent fd leaks.
        for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm)) {
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS &&
                cm->cmsg_len >= CMSG_LEN(0)) {
                size_t nfds = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                for (size_t i = 0; i < nfds; ++i) {
                    int rfd = -1;
                    memcpy(&rfd, CMSG_DATA(cm) + i * sizeof(int), sizeof(int));
                    if (rfd >= 0) close(rfd);
                }
            }
        }
        if (n == 0) { wl->closed = true; return false; }
        wl->rx_len += (size_t)n;

        size_t off = 0;
        while (wl->rx_len - off >= 8u) {
            uint32_t hdr[2];
            memcpy(hdr, wl->rx_buf + off, sizeof(hdr));
            size_t mlen = (size_t)(hdr[1] >> 16);
            uint16_t op = (uint16_t)(hdr[1] & 0xFFFFu);
            if (mlen < 8u || (mlen & 3u) != 0u || mlen > sizeof(wl->rx_buf)) {
                wl->failed = true;
                return false;
            }
            if (wl->rx_len - off < mlen) break;

            uint32_t words[256];
            size_t nwords = (mlen - 8u) / 4u;
            if (nwords <= 256u) {
                if (nwords > 0u) memcpy(words, wl->rx_buf + off + 8u, nwords * sizeof(uint32_t));
                wl_handle_event(wl, hdr[0], op, words, nwords);
            }
            off += mlen;
        }
        if (off > 0u) {
            if (off < wl->rx_len) memmove(wl->rx_buf, wl->rx_buf + off, wl->rx_len - off);
            wl->rx_len -= off;
        }
        if (blocking || wl->failed || wl->closed) return !wl->failed && !wl->closed;
    }
}

static int connect_wayland_socket(void) {
    const char *disp = getenv("WAYLAND_DISPLAY");
    if (!disp || !disp[0]) disp = "wayland-0";
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;

    if (disp[0] == '/') {
        if (!sys_join(addr.sun_path, sizeof(addr.sun_path), disp, "")) return -1;
    } else {
        const char *xdg = getenv("XDG_RUNTIME_DIR");
        if (!xdg || !xdg[0] || !sys_join3(addr.sun_path, sizeof(addr.sun_path), xdg, "/", disp)) {
            return -1;
        }
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0) { close(fd); return -1; }
    return fd;
}

static bool setup_shm_buffers(WlOverlay *wl) {
    int shm_fd = memfd_create("resource-usage", MFD_CLOEXEC);
    if (shm_fd < 0) return false;
    if (ftruncate(shm_fd, OVERLAY_POOL_BYTES) != 0) { close(shm_fd); return false; }
    void *mem = mmap(NULL, OVERLAY_POOL_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (mem == MAP_FAILED) { close(shm_fd); return false; }
    wl->shm_pixels = (uint32_t *)mem;

    wl->pool_id = wl->next_id++;
    uint32_t pool_args[2] = { wl->pool_id, (uint32_t)OVERLAY_POOL_BYTES };
    bool ok = wl_send_words(wl, wl->shm_id, 0u, pool_args, 2u, shm_fd);
    close(shm_fd);
    if (!ok) return false;

    for (size_t i = 0; i < 2u; ++i) {
        wl->buf_id[i] = wl->next_id++;
        uint32_t bargs[6] = {
            wl->buf_id[i], (uint32_t)(i * OVERLAY_SLOT_BYTES),
            (uint32_t)OVERLAY_W, (uint32_t)OVERLAY_H,
            (uint32_t)OVERLAY_STRIDE, WL_SHM_FORMAT_ARGB8888
        };
        if (!wl_send_words(wl, wl->pool_id, 0u, bargs, 6u, -1)) return false;
    }
    return true;
}

bool wl_overlay_init(WlOverlay *wl) {
    memset(wl, 0, sizeof(*wl));
    wl->fd = connect_wayland_socket();
    if (wl->fd < 0) { write_err("Failed to connect to Wayland display.\n", 38u); return false; }
    wl->next_id = 2u;
    wl->draw_w = OVERLAY_W;
    wl->draw_h = OVERLAY_H;
    wl->visible = true;

    wl->registry_id = wl->next_id++;
    wl->sync_cb_id = wl->next_id++;
    if (!wl_send_words(wl, WL_DISPLAY_ID, 1u, &wl->registry_id, 1u, -1) ||
        !wl_send_words(wl, WL_DISPLAY_ID, 0u, &wl->sync_cb_id, 1u, -1)) goto fail;
    while (!wl->sync_done) {
        if (!wl_read_events(wl, true)) goto fail;
    }
    if (!wl->comp_name || !wl->shm_name || !wl->shell_name) {
        write_err("Compositor lacks wl_compositor/wl_shm/zwlr_layer_shell_v1.\n", 59u);
        goto fail;
    }

    if (!wl_bind_global(wl, wl->comp_name, "wl_compositor", 1u, &wl->comp_id) ||
        !wl_bind_global(wl, wl->shm_name, "wl_shm", 1u, &wl->shm_id) ||
        !wl_bind_global(wl, wl->shell_name, "zwlr_layer_shell_v1", 1u, &wl->shell_id) ||
        !setup_shm_buffers(wl)) goto fail;

    wl->surf_id = wl->next_id++;
    uint32_t reg_id = wl->next_id++;
    if (!wl_send_words(wl, wl->comp_id, 0u, &wl->surf_id, 1u, -1) ||
        !wl_send_words(wl, wl->comp_id, 1u, &reg_id, 1u, -1) ||
        // Empty wl_region makes the surface completely click-through on KWin/wlroots.
        !wl_send_words(wl, wl->surf_id, 5u, &reg_id, 1u, -1) ||
        !wl_send_words(wl, reg_id, 0u, NULL, 0u, -1)) goto fail;

    wl->layer_id = wl->next_id++;
    uint32_t ls_args[12] = { wl->layer_id, wl->surf_id, 0u, ZWLR_LAYER_OVERLAY };
    size_t sw = pack_wl_str(&ls_args[4], 8u, "resource-usage");
    if (sw == 0u ||
        !wl_send_words(wl, wl->shell_id, 0u, ls_args, 4u + sw, -1) ||
        !wl_configure_layer_props(wl)) goto fail;
    return true;

fail:
    wl_overlay_shutdown(wl);
    return false;
}

bool wl_overlay_dispatch(WlOverlay *wl) { return wl_read_events(wl, false); }

bool wl_overlay_set_visible(WlOverlay *wl, bool show) {
    if (show == wl->visible) return true;
    wl->visible = show;
    wl->configured = false;
    wl->needs_redraw = false;
    if (!show) {
        uint32_t attach[3] = { 0u, 0u, 0u };
        return wl_send_words(wl, wl->surf_id, 1u, attach, 3u, -1) &&
               wl_send_words(wl, wl->surf_id, 6u, NULL, 0u, -1);
    }
    return wl_configure_layer_props(wl);
}

bool wl_overlay_present(WlOverlay *wl, const char *utf8) {
    if (!wl->visible || !wl->configured || !wl->shm_pixels) return false;
    size_t slot = !wl->buf_busy[0] ? 0u : (!wl->buf_busy[1] ? 1u : 2u);
    if (slot == 2u) return false;

    uint32_t *dst = wl->shm_pixels + slot * (size_t)(OVERLAY_W * OVERLAY_H);
    render_overlay_line(dst, wl->row_buf, OVERLAY_W, wl->draw_w, wl->draw_h, utf8, OVERLAY_ALPHA);

    uint32_t attach[3] = { wl->buf_id[slot], 0u, 0u };
    uint32_t damage[4] = { 0u, 0u, (uint32_t)wl->draw_w, (uint32_t)wl->draw_h };
    if (!wl_send_words(wl, wl->surf_id, 1u, attach, 3u, -1) ||
        !wl_send_words(wl, wl->surf_id, 2u, damage, 4u, -1) ||
        !wl_send_words(wl, wl->surf_id, 6u, NULL, 0u, -1)) return false;
    wl->buf_busy[slot] = true;
    wl->needs_redraw = false;
    return true;
}

void wl_overlay_shutdown(WlOverlay *wl) {
    if (wl->fd >= 0 && !wl->failed && !wl->closed) {
        if (wl->layer_id)  (void)wl_send_words(wl, wl->layer_id, 7u, NULL, 0u, -1);
        if (wl->surf_id)   (void)wl_send_words(wl, wl->surf_id, 0u, NULL, 0u, -1);
        if (wl->buf_id[0]) (void)wl_send_words(wl, wl->buf_id[0], 0u, NULL, 0u, -1);
        if (wl->buf_id[1]) (void)wl_send_words(wl, wl->buf_id[1], 0u, NULL, 0u, -1);
        if (wl->pool_id)   (void)wl_send_words(wl, wl->pool_id, 1u, NULL, 0u, -1);
    }
    if (wl->shm_pixels) { munmap(wl->shm_pixels, OVERLAY_POOL_BYTES); wl->shm_pixels = NULL; }
    if (wl->fd >= 0) { close(wl->fd); wl->fd = -1; }
}
