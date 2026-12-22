#pragma once
#include "tuya_cloud_types.h"
#include "a100_role_view.h"

OPERATE_RET a100_roles_init(void);
void a100_roles_receive(unsigned dp, const char *value);
void a100_roles_action(const uint8_t *data, uint32_t len);
void a100_roles_reset(void);
