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

enum {
    WL_DISPLAY_ID          = 1, WL_SHM_FORMAT_ARGB8888 = 0,
    ZWLR_LAYER_OVERLAY     = 3, ZWLR_ANCHOR_TOP        = 1, ZWLR_KB_NONE      = 0,
    OP_DISPLAY_SYNC        = 0, OP_DISPLAY_GET_REGISTRY = 1, EV_DISPLAY_ERROR  = 0,
    OP_REGISTRY_BIND       = 0, EV_REGISTRY_GLOBAL      = 0, EV_CALLBACK_DONE  = 0,
    OP_COMP_CREATE_SURF    = 0, OP_COMP_CREATE_REGION   = 1, OP_REGION_DESTROY = 0,
    OP_SHM_CREATE_POOL     = 0, OP_POOL_CREATE_BUFFER   = 0, EV_BUF_RELEASE    = 0,
    OP_SURF_ATTACH         = 1, OP_SURF_DAMAGE          = 2,
    OP_SURF_SET_INPUT_REG  = 5, OP_SURF_COMMIT          = 6,
    OP_SHELL_GET_LAYER     = 0,
    OP_LAYER_SET_SIZE      = 0, OP_LAYER_SET_ANCHOR     = 1, OP_LAYER_SET_EXCL = 2,
    OP_LAYER_SET_MARGIN    = 3, OP_LAYER_SET_KB         = 4, OP_LAYER_ACK_CFG  = 6,
    EV_LAYER_CONFIGURE     = 0, EV_LAYER_CLOSED         = 1,
};

static void write_err_n(const char *s, size_t len) {
    if (len == 0u) return;
    ssize_t n = write(STDERR_FILENO, s, len);
    (void)n;
}

static void write_err(const char *s) { write_err_n(s, strlen(s)); }

static bool wl_send_raw(WlOverlay *wl, void *data, size_t len, int pass_fd) {
    uint8_t *p = (uint8_t *)data;
    for (size_t sent = 0; sent < len;) {
        struct iovec iov = { .iov_base = p + sent, .iov_len = len - sent };
        struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1 };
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

        ssize_t n = sendmsg(wl->fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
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

static void wl_pack(WlOverlay *wl, uint32_t obj, uint16_t op, const uint32_t *args, size_t n) {
    if (wl->tx_err || n > 16u || wl->tx_len + 2u + n > 48u) {
        wl->tx_err = true;
        return;
    }
    wl->tx_buf[wl->tx_len++] = obj;
    wl->tx_buf[wl->tx_len++] = ((uint32_t)((2u + n) * sizeof(uint32_t)) << 16) | (uint32_t)op;
    if (n > 0u) {
        memcpy(&wl->tx_buf[wl->tx_len], args, n * sizeof(uint32_t));
        wl->tx_len += n;
    }
}

static void wl_pack0(WlOverlay *wl, uint32_t obj, uint16_t op) { wl_pack(wl, obj, op, NULL, 0u); }
static void wl_pack1(WlOverlay *wl, uint32_t obj, uint16_t op, uint32_t v) { wl_pack(wl, obj, op, &v, 1u); }

static bool wl_flush(WlOverlay *wl, int pass_fd) {
    if (wl->tx_err) {
        wl->failed = true;
        return false;
    }
    size_t bytes = wl->tx_len * sizeof(uint32_t);
    wl->tx_len = 0;
    return wl_send_raw(wl, wl->tx_buf, bytes, pass_fd);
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

static void wl_pack_bind(WlOverlay *wl, uint32_t name, const char *iface,
                         uint32_t ver, uint32_t *out_id) {
    uint32_t args[16];
    args[0] = name;
    size_t sw = pack_wl_str(&args[1], 13u, iface);
    if (sw == 0u) { wl->tx_err = true; return; }
    uint32_t id = wl->next_id++;
    args[1u + sw] = ver;
    args[2u + sw] = id;
    *out_id = id;
    wl_pack(wl, wl->registry_id, OP_REGISTRY_BIND, args, 3u + sw);
}

static bool wl_configure_layer_props(WlOverlay *wl) {
    uint32_t sz[2] = { (uint32_t)OVERLAY_W, (uint32_t)OVERLAY_H };
    uint32_t margin[4] = { 2u, 0u, 0u, 0u };
    wl_pack(wl, wl->layer_id, OP_LAYER_SET_SIZE, sz, 2u);
    wl_pack1(wl, wl->layer_id, OP_LAYER_SET_ANCHOR, ZWLR_ANCHOR_TOP);
    wl_pack1(wl, wl->layer_id, OP_LAYER_SET_EXCL, 0u);
    wl_pack(wl, wl->layer_id, OP_LAYER_SET_MARGIN, margin, 4u);
    wl_pack1(wl, wl->layer_id, OP_LAYER_SET_KB, ZWLR_KB_NONE);
    wl_pack0(wl, wl->surf_id, OP_SURF_COMMIT);
    return wl_flush(wl, -1);
}

static void wl_handle_event(WlOverlay *wl, uint32_t obj, uint16_t op,
                            const uint32_t *args, size_t nwords) {
    if (obj == WL_DISPLAY_ID) {
        if (op == EV_DISPLAY_ERROR && nwords >= 3u) {
            uint32_t slen = args[2];
            size_t swords = ((size_t)slen + 3u) / 4u;
            write_err("wayland error: ");
            if (slen > 1u && 3u + swords <= nwords) {
                write_err_n((const char *)&args[3], (size_t)(slen - 1u));
            } else {
                write_err("protocol error");
            }
            write_err("\n");
            wl->failed = true;
        }
        return;
    }

    if (obj == wl->registry_id && op == EV_REGISTRY_GLOBAL && nwords >= 4u) {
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

    if (wl->sync_cb_id != 0u && obj == wl->sync_cb_id && op == EV_CALLBACK_DONE) {
        wl->sync_done = true;
        return;
    }

    if (wl->layer_id != 0u && obj == wl->layer_id) {
        if (op == EV_LAYER_CONFIGURE && nwords >= 3u) {
            uint32_t serial = args[0], w = args[1], h = args[2];
            wl->draw_w = (w > 0u && w < (uint32_t)OVERLAY_W) ? (int)w : OVERLAY_W;
            wl->draw_h = (h > 0u && h < (uint32_t)OVERLAY_H) ? (int)h : OVERLAY_H;
            wl->dmg_x0 = 0; wl->dmg_x1 = OVERLAY_W;
            wl_pack1(wl, wl->layer_id, OP_LAYER_ACK_CFG, serial);
            if (wl_flush(wl, -1)) {
                wl->configured = true;
                wl->needs_redraw = true;
            }
        } else if (op == EV_LAYER_CLOSED) {
            wl->closed = true;
        }
        return;
    }

    if (op == EV_BUF_RELEASE) {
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
        struct msghdr msg = {
            .msg_iov = &iov, .msg_iovlen = 1,
            .msg_control = ctrl.buf, .msg_controllen = sizeof(ctrl.buf),
        };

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

            uint32_t words[64];
            size_t nwords = (mlen - 8u) / 4u;
            if (nwords <= 64u || (hdr[0] == WL_DISPLAY_ID && op == EV_DISPLAY_ERROR)) {
                size_t cwords = (nwords <= 64u) ? nwords : 64u;
                if (cwords > 0u) memcpy(words, wl->rx_buf + off + 8u, cwords * sizeof(uint32_t));
                wl_handle_event(wl, hdr[0], op, words, cwords);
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
    struct sockaddr_un addr = { .sun_family = AF_UNIX };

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
    wl_pack(wl, wl->shm_id, OP_SHM_CREATE_POOL, pool_args, 2u);
    bool ok = wl_flush(wl, shm_fd);
    close(shm_fd);
    if (!ok) return false;

    for (size_t i = 0; i < 2u; ++i) {
        wl->buf_id[i] = wl->next_id++;
        uint32_t bargs[6] = {
            wl->buf_id[i], (uint32_t)(i * OVERLAY_SLOT_BYTES),
            (uint32_t)OVERLAY_W, (uint32_t)OVERLAY_H,
            (uint32_t)OVERLAY_STRIDE, WL_SHM_FORMAT_ARGB8888
        };
        wl_pack(wl, wl->pool_id, OP_POOL_CREATE_BUFFER, bargs, 6u);
    }
    return wl_flush(wl, -1);
}

bool wl_overlay_init(WlOverlay *wl) {
    memset(wl, 0, sizeof(*wl));
    wl->fd = connect_wayland_socket();
    if (wl->fd < 0) { write_err("Failed to connect to Wayland display.\n"); return false; }
    wl->next_id = 2u;
    wl->draw_w = wl->dmg_x1 = OVERLAY_W; wl->draw_h = OVERLAY_H;
    wl->visible = true;

    wl->registry_id = wl->next_id++;
    wl->sync_cb_id = wl->next_id++;
    wl_pack1(wl, WL_DISPLAY_ID, OP_DISPLAY_GET_REGISTRY, wl->registry_id);
    wl_pack1(wl, WL_DISPLAY_ID, OP_DISPLAY_SYNC, wl->sync_cb_id);
    if (!wl_flush(wl, -1)) goto fail;
    while (!wl->sync_done) {
        if (!wl_read_events(wl, true)) goto fail;
    }
    if (!wl->comp_name || !wl->shm_name || !wl->shell_name) {
        write_err("Compositor lacks wl_compositor/wl_shm/zwlr_layer_shell_v1.\n");
        goto fail;
    }

    const struct { uint32_t name; const char *iface; uint32_t *out_id; } globals[] = {
        { wl->comp_name, "wl_compositor", &wl->comp_id },
        { wl->shm_name, "wl_shm", &wl->shm_id },
        { wl->shell_name, "zwlr_layer_shell_v1", &wl->shell_id },
    };
    for (size_t i = 0; i < 3u; ++i) {
        wl_pack_bind(wl, globals[i].name, globals[i].iface, 1u, globals[i].out_id);
    }
    if (!wl_flush(wl, -1) || !setup_shm_buffers(wl)) goto fail;

    wl->surf_id = wl->next_id++;
    uint32_t reg_id = wl->next_id++;
    wl->layer_id = wl->next_id++;
    uint32_t ls_args[12] = { wl->layer_id, wl->surf_id, 0u, ZWLR_LAYER_OVERLAY };
    size_t sw = pack_wl_str(&ls_args[4], 8u, "resource-usage");
    if (sw == 0u) goto fail;
    wl_pack1(wl, wl->comp_id, OP_COMP_CREATE_SURF, wl->surf_id);
    wl_pack1(wl, wl->comp_id, OP_COMP_CREATE_REGION, reg_id);
    // Empty wl_region makes the surface completely click-through on KWin/wlroots.
    wl_pack1(wl, wl->surf_id, OP_SURF_SET_INPUT_REG, reg_id);
    wl_pack0(wl, reg_id, OP_REGION_DESTROY);
    wl_pack(wl, wl->shell_id, OP_SHELL_GET_LAYER, ls_args, 4u + sw);
    if (!wl_flush(wl, -1) || !wl_configure_layer_props(wl)) goto fail;
    return true;

fail:
    wl_overlay_shutdown(wl);
    return false;
}

bool wl_overlay_dispatch(WlOverlay *wl) { return wl_read_events(wl, false); }

bool wl_overlay_set_visible(WlOverlay *wl, bool show) {
    if (show == wl->visible) return true;
    wl->visible = show;
    wl->configured = false; wl->needs_redraw = false;
    if (!show) {
        uint32_t attach[3] = { 0u, 0u, 0u };
        wl_pack(wl, wl->surf_id, OP_SURF_ATTACH, attach, 3u);
        wl_pack0(wl, wl->surf_id, OP_SURF_COMMIT);
        return wl_flush(wl, -1);
    }
    return wl_configure_layer_props(wl);
}

bool wl_overlay_present(WlOverlay *wl, const char *utf8) {
    if (!wl->visible || !wl->configured || !wl->shm_pixels) return false;
    size_t slot = !wl->buf_busy[0] ? 0u : (!wl->buf_busy[1] ? 1u : 2u);
    if (slot == 2u) return false;

    uint32_t *dst = wl->shm_pixels + slot * (size_t)(OVERLAY_W * OVERLAY_H);
    bool shrunk = (wl->draw_w < OVERLAY_W || wl->draw_h < OVERLAY_H);
    if (shrunk) memset(dst, 0, OVERLAY_SLOT_BYTES);
    render_overlay_line(dst, wl->row_buf, OVERLAY_W, wl->draw_w, wl->draw_h, utf8, OVERLAY_ALPHA);

    int tw = measure_overlay_line_px(utf8), x0 = (wl->draw_w > tw) ? ((wl->draw_w - tw) / 2) : 0;
    int cx0 = shrunk ? 0 : ((x0 > 0) ? (x0 - 1) : 0);
    int cx1 = shrunk ? OVERLAY_W : ((x0 + tw + 1 < wl->draw_w) ? (x0 + tw + 1) : wl->draw_w);
    int dx0 = (cx0 < wl->dmg_x0) ? cx0 : wl->dmg_x0, dx1 = (cx1 > wl->dmg_x1) ? cx1 : wl->dmg_x1;
    uint32_t attach[3] = { wl->buf_id[slot], 0u, 0u };
    uint32_t damage[4] = { (uint32_t)dx0, shrunk ? 0u : 1u, (uint32_t)(dx1 - dx0),
                           (uint32_t)(shrunk ? OVERLAY_H : (OVERLAY_GLYPH_H + 2)) };
    wl_pack(wl, wl->surf_id, OP_SURF_ATTACH, attach, 3u);
    wl_pack(wl, wl->surf_id, OP_SURF_DAMAGE, damage, 4u);
    wl_pack0(wl, wl->surf_id, OP_SURF_COMMIT);
    if (!wl_flush(wl, -1)) return false;
    wl->dmg_x0 = cx0; wl->dmg_x1 = cx1; wl->buf_busy[slot] = true; wl->needs_redraw = false;
    return true;
}

void wl_overlay_shutdown(WlOverlay *wl) {
    // Closing the Wayland socket automatically destroys all client objects in the compositor.
    if (wl->shm_pixels) { munmap(wl->shm_pixels, OVERLAY_POOL_BYTES); wl->shm_pixels = NULL; }
    if (wl->fd >= 0) { close(wl->fd); wl->fd = -1; }
}
