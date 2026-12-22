/* Commands execute on the dedicated font worker. */
#pragma once
#include <stdbool.h>
const char *a100_font_import_command(const char *command, const char *payload, char answer[65]);
bool a100_font_import_active(void);

/* Recover an interrupted directory switch before creating/loading font resources. */
bool a100_font_import_recover(void);
bool a100_remove_legacy_storage(void);

#include <stdint.h>
#define A100_STORAGE_FONTS "/font"
bool a100_storage_is_ready(void);
int a100_storage_capacity(uint64_t *available, uint64_t *total);
void a100_font_uart_init(bool mounted);
bool a100_font_block_import(bool block);
