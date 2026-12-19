#define _GNU_SOURCE
#include "wayland_proto.h"
#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

void wl_write_err_n(const char *text, size_t len) {
    if (len == 0u) {
        return;
    }
    ssize_t written = write(STDERR_FILENO, text, len);
    (void)written;
}

void wl_write_err(const char *text) {
    wl_write_err_n(text, strlen(text));
}

int wl_connect_socket(void) {
    const char *display = getenv("WAYLAND_DISPLAY");
    if (!display || display[0] == '\0') {
        display = "wayland-0";
    }

    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    if (display[0] == '/') {
        if (!sys_join(addr.sun_path, sizeof(addr.sun_path), display, "")) {
            return -1;
        }
    } else {
        const char *xdg = getenv("XDG_RUNTIME_DIR");
        if (!xdg || xdg[0] == '\0') {
            return -1;
        }
        if (!sys_join3(addr.sun_path, sizeof(addr.sun_path), xdg, "/", display)) {
            return -1;
        }
    }

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool wl_send_raw(WlOverlay *overlay, void *data, size_t len, int pass_fd) {
    uint8_t *bytes = (uint8_t *)data;
    size_t sent = 0u;

    while (sent < len) {
        struct iovec iov = {
            .iov_base = bytes + sent,
            .iov_len = len - sent,
        };
        struct msghdr msg = {
            .msg_iov = &iov,
            .msg_iovlen = 1,
        };
        union {
            char           buf[CMSG_SPACE(sizeof(int))];
            struct cmsghdr align;
        } ctrl;

        if (pass_fd >= 0 && sent == 0u) {
            memset(&ctrl, 0, sizeof(ctrl));
            msg.msg_control = ctrl.buf;
            msg.msg_controllen = sizeof(ctrl.buf);

            struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
            if (!cm) {
                overlay->failed = true;
                return false;
            }
            cm->cmsg_level = SOL_SOCKET;
            cm->cmsg_type = SCM_RIGHTS;
            cm->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(cm), &pass_fd, sizeof(int));
        }

        ssize_t written = sendmsg(overlay->fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd = {
                    .fd = overlay->fd,
                    .events = POLLOUT,
                    .revents = 0,
                };
                if (poll(&pfd, 1, WL_SEND_TIMEOUT_MS) > 0) {
                    continue;
                }
            }
            overlay->failed = true;
            return false;
        }
        if (written == 0) {
            overlay->failed = true;
            return false;
        }
        sent += (size_t)written;
    }
    return true;
}

void wl_pack(WlOverlay *overlay, uint32_t obj_id, uint16_t opcode,
             const uint32_t *args, size_t arg_count) {
    const size_t tx_cap = sizeof(overlay->tx_buf) / sizeof(overlay->tx_buf[0]);
    if (overlay->tx_err || arg_count > 16u || overlay->tx_len + 2u + arg_count > tx_cap) {
        overlay->tx_err = true;
        return;
    }

    uint32_t msg_bytes = (uint32_t)((2u + arg_count) * sizeof(uint32_t));
    overlay->tx_buf[overlay->tx_len] = obj_id;
    overlay->tx_len += 1u;
    overlay->tx_buf[overlay->tx_len] = (msg_bytes << 16) | (uint32_t)opcode;
    overlay->tx_len += 1u;

    if (arg_count > 0u) {
        memcpy(&overlay->tx_buf[overlay->tx_len], args, arg_count * sizeof(uint32_t));
        overlay->tx_len += arg_count;
    }
}

void wl_pack_empty(WlOverlay *overlay, uint32_t obj_id, uint16_t opcode) {
    wl_pack(overlay, obj_id, opcode, NULL, 0u);
}

void wl_pack_u32(WlOverlay *overlay, uint32_t obj_id, uint16_t opcode, uint32_t value) {
    wl_pack(overlay, obj_id, opcode, &value, 1u);
}

size_t wl_pack_string(uint32_t *dst, size_t max_words, const char *str) {
    size_t str_bytes = strlen(str) + 1u;
    size_t str_words = (str_bytes + 3u) / 4u;
    if (1u + str_words > max_words) {
        return 0u;
    }
    dst[0] = (uint32_t)str_bytes;
    memset(&dst[1], 0, str_words * sizeof(uint32_t));
    memcpy(&dst[1], str, str_bytes);
    return 1u + str_words;
}

bool wl_flush(WlOverlay *overlay, int pass_fd) {
    if (overlay->tx_err) {
        overlay->failed = true;
        return false;
    }
    size_t bytes = overlay->tx_len * sizeof(uint32_t);
    overlay->tx_len = 0u;
    return wl_send_raw(overlay, overlay->tx_buf, bytes, pass_fd);
}

static void close_ancillary_fds(struct msghdr *msg) {
    // Close any unexpected ancillary fds sent by the compositor to prevent fd leaks.
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(msg); cm != NULL; cm = CMSG_NXTHDR(msg, cm)) {
        if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS) {
            continue;
        }
        if (cm->cmsg_len < CMSG_LEN(0)) {
            continue;
        }
        size_t fd_count = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        for (size_t i = 0u; i < fd_count; ++i) {
            int received_fd = -1;
            memcpy(&received_fd, CMSG_DATA(cm) + i * sizeof(int), sizeof(int));
            if (received_fd >= 0) {
                close(received_fd);
            }
        }
    }
}

static bool parse_buffered_events(WlOverlay *overlay) {
    size_t offset = 0u;
    while (overlay->rx_len - offset >= 8u) {
        uint32_t hdr[2];
        memcpy(hdr, overlay->rx_buf + offset, sizeof(hdr));
        uint32_t obj_id = hdr[0];
        size_t msg_len = (size_t)(hdr[1] >> 16);
        uint16_t opcode = (uint16_t)(hdr[1] & 0xFFFFu);

        if (msg_len < 8u || (msg_len & 3u) != 0u || msg_len > sizeof(overlay->rx_buf)) {
            overlay->failed = true;
            return false;
        }
        if (overlay->rx_len - offset < msg_len) {
            break;
        }

        uint32_t words[WL_MAX_EVENT_WORDS];
        size_t word_count = (msg_len - 8u) / 4u;
        bool is_display_error = (obj_id == WL_DISPLAY_ID && opcode == EV_DISPLAY_ERROR);
        if (word_count <= WL_MAX_EVENT_WORDS || is_display_error) {
            size_t copy_words = word_count;
            if (copy_words > WL_MAX_EVENT_WORDS) {
                copy_words = WL_MAX_EVENT_WORDS;
            }
            if (copy_words > 0u) {
                memcpy(words, overlay->rx_buf + offset + 8u, copy_words * sizeof(uint32_t));
            }
            wl_handle_event(overlay, obj_id, opcode, words, copy_words);
        }
        offset += msg_len;
    }

    if (offset > 0u) {
        size_t remaining = overlay->rx_len - offset;
        if (remaining > 0u) {
            memmove(overlay->rx_buf, overlay->rx_buf + offset, remaining);
        }
        overlay->rx_len = remaining;
    }
    return true;
}

bool wl_read_events(WlOverlay *overlay, bool blocking) {
    int recv_flags = MSG_CMSG_CLOEXEC;
    if (!blocking) {
        recv_flags |= MSG_DONTWAIT;
    }

    for (;;) {
        if (overlay->rx_len >= sizeof(overlay->rx_buf)) {
            overlay->failed = true;
            return false;
        }

        struct iovec iov = {
            .iov_base = overlay->rx_buf + overlay->rx_len,
            .iov_len = sizeof(overlay->rx_buf) - overlay->rx_len,
        };
        union {
            char           buf[CMSG_SPACE(sizeof(int) * 8)];
            struct cmsghdr align;
        } ctrl;
        struct msghdr msg = {
            .msg_iov = &iov,
            .msg_iovlen = 1,
            .msg_control = ctrl.buf,
            .msg_controllen = sizeof(ctrl.buf),
        };

        ssize_t bytes_read = recvmsg(overlay->fd, &msg, recv_flags);
        if (bytes_read < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (!blocking && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                return !overlay->failed;
            }
            overlay->failed = true;
            return false;
        }

        close_ancillary_fds(&msg);
        if (bytes_read == 0) {
            overlay->closed = true;
            return false;
        }

        overlay->rx_len += (size_t)bytes_read;
        if (!parse_buffered_events(overlay)) {
            return false;
        }

        if (blocking || overlay->failed || overlay->closed) {
            return !overlay->failed && !overlay->closed;
        }
    }
}
