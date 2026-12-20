#define _GNU_SOURCE
#include "collect.h"
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

// Minimal wlr-layer-shell-unstable-v1 (version 1) protocol definitions.
enum {
    OVERLAY_TOP_MARGIN_PX = 2,

    ZWLR_LAYER_OVERLAY = 3,
    ZWLR_ANCHOR_TOP    = 1,
    ZWLR_KB_NONE       = 0,

    OP_LAYER_SHELL_GET_SURFACE = 0,

    OP_LAYER_SET_SIZE      = 0,
    OP_LAYER_SET_ANCHOR    = 1,
    OP_LAYER_SET_EXCLUSIVE = 2,
    OP_LAYER_SET_MARGIN    = 3,
    OP_LAYER_SET_KB        = 4,
    OP_LAYER_ACK_CONFIGURE = 6,
    OP_LAYER_DESTROY       = 7,
};

typedef struct {
    void (*configure)(void *data, struct zwlr_layer_surface_v1 *surface,
                      uint32_t serial, uint32_t width, uint32_t height);
    void (*closed)(void *data, struct zwlr_layer_surface_v1 *surface);
} LayerSurfaceListener;

static const struct wl_interface zwlr_layer_surface_v1_interface;

static const struct wl_interface *layer_shell_get_surface_types[] = {
    &zwlr_layer_surface_v1_interface,
    &wl_surface_interface,
    &wl_output_interface,
    NULL,
    NULL,
};

static const struct wl_interface *layer_surface_empty_types[] = {
    NULL,
    NULL,
    NULL,
    NULL,
};

static const struct wl_message layer_shell_requests[] = {
    { "get_layer_surface", "no?ous", layer_shell_get_surface_types },
};

static const struct wl_interface zwlr_layer_shell_v1_interface = {
    "zwlr_layer_shell_v1", 1,
    1, layer_shell_requests,
    0, NULL,
};

static const struct wl_message layer_surface_requests[] = {
    { "set_size",                   "uu",   layer_surface_empty_types },
    { "set_anchor",                 "u",    layer_surface_empty_types },
    { "set_exclusive_zone",         "i",    layer_surface_empty_types },
    { "set_margin",                 "iiii", layer_surface_empty_types },
    { "set_keyboard_interactivity", "u",    layer_surface_empty_types },
    { "get_popup",                  "o",    layer_surface_empty_types },
    { "ack_configure",              "u",    layer_surface_empty_types },
    { "destroy",                    "",     layer_surface_empty_types },
};

static const struct wl_message layer_surface_events[] = {
    { "configure", "uuu", layer_surface_empty_types },
    { "closed",    "",    layer_surface_empty_types },
};

static const struct wl_interface zwlr_layer_surface_v1_interface = {
    "zwlr_layer_surface_v1", 1,
    8, layer_surface_requests,
    2, layer_surface_events,
};

static struct zwlr_layer_surface_v1 *layer_shell_get_surface(
    struct zwlr_layer_shell_v1 *shell, struct wl_surface *surface,
    uint32_t layer, const char *namespace_name) {
    struct wl_proxy *proxy = wl_proxy_marshal_flags(
        (struct wl_proxy *)shell,
        OP_LAYER_SHELL_GET_SURFACE,
        &zwlr_layer_surface_v1_interface,
        wl_proxy_get_version((struct wl_proxy *)shell),
        0u,
        NULL, surface, NULL, layer, namespace_name);
    return (struct zwlr_layer_surface_v1 *)proxy;
}

static void layer_surface_add_listener(struct zwlr_layer_surface_v1 *surface,
                                       const LayerSurfaceListener *listener, void *data) {
    wl_proxy_add_listener((struct wl_proxy *)surface, (void (**)(void))listener, data);
}

static void layer_surface_ack_configure(struct zwlr_layer_surface_v1 *surface, uint32_t serial) {
    struct wl_proxy *proxy = (struct wl_proxy *)surface;
    wl_proxy_marshal_flags(proxy, OP_LAYER_ACK_CONFIGURE, NULL,
                           wl_proxy_get_version(proxy), 0u, serial);
}

static void layer_surface_destroy(struct zwlr_layer_surface_v1 *surface) {
    struct wl_proxy *proxy = (struct wl_proxy *)surface;
    wl_proxy_marshal_flags(proxy, OP_LAYER_DESTROY, NULL,
                           wl_proxy_get_version(proxy), WL_MARSHAL_FLAG_DESTROY);
}

static int clamp_dim(uint32_t dim, int max_dim) {
    if (dim > 0u && dim < (uint32_t)max_dim) {
        return (int)dim;
    }
    return max_dim;
}

static void wl_write_err(const char *text) {
    size_t len = strlen(text);
    if (len == 0u) {
        return;
    }
    ssize_t written = write(STDERR_FILENO, text, len);
    (void)written;
}

static void wl_mark_disconnect_or_fail(WlOverlay *overlay, int err) {
    if (err == EPIPE || err == ECONNRESET) {
        overlay->closed = true;
    } else {
        overlay->failed = true;
    }
}

static void wl_record_display_error(WlOverlay *overlay) {
    int err = wl_display_get_error(overlay->display);
    if (err == 0) {
        err = errno;
    }
    wl_mark_disconnect_or_fail(overlay, err);
}

static bool wl_flush_display(WlOverlay *overlay) {
    while (wl_display_flush(overlay->display) < 0) {
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN) {
            // Socket send buffer is full; wl_overlay_prepare_poll() will poll POLLOUT.
            return true;
        }
        wl_mark_disconnect_or_fail(overlay, errno);
        return false;
    }
    return true;
}

static bool wl_configure_layer_props(WlOverlay *overlay) {
    struct wl_proxy *proxy = (struct wl_proxy *)overlay->layer_surface;
    uint32_t version = wl_proxy_get_version(proxy);

    wl_proxy_marshal_flags(proxy, OP_LAYER_SET_SIZE, NULL, version, 0u,
                           (uint32_t)OVERLAY_W, (uint32_t)OVERLAY_H);
    wl_proxy_marshal_flags(proxy, OP_LAYER_SET_ANCHOR, NULL, version, 0u,
                           (uint32_t)ZWLR_ANCHOR_TOP);
    wl_proxy_marshal_flags(proxy, OP_LAYER_SET_EXCLUSIVE, NULL, version, 0u,
                           (int32_t)0);
    wl_proxy_marshal_flags(proxy, OP_LAYER_SET_MARGIN, NULL, version, 0u,
                           (int32_t)OVERLAY_TOP_MARGIN_PX, (int32_t)0,
                           (int32_t)0, (int32_t)0);
    wl_proxy_marshal_flags(proxy, OP_LAYER_SET_KB, NULL, version, 0u,
                           (uint32_t)ZWLR_KB_NONE);
    wl_surface_commit(overlay->surface);
    return wl_flush_display(overlay);
}

static void on_registry_global(void *data, struct wl_registry *registry,
                               uint32_t name, const char *interface, uint32_t version) {
    if (version < 1u) {
        return;
    }
    WlOverlay *overlay = (WlOverlay *)data;

    if (strcmp(interface, wl_compositor_interface.name) == 0 && overlay->compositor == NULL) {
        overlay->compositor = (struct wl_compositor *)wl_registry_bind(
            registry, name, &wl_compositor_interface, 1u);
    } else if (strcmp(interface, wl_shm_interface.name) == 0 && overlay->shm == NULL) {
        overlay->shm = (struct wl_shm *)wl_registry_bind(
            registry, name, &wl_shm_interface, 1u);
    } else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0 &&
               overlay->layer_shell == NULL) {
        overlay->layer_shell = (struct zwlr_layer_shell_v1 *)wl_registry_bind(
            registry, name, &zwlr_layer_shell_v1_interface, 1u);
    }
}

static void on_registry_global_remove(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data;
    (void)registry;
    (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global        = on_registry_global,
    .global_remove = on_registry_global_remove,
};

static void on_buffer_release(void *data, struct wl_buffer *buffer) {
    WlOverlay *overlay = (WlOverlay *)data;
    for (size_t i = 0u; i < 2u; ++i) {
        if (overlay->buffers[i] == buffer) {
            overlay->buf_busy[i] = false;
        }
    }
}

static const struct wl_buffer_listener buffer_listener = {
    .release = on_buffer_release,
};

static void on_layer_configure(void *data, struct zwlr_layer_surface_v1 *surface,
                               uint32_t serial, uint32_t width, uint32_t height) {
    WlOverlay *overlay = (WlOverlay *)data;
    overlay->draw_w = clamp_dim(width, OVERLAY_W);
    overlay->draw_h = clamp_dim(height, OVERLAY_H);
    overlay->dmg_x0 = 0;
    overlay->dmg_x1 = OVERLAY_W;

    layer_surface_ack_configure(surface, serial);
    if (wl_flush_display(overlay)) {
        overlay->configured = true;
        overlay->needs_redraw = true;
    }
}

static void on_layer_closed(void *data, struct zwlr_layer_surface_v1 *surface) {
    (void)surface;
    WlOverlay *overlay = (WlOverlay *)data;
    overlay->closed = true;
}

static const LayerSurfaceListener layer_surface_listener = {
    .configure = on_layer_configure,
    .closed    = on_layer_closed,
};

static bool wl_setup_shm_buffers(WlOverlay *overlay) {
    int shm_fd = memfd_create("resource-usage", MFD_CLOEXEC);
    if (shm_fd < 0) {
        return false;
    }
    if (ftruncate(shm_fd, OVERLAY_POOL_BYTES) != 0) {
        close(shm_fd);
        return false;
    }

    void *mem = mmap(NULL, OVERLAY_POOL_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (mem == MAP_FAILED) {
        close(shm_fd);
        return false;
    }
    overlay->shm_pixels = (uint32_t *)mem;

    struct wl_shm_pool *pool = wl_shm_create_pool(overlay->shm, shm_fd, OVERLAY_POOL_BYTES);
    close(shm_fd);
    if (pool == NULL) {
        return false;
    }

    bool created = true;
    for (size_t i = 0u; i < 2u; ++i) {
        int32_t offset = (int32_t)(i * OVERLAY_SLOT_BYTES);
        overlay->buffers[i] = wl_shm_pool_create_buffer(
            pool, offset, OVERLAY_W, OVERLAY_H, OVERLAY_STRIDE, WL_SHM_FORMAT_ARGB8888);
        if (overlay->buffers[i] == NULL) {
            created = false;
            break;
        }
        wl_buffer_add_listener(overlay->buffers[i], &buffer_listener, overlay);
    }

    // The compositor retains the backing pool until all wl_buffer objects are destroyed.
    wl_shm_pool_destroy(pool);
    return created;
}

static bool wl_create_layer_surface(WlOverlay *overlay) {
    overlay->surface = wl_compositor_create_surface(overlay->compositor);
    if (overlay->surface == NULL) {
        return false;
    }

    struct wl_region *empty_region = wl_compositor_create_region(overlay->compositor);
    if (empty_region == NULL) {
        return false;
    }
    // Empty wl_region makes the surface completely click-through on KWin/wlroots.
    wl_surface_set_input_region(overlay->surface, empty_region);
    wl_region_destroy(empty_region);

    overlay->layer_surface = layer_shell_get_surface(
        overlay->layer_shell, overlay->surface, ZWLR_LAYER_OVERLAY, "resource-usage");
    if (overlay->layer_surface == NULL) {
        return false;
    }

    layer_surface_add_listener(overlay->layer_surface, &layer_surface_listener, overlay);
    return wl_configure_layer_props(overlay);
}

bool wl_overlay_init(WlOverlay *overlay) {
    memset(overlay, 0, sizeof(*overlay));
    overlay->fd = -1;

    overlay->display = wl_display_connect(NULL);
    if (overlay->display == NULL) {
        wl_write_err("Failed to connect to Wayland display.\n");
        return false;
    }

    overlay->fd = wl_display_get_fd(overlay->display);
    overlay->draw_w = OVERLAY_W;
    overlay->draw_h = OVERLAY_H;
    overlay->dmg_x1 = OVERLAY_W;
    overlay->visible = true;

    struct wl_registry *registry = wl_display_get_registry(overlay->display);
    if (registry == NULL) {
        goto fail;
    }
    wl_registry_add_listener(registry, &registry_listener, overlay);
    int synced = wl_display_roundtrip(overlay->display);
    wl_registry_destroy(registry);
    if (synced < 0) {
        goto fail;
    }

    if (overlay->compositor == NULL || overlay->shm == NULL || overlay->layer_shell == NULL) {
        wl_write_err("Compositor lacks wl_compositor/wl_shm/zwlr_layer_shell_v1.\n");
        goto fail;
    }

    if (!wl_setup_shm_buffers(overlay) || !wl_create_layer_surface(overlay)) {
        goto fail;
    }
    if (wl_display_roundtrip(overlay->display) < 0 || overlay->failed || overlay->closed) {
        goto fail;
    }
    return true;

fail:
    wl_overlay_shutdown(overlay);
    return false;
}

bool wl_overlay_prepare_poll(WlOverlay *overlay, short *events) {
    while (wl_display_prepare_read(overlay->display) != 0) {
        if (wl_display_dispatch_pending(overlay->display) < 0) {
            wl_record_display_error(overlay);
            return false;
        }
    }

    *events = POLLIN;
    while (wl_display_flush(overlay->display) < 0) {
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN) {
            *events = (short)(POLLIN | POLLOUT);
            break;
        }
        int err = errno;
        wl_display_cancel_read(overlay->display);
        wl_mark_disconnect_or_fail(overlay, err);
        return false;
    }
    return true;
}

void wl_overlay_cancel_poll(WlOverlay *overlay) {
    wl_display_cancel_read(overlay->display);
}

bool wl_overlay_finish_poll(WlOverlay *overlay, short revents) {
    if ((revents & POLLIN) != 0) {
        if (wl_display_read_events(overlay->display) < 0 ||
            wl_display_dispatch_pending(overlay->display) < 0) {
            wl_record_display_error(overlay);
            return false;
        }
    } else {
        wl_display_cancel_read(overlay->display);
    }

    if ((revents & (POLLERR | POLLHUP)) != 0) {
        overlay->closed = true;
        return false;
    }
    return !overlay->failed && !overlay->closed;
}

bool wl_overlay_set_visible(WlOverlay *overlay, bool show) {
    if (show == overlay->visible) {
        return true;
    }
    overlay->visible = show;
    overlay->configured = false;
    overlay->needs_redraw = false;

    if (!show) {
        wl_surface_attach(overlay->surface, NULL, 0, 0);
        wl_surface_commit(overlay->surface);
        return wl_flush_display(overlay);
    }
    return wl_configure_layer_props(overlay);
}

bool wl_overlay_present(WlOverlay *overlay, const char *utf8) {
    if (!overlay->visible || !overlay->configured || overlay->shm_pixels == NULL) {
        return false;
    }
    if (overlay->buf_busy[0] && overlay->buf_busy[1]) {
        return false;
    }

    size_t slot = 0u;
    if (overlay->buf_busy[0]) {
        slot = 1u;
    }

    uint32_t *dst_pixels = overlay->shm_pixels + slot * (size_t)(OVERLAY_W * OVERLAY_H);
    if (overlay->draw_w < OVERLAY_W || overlay->draw_h < OVERLAY_H) {
        memset(dst_pixels, 0, OVERLAY_SLOT_BYTES);
    }
    render_overlay_line(dst_pixels, overlay->row_buf, OVERLAY_W,
                        overlay->draw_w, overlay->draw_h, utf8, OVERLAY_ALPHA);

    int next_x0 = overlay->dmg_x0;
    int next_x1 = overlay->dmg_x1;
    uint32_t damage[4];
    calc_overlay_damage(OVERLAY_W, OVERLAY_H, overlay->draw_w, overlay->draw_h,
                        utf8, &next_x0, &next_x1, damage);

    wl_surface_attach(overlay->surface, overlay->buffers[slot], 0, 0);
    wl_surface_damage(overlay->surface, (int32_t)damage[0], (int32_t)damage[1],
                      (int32_t)damage[2], (int32_t)damage[3]);
    wl_surface_commit(overlay->surface);
    if (!wl_flush_display(overlay)) {
        return false;
    }

    overlay->dmg_x0 = next_x0;
    overlay->dmg_x1 = next_x1;
    overlay->buf_busy[slot] = true;
    overlay->needs_redraw = false;
    return true;
}

void wl_overlay_shutdown(WlOverlay *overlay) {
    if (overlay->layer_surface != NULL) {
        layer_surface_destroy(overlay->layer_surface);
        overlay->layer_surface = NULL;
    }
    if (overlay->surface != NULL) {
        wl_surface_destroy(overlay->surface);
        overlay->surface = NULL;
    }
    for (size_t i = 0u; i < 2u; ++i) {
        if (overlay->buffers[i] != NULL) {
            wl_buffer_destroy(overlay->buffers[i]);
            overlay->buffers[i] = NULL;
        }
    }
    if (overlay->layer_shell != NULL) {
        wl_proxy_destroy((struct wl_proxy *)overlay->layer_shell);
        overlay->layer_shell = NULL;
    }
    if (overlay->shm != NULL) {
        wl_shm_destroy(overlay->shm);
        overlay->shm = NULL;
    }
    if (overlay->compositor != NULL) {
        wl_compositor_destroy(overlay->compositor);
        overlay->compositor = NULL;
    }
    if (overlay->shm_pixels != NULL) {
        munmap(overlay->shm_pixels, OVERLAY_POOL_BYTES);
        overlay->shm_pixels = NULL;
    }
    if (overlay->display != NULL) {
        wl_display_disconnect(overlay->display);
        overlay->display = NULL;
    }
    overlay->fd = -1;
}
