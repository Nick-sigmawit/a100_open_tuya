#pragma once

#include "tuya_cloud_types.h"

OPERATE_RET a100_keys_init(void);
void a100_exit_chat(void);
void a100_finish_shutdown(void);
void a100_clear_pairing(void);
void a100_system_reset(void);
bool a100_system_resetting(void);

void a100_auto_sleep(uint32_t generation);
