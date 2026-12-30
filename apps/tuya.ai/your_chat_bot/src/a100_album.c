#include "tuya_cloud_types.h"
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
#include "tal_api.h"
#include "tkl_fs.h"
#include "bk_filesystem.h"
#include "tuya_file_storage_dld.h"
#include "a100_media.h"
#include "a100_ui.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#define ALBUM_DIR "/a100_album"
#define STAGING ALBUM_DIR "/incoming.tmp"
#define CURRENT ALBUM_DIR "/home.bin"
#define PHOTO_LIMIT (5u * 1024 * 1024)

typedef struct {
    uint32_t magic, length, hash;
    char name[256];
} photo_header_t;

static TUYA_FILE sink;
static photo_header_t incoming;
static bool reject_batch;
static uint32_t capacity;

static uint32_t photo_hash(uint32_t h, const uint8_t *data, unsigned n)
{
    while (n--) h = (h ^ *data++) * 16777619u;
    return h;
}

static bool photo_header(TUYA_FILE f, photo_header_t *h)
{
    return tkl_fread(h, sizeof(*h), f) == sizeof(*h) && h->magic == 0x31435041 &&
           h->length > 4 && h->length <= PHOTO_LIMIT && !h->name[sizeof(h->name)-1];
}

// Both boot restore and pre-commit validation read back the actual bytes on Flash.
static a100_media_t *read_photo(const char *path, bool validate)
{
    TUYA_FILE f = tkl_fopen(path, "rb");
    if (!f) return NULL;
    photo_header_t h;
    uint8_t *bytes = NULL;
    unsigned offset = 0;
    if (photo_header(f, &h) && tkl_fgetsize(path) == sizeof(h) + h.length) {
        bytes = tal_psram_malloc(h.length);
        while (bytes && offset < h.length) {
            unsigned n = h.length - offset;
            int got = tkl_fread(bytes + offset, n > 4096 ? 4096 : n, f);
            if (got <= 0) break;
            offset += got;
        }
    }
    tkl_fclose(f);
    if (!bytes || offset != h.length || photo_hash(2166136261u, bytes, offset) != h.hash ||
        !((bytes[0] == 0xff && bytes[1] == 0xd8) || (bytes[0] == 137 && !memcmp(bytes+1, "PNG", 3)) ||
          (offset >= 14 && (!memcmp(bytes, "GIF89a", 6) || !memcmp(bytes, "GIF87a", 6))))) {
        if (bytes) tal_psram_free(bytes);
        return NULL;
    }
    bool jpeg = bytes[0] == 0xff;
    a100_media_t *image = a100_media_decode(bytes, offset, validate);
    if (validate && image && !image->animation) {
        // Sample only at import. Report aggregate values, never image bytes or filenames.
        unsigned samples = 0, chroma = 0, luma = 0, alpha = 0;
        for (unsigned i = 0; i < (unsigned)image->width * image->height; i += 17) {
            uint32_t pixel = image->pixels[i];
            unsigned r = (pixel >> 16) & 255, g = (pixel >> 8) & 255, b = pixel & 255;
            unsigned high = r > g ? r : g, low = r < g ? r : g;
            chroma += (b > high ? b : high) - (b < low ? b : low);
            luma += (77 * r + 150 * g + 29 * b) >> 8;
            alpha += pixel >> 24;
            ++samples;
        }
        if (samples) PR_NOTICE("A100 album color fmt=%s chroma=%u luma=%u alpha=%u",
                               jpeg ? "JPEG" : "PNG", chroma / samples, luma / samples, alpha / samples);
    }
    return image;
}

// Even IDs are stills, odd IDs are GIFs. ID 2 is the original 08-1 home.bin.
// The directory itself is the durable index. Only complete, renamed files count.
#define ALBUM_MAX 1024
static MUTEX_HANDLE album_lock, album_io;
static bool album_closed, batch_active;
static uint32_t *entries;
static uint32_t serial = 1, removal;
static a100_album_state_t state;

static void photo_path(uint32_t id, char path[48])
{
    if (id == 2) strcpy(path, CURRENT);
    else snprintf(path, 48, ALBUM_DIR "/%08x.bin", (unsigned)id);
}

static unsigned base_index(bool gif)
{
    return gif ? state.count[0] : 0;
}

static void index_add(uint32_t id)
{
    unsigned group = id & 1;
    unsigned end = state.count[0] + state.count[1];
    unsigned at = base_index(group) + state.count[group];
    while (at > base_index(group) && entries[at - 1] > id) --at;
    memmove(entries + at + 1, entries + at, (end - at) * sizeof(*entries));
    entries[at] = id;
    state.count[group]++;
    if ((id >> 1) > serial) serial = id >> 1;
}

static bool scan_album(void)
{
    TUYA_DIR dir;
    TUYA_FILEINFO info;
    if (tkl_dir_open(ALBUM_DIR, &dir)) return false;
    while (!tkl_dir_read(dir, &info)) {
        const char *name = NULL;
        if (tkl_dir_name(info, &name) || !name) continue;
        uint32_t id = 2;
        if (strcmp(name, "home.bin")) {
            if (strlen(name) != 12 || strcmp(name + 8, ".bin")) continue;
            id = strtoul(name, NULL, 16);
            if (id < 4 || id > 0x7fffffff) continue;
        }
        char path[48];
        photo_path(id, path);
        if (strcmp(name, path + sizeof(ALBUM_DIR))) continue;
        if ((id >> 1) > serial) serial = id >> 1;
        TUYA_FILE f = tkl_fopen(path, "rb");
        if (!f) continue;
        photo_header_t h;
        bool valid = photo_header(f, &h) && tkl_fgetsize(path) == sizeof(h) + h.length;
        tkl_fclose(f);
        if (!valid) continue;
        if (state.count[0] + state.count[1] == ALBUM_MAX) {
            tkl_dir_close(dir);
            return false;
        }
        index_add(id);
    }
    tkl_dir_close(dir);
    return true;
}

a100_album_state_t a100_album_state(void)
{
    a100_album_state_t result = {0};
    if (!album_lock) return result;
    tal_mutex_lock(album_lock);
    result = state;
    tal_mutex_unlock(album_lock);
    return result;
}

uint32_t a100_album_at(bool gif, unsigned index)
{
    if (!album_lock) return 0;
    tal_mutex_lock(album_lock);
    uint32_t id = index < state.count[gif] ? entries[base_index(gif) + index] : 0;
    tal_mutex_unlock(album_lock);
    return id;
}

a100_media_t *a100_album_load(uint32_t id)
{
    if (id < 2) return NULL;
    char path[48];
    photo_path(id, path);
    if (!album_io) return NULL;
    tal_mutex_lock(album_io);
    a100_media_t *image = album_closed ? NULL : read_photo(path, false);
    tal_mutex_unlock(album_io);
    return image;
}

bool a100_album_delete(uint32_t id)
{
    if (!album_lock || !id) return false;
    tal_mutex_lock(album_lock);
    bool ok = false;
    for (unsigned i = 0; !album_closed && !removal && i < state.count[0] + state.count[1]; ++i) {
        if (entries[i] == id) {
            removal = id;
            ok = true;
            break;
        }
    }
    tal_mutex_unlock(album_lock);
    return ok;
}

// Only the reader runs deletion. Never unlink a path supplied by the panel.
void a100_album_service(void)
{
    if (!album_lock) return;
    tal_mutex_lock(album_lock);
    uint32_t id = removal;
    tal_mutex_unlock(album_lock);
    if (!id) return;
    char path[48];
    photo_path(id, path);
    tal_mutex_lock(album_io);
    if (album_closed) { tal_mutex_unlock(album_io); return; }
    bool ok = tkl_fs_remove(path) == 0;
    tal_mutex_lock(album_lock);
    unsigned count = state.count[0] + state.count[1];
    for (unsigned i = 0; ok && i < count; ++i) {
        if (entries[i] != id) continue;
        memmove(entries + i, entries + i + 1, (count - i - 1) * sizeof(*entries));
        state.count[id & 1]--;
        break;
    }
    state.failed = !ok;
    state.revision++;
    state.removed = id;
    removal = 0;
    tal_mutex_unlock(album_lock);
    tal_mutex_unlock(album_io);
    PR_NOTICE("A100 album delete id=%u ok=%d", (unsigned)id, ok);
}

static bool contains_name(const char *name)
{
    if (!name) return false;
    a100_album_state_t snapshot = a100_album_state();
    for (int group = 0; group < 2; ++group) {
        for (unsigned i = 0; i < snapshot.count[group]; ++i) {
            uint32_t id = a100_album_at(group, i);
            if (!id) continue;
            char path[48];
            photo_path(id, path);
            TUYA_FILE f = tkl_fopen(path, "rb");
            if (!f) continue;
            photo_header_t h;
            bool match = photo_header(f, &h) && !strcmp(name, h.name);
            tkl_fclose(f);
            if (match) return true;
        }
    }
    return false;
}


static void discard_photo(void)
{
    if (sink) tkl_fclose(sink);
    sink = NULL;
    if (!tkl_faccess(STAGING, 0)) tkl_fs_remove(STAGING);
}

static OPERATE_RET commit_photo(FILE_DL_TRANS_END_INFO_T *end)
{
    bool ok = sink && end && !end->ret && incoming.length &&
              !tkl_fseek(sink, 0, SEEK_SET) && tkl_fwrite(&incoming, sizeof(incoming), sink) == sizeof(incoming);
    if (sink && tkl_fclose(sink)) ok = false;
    sink = NULL;
    a100_media_t *image = ok ? read_photo(STAGING, true) : NULL;
    // Only fixed paths are used. The App filename is opaque metadata.
    uint32_t id = ((serial + 1) << 1) | (image && image->animation ? 1u : 0u);
    char path[48];
    photo_path(id, path);
    a100_album_state_t snapshot = a100_album_state();
    if (!image || snapshot.count[0] + snapshot.count[1] >= ALBUM_MAX ||
        id > 0x7fffffff || !tkl_faccess(path, 0) || tkl_fs_rename(STAGING, path)) {
        a100_media_free(image);
        discard_photo();
        PR_WARN("A100 album failed bytes=%u", incoming.length);
        return OPRT_COM_ERROR;
    }
    PR_NOTICE("A100 album saved bytes=%u size=%ux%u", incoming.length, image->width, image->height);
    a100_media_free(image);
    tal_mutex_lock(album_lock);
    index_add(id);
    state.latest = id;
    state.revision++;
    tal_mutex_unlock(album_lock);
    return OPRT_OK;
}

// Tuya dispatches the events serially on WORKQ_SYSTEM. No Flash I/O runs on LVGL.
static OPERATE_RET handle_album_event(FILE_DL_NOTIFY_TYPE_E event, void *info, char **error)
{
    (void)error;
    a100_idle_activity();
    switch (event) {
    case FILE_DL_TYPE_START: {
        FILE_DL_START_INFO_T *start = info;
        discard_photo();
        reject_batch = !start || !start->files_count || start->files_count > 10;
        return reject_batch ? OPRT_INVALID_PARM : OPRT_OK;
    }
    case FILE_DL_TYPE_TRANS_START: {
        FILE_DL_TRANS_START_INFO_T *start = info;
        discard_photo();
        memset(&incoming, 0, sizeof(incoming));
        if (reject_batch || !start || start->file_type || !start->file_name || !*start->file_name ||
            strlen(start->file_name) >= sizeof(incoming.name)) return OPRT_INVALID_PARM;
        strcpy(incoming.name, start->file_name);
        incoming.magic = 0x31435041;
        incoming.hash = 2166136261u;
        // Leave room for LittleFS metadata and the final rename.
        struct statfs space = {0};
        capacity = PHOTO_LIMIT;
        if (!bk_vfs_statfs(ALBUM_DIR, &space) && space.f_bsize && space.f_blocks &&
            space.f_bavail <= space.f_blocks) {
            uint64_t available = (uint64_t)space.f_bavail * space.f_bsize;
            uint64_t reserve = 4u * space.f_bsize + sizeof(incoming);
            if (available <= reserve) return OPRT_COM_ERROR;
            if (available - reserve < capacity) capacity = available - reserve;
        }
        sink = tkl_fopen(STAGING, "wb");
        if (!sink || tkl_fwrite(&incoming, sizeof(incoming), sink) != sizeof(incoming)) {
            discard_photo();
            return OPRT_COM_ERROR;
        }
        PR_NOTICE("A100 album receiving");
        return OPRT_OK;
    }
    case FILE_DL_TYPE_TRANS: {
        FILE_DL_TRANS_INFO_T *part = info;
        if (!sink || !part || part->len > capacity - incoming.length ||
            (part->len && (!part->data || tkl_fwrite(part->data, part->len, sink) != (int)part->len))) {
            discard_photo();
            return OPRT_COM_ERROR;
        }
        incoming.hash = photo_hash(incoming.hash, part->data, part->len);
        incoming.length += part->len;
        return OPRT_OK;
    }
    case FILE_DL_TYPE_TRANS_END:
        return commit_photo(info);
    case FILE_DL_TYPE_END:
        discard_photo();
        reject_batch = false;
        return OPRT_OK;
    case FILE_DL_TYPE_QUERY: {
        FILE_DL_QUERY_DEL_INFO_T *q = info;
        return q && contains_name(q->file_name);
    }
    default:
        return OPRT_INVALID_PARM;
    }
}

static OPERATE_RET album_event(FILE_DL_NOTIFY_TYPE_E event, void *info, char **error)
{
    tal_mutex_lock(album_io);
    OPERATE_RET rc = OPRT_COM_ERROR;
    if (!album_closed) {
        rc = handle_album_event(event, info, error);
        if (event == FILE_DL_TYPE_START) batch_active = rc == OPRT_OK;
        if (event == FILE_DL_TYPE_END || rc < 0) batch_active = false;
    }
    tal_mutex_unlock(album_io);
    return rc;
}

// The album index contains only validated device-generated paths. Delete from
// the end so a failed operation leaves a consistent, retryable index.
bool a100_album_hold(void)
{
    if (!album_io || !album_lock) return true;
    tal_mutex_lock(album_io);
    tal_mutex_lock(album_lock);
    bool idle = !album_closed && !batch_active && !sink && !removal;
    if (idle) album_closed = true;
    tal_mutex_unlock(album_lock);
    tal_mutex_unlock(album_io);
    return idle;
}

void a100_album_resume(void)
{
    if (!album_io || !album_lock) return;
    tal_mutex_lock(album_io);
    tal_mutex_lock(album_lock);
    album_closed = false;
    tal_mutex_unlock(album_lock);
    tal_mutex_unlock(album_io);
}

bool a100_album_clear(void)
{
    if (!album_io || !album_lock) return false;
    tal_mutex_lock(album_io);
    tal_mutex_lock(album_lock);
    bool ok = !album_closed && !batch_active && !sink && !removal;
    if (ok) album_closed = true;
    tal_mutex_unlock(album_lock);
    if (!ok) {
        tal_mutex_unlock(album_io);
        return false;
    }
    unsigned count = state.count[0] + state.count[1];
    if (!tkl_faccess(STAGING, 0) && tkl_fs_remove(STAGING)) ok = false;
    while (ok && count) {
        uint32_t id = entries[count - 1];
        char path[48];
        photo_path(id, path);
        if (tkl_fs_remove(path)) {
            ok = false;
            break;
        }
        --count;
        tal_mutex_lock(album_lock);
        state.count[id & 1]--;
        state.latest = state.removed = 0;
        state.revision++;
        tal_mutex_unlock(album_lock);
    }
    tal_mutex_lock(album_lock);
    album_closed = ok;
    tal_mutex_unlock(album_lock);
    tal_mutex_unlock(album_io);
    PR_NOTICE("A100 system reset album remaining=%u ok=%d", count, ok);
    return ok;
}

void a100_album_init(void)
{
    if (tkl_faccess(ALBUM_DIR, 0) && tkl_fs_mkdir(ALBUM_DIR)) {
        PR_WARN("A100 album directory unavailable");
        return;
    }
    discard_photo();
    entries = tal_psram_malloc(ALBUM_MAX * sizeof(*entries));
    if (!entries || !scan_album() || tal_mutex_create_init(&album_io) || tal_mutex_create_init(&album_lock)) {
        PR_WARN("A100 album scan failed");
        if (entries) tal_psram_free(entries);
        entries = NULL;
        return;
    }
    state.revision = 1;
    PR_NOTICE("A100 album pictures=%u animations=%u", state.count[0], state.count[1]);
    FILE_DL_CONFIG_CB_T config = {
        .resolution = "360*360", .allow_formats = {"jpg", "png", "gif"},
        .max_per_file_size = PHOTO_LIMIT, .max_file_cnt = 10, .unit_size = 32 * 1024,
        .notify_cb = album_event,
    };
    OPERATE_RET rt = tuya_file_storage_dl_set_config(config);
    PR_NOTICE("A100 album init ret=%d", rt);
}
#endif
