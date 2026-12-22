#pragma once
#include <stdint.h>

// Shared by the device picker and the role worker. No cloud IDs in UI messages.
enum { A100_ROLE_COUNT = 4, A100_ROLE_NONE = 0xff };
enum { ROLE_READY, ROLE_SWITCHING, ROLE_FAILED, ROLE_OFFLINE, ROLE_CHAT, ROLE_SAVING, ROLE_SYNCING, ROLE_SUCCESS };
typedef struct {
    uint32_t revision;
    uint8_t slot;
} a100_role_pick_t;

typedef struct {
    uint32_t revision;
    char names[A100_ROLE_COUNT][97];
    uint8_t occupied;
    uint8_t current;
    uint8_t status;
} a100_role_view_t;
