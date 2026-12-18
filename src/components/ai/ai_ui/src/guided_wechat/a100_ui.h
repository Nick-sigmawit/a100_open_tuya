#pragma once

#include "tuya_cloud_types.h"

#define A100_DISPLAY_KEY "a100_display_v1"
typedef struct {
    uint8_t brightness, animation, autoplay, seconds;
} a100_display_prefs_t;

OPERATE_RET a100_ui_init(void);
void a100_ui_message(uint32_t type, const uint8_t *data, int len);
void a100_ui_notify(const char *text);
