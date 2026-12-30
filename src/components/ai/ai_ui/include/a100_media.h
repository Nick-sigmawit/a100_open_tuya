#pragma once
#include <stdint.h>
#include <stdbool.h>

enum { MEDIA_HOME = -2, MEDIA_AVATAR = 0, MEDIA_PREVIEW, MEDIA_SHAKE, MEDIA_LISTEN, MEDIA_SPEAK, MEDIA_THINK, MEDIA_COUNT };
typedef struct {
    uint16_t width, height;
    uint32_t *pixels;
    void *animation;
} a100_media_t;

// The UI owns a consumed image until its LVGL object has been detached.
void a100_media_request(int slot, int kind);
// NULL with missing=false means the current request is still loading.
a100_media_t *a100_media_take(bool *missing);
bool a100_preview_configured(unsigned slot);
a100_media_t *a100_shake_take(unsigned *slot);
void a100_shake_sound(void);
int a100_media_next(a100_media_t *image);
void a100_media_free(a100_media_t *image);

// Read filesystem statistics off the LVGL thread, on entry and after changes.
void a100_capacity_changed(void);
void a100_capacity_request(void);
bool a100_capacity_take(uint64_t *available, uint64_t *total);

void a100_album_init(void);
bool a100_album_clear(void);
bool a100_album_hold(void);
void a100_album_resume(void);
typedef struct {
    unsigned count[2];
    uint32_t revision, removed, latest;
    bool failed;
} a100_album_state_t;

a100_album_state_t a100_album_state(void);
uint32_t a100_album_at(bool gif, unsigned index);
bool a100_album_delete(uint32_t id);
void a100_album_service(void);
a100_media_t *a100_album_load(uint32_t id);
void a100_media_init(void);
void a100_media_slot(unsigned slot, const char *json);
void a100_media_current(unsigned slot);
void a100_media_recheck_on_pair(void);
void a100_media_reset(void);
bool a100_media_purge_roles(void);
void a100_media_prepare_shutdown(const char *source);
void a100_media_prepare_restart(const char *source);
a100_media_t *a100_media_decode(uint8_t *data, unsigned size, bool validate);
