#pragma once
#include <stdbool.h>
#include <stdint.h>
enum { A100_EN, A100_CN, A100_KR, A100_JP, A100_LANG_COUNT };
typedef struct {
    uint8_t language, available;
    uint8_t *data;
    unsigned size;
} a100_font_data_t;

// Nonblocking snapshot for the UI. Never run session cleanup on the LVGL thread.
bool a100_font_busy(void);
bool a100_font_request(uint8_t language);
bool a100_font_take(a100_font_data_t *out);
