#pragma once

#include <stdbool.h>
#include "tuya_iot.h"
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
void a100_flush_volume(bool force);
#endif
#include "tuya_iot_dp.h"

OPERATE_RET app_dp_init(void);
OPERATE_RET app_dp_set_volume(int volume);
void app_dp_receive(const dp_obj_recv_t *msg);
void app_dp_connected(tuya_iot_client_t *client);
void app_dp_refresh_power_ui(void);
void app_dp_power_update(int percent, int charge);
