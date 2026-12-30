#pragma once

#include "tuya_cloud_types.h"

#define A100_SLEEP_KEY "a100_sleep_v1"
void a100_ui_reset_failed(void);
void a100_ui_low_power(bool show);
typedef enum { A100_AUTH_MISSING, A100_AUTH_READY, A100_AUTH_ERROR } a100_auth_state_t;
a100_auth_state_t a100_auth_state(void);
#define A100_DISPLAY_KEY "a100_display_v1"
typedef struct {
    uint8_t brightness, animation, autoplay, seconds;
} a100_display_prefs_t;

OPERATE_RET a100_ui_init(void);
void a100_ui_message(uint32_t type, const uint8_t *data, int len);
void a100_ui_notify(const char *text);

// Safe from the button and transfer workers. The UI thread owns the timer.
void a100_idle_activity(void);
bool a100_idle_current(uint32_t generation);
