#ifndef LINUX_WAYLAND_PROTO_H
#define LINUX_WAYLAND_PROTO_H

#include "collect.h"

// Wayland core (wayland.xml) and wlr-layer-shell-unstable-v1.xml protocol constants/opcodes.
enum {
    WL_DISPLAY_ID           = 1,
    WL_SHM_FORMAT_ARGB8888  = 0,
    WL_SEND_TIMEOUT_MS      = 500,
    WL_MAX_EVENT_WORDS      = 64,
    OVERLAY_TOP_MARGIN_PX   = 2,

    ZWLR_LAYER_OVERLAY      = 3,
    ZWLR_ANCHOR_TOP         = 1,
    ZWLR_KB_NONE            = 0,

    OP_DISPLAY_SYNC         = 0,
    OP_DISPLAY_GET_REGISTRY = 1,
    EV_DISPLAY_ERROR        = 0,

    OP_REGISTRY_BIND        = 0,
    EV_REGISTRY_GLOBAL      = 0,
    EV_CALLBACK_DONE        = 0,

    OP_COMP_CREATE_SURF     = 0,
    OP_COMP_CREATE_REGION   = 1,
    OP_REGION_DESTROY       = 0,

    OP_SHM_CREATE_POOL      = 0,
    OP_POOL_CREATE_BUFFER   = 0,
    EV_BUF_RELEASE          = 0,

    OP_SURF_ATTACH          = 1,
    OP_SURF_DAMAGE          = 2,
    OP_SURF_SET_INPUT_REG   = 5,
    OP_SURF_COMMIT          = 6,

    OP_SHELL_GET_LAYER      = 0,
    OP_LAYER_SET_SIZE       = 0,
    OP_LAYER_SET_ANCHOR     = 1,
    OP_LAYER_SET_EXCL       = 2,
    OP_LAYER_SET_MARGIN     = 3,
    OP_LAYER_SET_KB         = 4,
    OP_LAYER_ACK_CFG        = 6,
    EV_LAYER_CONFIGURE      = 0,
    EV_LAYER_CLOSED         = 1,
};

void wl_write_err_n(const char *text, size_t len);
void wl_write_err(const char *text);

int wl_connect_socket(void);
void wl_pack(WlOverlay *overlay, uint32_t obj_id, uint16_t opcode,
             const uint32_t *args, size_t arg_count);
void wl_pack_empty(WlOverlay *overlay, uint32_t obj_id, uint16_t opcode);
void wl_pack_u32(WlOverlay *overlay, uint32_t obj_id, uint16_t opcode, uint32_t value);
size_t wl_pack_string(uint32_t *dst, size_t max_words, const char *str);
bool wl_flush(WlOverlay *overlay, int pass_fd);
bool wl_read_events(WlOverlay *overlay, bool blocking);

void wl_handle_event(WlOverlay *overlay, uint32_t obj_id, uint16_t opcode,
                     const uint32_t *args, size_t word_count);

#endif
