#define _GNU_SOURCE
#include "wayland_proto.h"
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static void wl_pack_bind(WlOverlay *overlay, uint32_t global_name, const char *interface_name,
                         uint32_t version, uint32_t *out_id) {
    uint32_t args[16];
    args[0] = global_name;

    size_t str_words = wl_pack_string(&args[1], 13u, interface_name);
    if (str_words == 0u) {
        overlay->tx_err = true;
        return;
    }

    uint32_t new_id = overlay->next_id;
    overlay->next_id += 1u;
    args[1u + str_words] = version;
    args[2u + str_words] = new_id;
    *out_id = new_id;

    wl_pack(overlay, overlay->registry_id, OP_REGISTRY_BIND, args, 3u + str_words);
}

static bool wl_configure_layer_props(WlOverlay *overlay) {
    uint32_t size_args[2] = { (uint32_t)OVERLAY_W, (uint32_t)OVERLAY_H };
    uint32_t margin_args[4] = { OVERLAY_TOP_MARGIN_PX, 0u, 0u, 0u };

    wl_pack(overlay, overlay->layer_id, OP_LAYER_SET_SIZE, size_args, 2u);
    wl_pack_u32(overlay, overlay->layer_id, OP_LAYER_SET_ANCHOR, ZWLR_ANCHOR_TOP);
    wl_pack_u32(overlay, overlay->layer_id, OP_LAYER_SET_EXCL, 0u);
    wl_pack(overlay, overlay->layer_id, OP_LAYER_SET_MARGIN, margin_args, 4u);
    wl_pack_u32(overlay, overlay->layer_id, OP_LAYER_SET_KB, ZWLR_KB_NONE);
    wl_pack_empty(overlay, overlay->surf_id, OP_SURF_COMMIT);
    return wl_flush(overlay, -1);
}

static void handle_display_error(WlOverlay *overlay, const uint32_t *args, size_t word_count) {
    if (word_count < 3u) {
        return;
    }
    uint32_t str_bytes = args[2];
    size_t str_words = ((size_t)str_bytes + 3u) / 4u;

    wl_write_err("wayland error: ");
    if (str_bytes > 1u && 3u + str_words <= word_count) {
        wl_write_err_n((const char *)&args[3], (size_t)(str_bytes - 1u));
    } else {
        wl_write_err("protocol error");
    }
    wl_write_err("\n");
    overlay->failed = true;
}

static void handle_registry_global(WlOverlay *overlay, const uint32_t *args, size_t word_count) {
    if (word_count < 4u) {
        return;
    }
    uint32_t global_name = args[0];
    uint32_t str_bytes = args[1];
    size_t str_words = ((size_t)str_bytes + 3u) / 4u;
    if (str_bytes == 0u || 2u + str_words >= word_count) {
        return;
    }

    const char *interface_name = (const char *)&args[2];
    uint32_t version = args[2u + str_words];
    if (interface_name[str_bytes - 1u] != '\0' || version < 1u) {
        return;
    }

    if (strcmp(interface_name, "wl_compositor") == 0) {
        overlay->comp_name = global_name;
    } else if (strcmp(interface_name, "wl_shm") == 0) {
        overlay->shm_name = global_name;
    } else if (strcmp(interface_name, "zwlr_layer_shell_v1") == 0) {
        overlay->shell_name = global_name;
    }
}

static void handle_layer_configure(WlOverlay *overlay, const uint32_t *args, size_t word_count) {
    if (word_count < 3u) {
        return;
    }
    uint32_t serial = args[0];
    uint32_t width = args[1];
    uint32_t height = args[2];

    if (width > 0u && width < (uint32_t)OVERLAY_W) {
        overlay->draw_w = (int)width;
    } else {
        overlay->draw_w = OVERLAY_W;
    }
    if (height > 0u && height < (uint32_t)OVERLAY_H) {
        overlay->draw_h = (int)height;
    } else {
        overlay->draw_h = OVERLAY_H;
    }

    overlay->dmg_x0 = 0;
    overlay->dmg_x1 = OVERLAY_W;

    wl_pack_u32(overlay, overlay->layer_id, OP_LAYER_ACK_CFG, serial);
    if (wl_flush(overlay, -1)) {
        overlay->configured = true;
        overlay->needs_redraw = true;
    }
}

void wl_handle_event(WlOverlay *overlay, uint32_t obj_id, uint16_t opcode,
                     const uint32_t *args, size_t word_count) {
    if (obj_id == WL_DISPLAY_ID) {
        if (opcode == EV_DISPLAY_ERROR) {
            handle_display_error(overlay, args, word_count);
        }
        return;
    }

    if (obj_id == overlay->registry_id && opcode == EV_REGISTRY_GLOBAL) {
        handle_registry_global(overlay, args, word_count);
        return;
    }

    if (overlay->sync_cb_id != 0u && obj_id == overlay->sync_cb_id && opcode == EV_CALLBACK_DONE) {
        overlay->sync_done = true;
        return;
    }

    if (overlay->layer_id != 0u && obj_id == overlay->layer_id) {
        if (opcode == EV_LAYER_CONFIGURE) {
            handle_layer_configure(overlay, args, word_count);
        } else if (opcode == EV_LAYER_CLOSED) {
            overlay->closed = true;
        }
        return;
    }

    if (opcode == EV_BUF_RELEASE) {
        if (overlay->buf_id[0] != 0u && obj_id == overlay->buf_id[0]) {
            overlay->buf_busy[0] = false;
        }
        if (overlay->buf_id[1] != 0u && obj_id == overlay->buf_id[1]) {
            overlay->buf_busy[1] = false;
        }
    }
}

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

    overlay->pool_id = overlay->next_id;
    overlay->next_id += 1u;
    uint32_t pool_args[2] = { overlay->pool_id, (uint32_t)OVERLAY_POOL_BYTES };
    wl_pack(overlay, overlay->shm_id, OP_SHM_CREATE_POOL, pool_args, 2u);

    bool flushed = wl_flush(overlay, shm_fd);
    close(shm_fd);
    if (!flushed) {
        return false;
    }

    for (size_t i = 0u; i < 2u; ++i) {
        overlay->buf_id[i] = overlay->next_id;
        overlay->next_id += 1u;
        uint32_t buf_args[6] = {
            overlay->buf_id[i],
            (uint32_t)(i * OVERLAY_SLOT_BYTES),
            OVERLAY_W,
            OVERLAY_H,
            OVERLAY_STRIDE,
            WL_SHM_FORMAT_ARGB8888,
        };
        wl_pack(overlay, overlay->pool_id, OP_POOL_CREATE_BUFFER, buf_args, 6u);
    }
    return wl_flush(overlay, -1);
}

static bool wl_create_layer_surface(WlOverlay *overlay) {
    overlay->surf_id = overlay->next_id;
    overlay->next_id += 1u;
    uint32_t region_id = overlay->next_id;
    overlay->next_id += 1u;
    overlay->layer_id = overlay->next_id;
    overlay->next_id += 1u;

    uint32_t layer_args[12] = {
        overlay->layer_id,
        overlay->surf_id,
        0u,
        ZWLR_LAYER_OVERLAY,
    };
    size_t str_words = wl_pack_string(&layer_args[4], 8u, "resource-usage");
    if (str_words == 0u) {
        return false;
    }

    wl_pack_u32(overlay, overlay->comp_id, OP_COMP_CREATE_SURF, overlay->surf_id);
    wl_pack_u32(overlay, overlay->comp_id, OP_COMP_CREATE_REGION, region_id);
    // Empty wl_region makes the surface completely click-through on KWin/wlroots.
    wl_pack_u32(overlay, overlay->surf_id, OP_SURF_SET_INPUT_REG, region_id);
    wl_pack_empty(overlay, region_id, OP_REGION_DESTROY);
    wl_pack(overlay, overlay->shell_id, OP_SHELL_GET_LAYER, layer_args, 4u + str_words);

    if (!wl_flush(overlay, -1)) {
        return false;
    }
    return wl_configure_layer_props(overlay);
}

bool wl_overlay_init(WlOverlay *overlay) {
    memset(overlay, 0, sizeof(*overlay));
    overlay->fd = wl_connect_socket();
    if (overlay->fd < 0) {
        wl_write_err("Failed to connect to Wayland display.\n");
        return false;
    }

    overlay->next_id = 2u;
    overlay->draw_w = OVERLAY_W;
    overlay->draw_h = OVERLAY_H;
    overlay->dmg_x1 = OVERLAY_W;
    overlay->visible = true;

    overlay->registry_id = overlay->next_id;
    overlay->next_id += 1u;
    overlay->sync_cb_id = overlay->next_id;
    overlay->next_id += 1u;

    wl_pack_u32(overlay, WL_DISPLAY_ID, OP_DISPLAY_GET_REGISTRY, overlay->registry_id);
    wl_pack_u32(overlay, WL_DISPLAY_ID, OP_DISPLAY_SYNC, overlay->sync_cb_id);
    if (!wl_flush(overlay, -1)) {
        goto fail;
    }

    while (!overlay->sync_done) {
        if (!wl_read_events(overlay, true)) {
            goto fail;
        }
    }

    if (overlay->comp_name == 0u || overlay->shm_name == 0u || overlay->shell_name == 0u) {
        wl_write_err("Compositor lacks wl_compositor/wl_shm/zwlr_layer_shell_v1.\n");
        goto fail;
    }

    wl_pack_bind(overlay, overlay->comp_name, "wl_compositor", 1u, &overlay->comp_id);
    wl_pack_bind(overlay, overlay->shm_name, "wl_shm", 1u, &overlay->shm_id);
    wl_pack_bind(overlay, overlay->shell_name, "zwlr_layer_shell_v1", 1u, &overlay->shell_id);
    if (!wl_flush(overlay, -1)) {
        goto fail;
    }
    if (!wl_setup_shm_buffers(overlay)) {
        goto fail;
    }
    if (!wl_create_layer_surface(overlay)) {
        goto fail;
    }
    return true;

fail:
    wl_overlay_shutdown(overlay);
    return false;
}

bool wl_overlay_dispatch(WlOverlay *overlay) {
    return wl_read_events(overlay, false);
}

bool wl_overlay_set_visible(WlOverlay *overlay, bool show) {
    if (show == overlay->visible) {
        return true;
    }
    overlay->visible = show;
    overlay->configured = false;
    overlay->needs_redraw = false;

    if (!show) {
        uint32_t attach_null[3] = { 0u, 0u, 0u };
        wl_pack(overlay, overlay->surf_id, OP_SURF_ATTACH, attach_null, 3u);
        wl_pack_empty(overlay, overlay->surf_id, OP_SURF_COMMIT);
        return wl_flush(overlay, -1);
    }
    return wl_configure_layer_props(overlay);
}

bool wl_overlay_present(WlOverlay *overlay, const char *utf8) {
    if (!overlay->visible || !overlay->configured || !overlay->shm_pixels) {
        return false;
    }

    size_t slot;
    if (!overlay->buf_busy[0]) {
        slot = 0u;
    } else if (!overlay->buf_busy[1]) {
        slot = 1u;
    } else {
        return false;
    }

    uint32_t *dst_pixels = overlay->shm_pixels + slot * (size_t)(OVERLAY_W * OVERLAY_H);
    if (overlay->draw_w < OVERLAY_W || overlay->draw_h < OVERLAY_H) {
        memset(dst_pixels, 0, OVERLAY_SLOT_BYTES);
    }
    render_overlay_line(dst_pixels, overlay->row_buf, OVERLAY_W,
                        overlay->draw_w, overlay->draw_h, utf8, OVERLAY_ALPHA);

    int next_x0 = overlay->dmg_x0;
    int next_x1 = overlay->dmg_x1;
    uint32_t attach_args[3] = { overlay->buf_id[slot], 0u, 0u };
    uint32_t damage_args[4];
    calc_overlay_damage(OVERLAY_W, OVERLAY_H, overlay->draw_w, overlay->draw_h,
                        utf8, &next_x0, &next_x1, damage_args);

    wl_pack(overlay, overlay->surf_id, OP_SURF_ATTACH, attach_args, 3u);
    wl_pack(overlay, overlay->surf_id, OP_SURF_DAMAGE, damage_args, 4u);
    wl_pack_empty(overlay, overlay->surf_id, OP_SURF_COMMIT);
    if (!wl_flush(overlay, -1)) {
        return false;
    }

    overlay->dmg_x0 = next_x0;
    overlay->dmg_x1 = next_x1;
    overlay->buf_busy[slot] = true;
    overlay->needs_redraw = false;
    return true;
}

void wl_overlay_shutdown(WlOverlay *overlay) {
    // Closing the Wayland socket automatically destroys all client objects in the compositor.
    if (overlay->shm_pixels != NULL) {
        munmap(overlay->shm_pixels, OVERLAY_POOL_BYTES);
        overlay->shm_pixels = NULL;
    }
    if (overlay->fd >= 0) {
        close(overlay->fd);
        overlay->fd = -1;
    }
}
