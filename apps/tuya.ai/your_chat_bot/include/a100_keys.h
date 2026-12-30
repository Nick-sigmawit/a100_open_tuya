#pragma once

#include "tuya_cloud_types.h"

OPERATE_RET a100_keys_init(void);
void a100_exit_chat(void);
void a100_start_chat(void);
void a100_finish_shutdown(void);
void a100_clear_pairing(void);
bool a100_pairing_only(void);
void a100_pairing_finish(void);
void a100_pairing_poll(void);
void a100_system_reset(void);
bool a100_system_resetting(void);
bool a100_identity_ready(void);
void a100_check_auth_kv(const char *stage);
bool a100_power_pause(void);
void a100_power_resume(void);
void a100_low_shutdown(void);
bool a100_low_confirm(void);
bool a100_low_discharging(void);
bool a100_low_storage_hold(bool hold);

void a100_auto_sleep(uint32_t generation);
