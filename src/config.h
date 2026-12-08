#ifndef CONFIG_H
#define CONFIG_H

#include "metrics.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

typedef struct {
    uint32_t    metric_mask;
    OpacityStep opacity;
    AlignH      align_h;
    AlignV      align_v;
} OverlayConfig;

bool exe_dir_join(wchar_t *out, size_t cap, const wchar_t *sub, const wchar_t *file);
void config_init_path(wchar_t *out, size_t cap);
void config_load(const wchar_t *path, OverlayConfig *cfg);
void config_save(const wchar_t *path, const OverlayConfig *cfg);

#endif
