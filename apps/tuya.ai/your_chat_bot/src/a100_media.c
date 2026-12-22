#include "tuya_cloud_types.h"
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
#include "tal_api.h"
#include "tkl_fs.h"
#include "bk_filesystem.h"
#include "bk_vfs.h"
#include "tuya_iot.h"
#include "tuya_transporter.h"
#include "tuya_tls.h"
#include "iotdns.h"
#include "core_api.h"
#include "ai_audio_player.h"
#include "a100_role_view.h"
#include "a100_media.h"
#include "a100_ui.h"
#include "a100_font_import.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

// Versioned boot guard. An interrupted probe must not trap the device in
// repeated Flash initialization. Never format or delete user data on failure.
#define BOOT_GUARD "a100_m7_try1"
#define ROOT "/a100_roles"
#define TEMP ROOT "/incoming.tmp"
#define HOST "images.tuyacn.com"
enum { LIMIT = 1536 * 1024, ITEMS = A100_ROLE_COUNT * MEDIA_COUNT };

typedef struct {
    char id[129], token[256];
    uint32_t size, checksum;
} record_t;
typedef struct {
    record_t wanted;
    uint32_t generation, retry_at;
    bool scan, pending, usable;
    unsigned failures;
} asset_t;

static asset_t *assets;
static MUTEX_HANDLE lock, role_io;
static THREAD_HANDLE downloader, reader;
static unsigned active = A100_ROLE_NONE;
static uint32_t last_change, request;
static int wanted = -1;
static bool mounted, stopped, missing_image, reader_enabled;
static uint32_t photo_id;
static a100_media_t *ready;

static uint32_t now(void) { return tal_system_get_millisecond(); }
static void path_for(int i, char *path) { snprintf(path, 48, ROOT "/s%d_%d.bin", i / MEDIA_COUNT, i % MEDIA_COUNT); }

static bool exists(const char *path)
{
    return tkl_faccess(path, 0) == 0;
}

static bool relevant(int i)
{
    return wanted == i || (wanted >= 0 && wanted % MEDIA_COUNT == MEDIA_PREVIEW && i == wanted - 1);
}

static void invalidate(void)
{
    missing_image = false;
    request++;
    a100_media_free(ready);
    ready = NULL;
}

void a100_media_request(int slot, int kind)
{
    if (!assets) return;
    tal_mutex_lock(lock);
    if (kind == MEDIA_HOME) photo_id = slot;
    wanted = kind == MEDIA_HOME ? MEDIA_HOME : (unsigned)slot < A100_ROLE_COUNT && (unsigned)kind < MEDIA_COUNT ? slot * MEDIA_COUNT + kind : -1;
    invalidate();
    tal_mutex_unlock(lock);
}

a100_media_t *a100_media_take(bool *missing)
{
    *missing = true;
    if (!assets) return NULL;
    tal_mutex_lock(lock);
    *missing = stopped || !reader_enabled || wanted == -1 || missing_image;
    a100_media_t *result = ready;
    ready = NULL;
    tal_mutex_unlock(lock);
    return result;
}

void a100_media_current(unsigned slot)
{
    if (!assets) return;
    tal_mutex_lock(lock);
    active = slot;
    tal_mutex_unlock(lock);
}

// Only called by the role worker after validation and successful KV writes.
void a100_media_slot(unsigned slot, const char *json)
{
    if (!assets || slot >= A100_ROLE_COUNT || !json) return;
    cJSON *root = *json ? cJSON_Parse(json) : NULL;
    cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
    if (*json && (!cJSON_IsString(id) || strlen(id->valuestring) >= sizeof(assets[0].wanted.id))) {
        cJSON_Delete(root);
        return;
    }
    cJSON *gifs = cJSON_GetObjectItemCaseSensitive(root, "gif");
    unsigned count = 0;
    tal_mutex_lock(lock);
    for (int k = 0; k < MEDIA_COUNT; k++) {
        int i = slot * MEDIA_COUNT + k;
        asset_t *a = assets + i;
        cJSON *item = k ? cJSON_GetArrayItem(gifs, k-1) : cJSON_GetObjectItemCaseSensitive(root, "av");
        const char *key = id ? id->valuestring : "";
        const char *token = cJSON_IsString(item) ? item->valuestring : "";
        if (*token) count++;
        if (strlen(token) >= sizeof(a->wanted.token)) token = "?";
        if (a->generation && !strcmp(key,a->wanted.id) && !strcmp(token,a->wanted.token)) continue;
        if (strcmp(key,a->wanted.id) || !*token) a->usable = false;
        memset(&a->wanted, 0, sizeof(record_t));
        strcpy(a->wanted.id,key);
        strcpy(a->wanted.token,token);
        a->generation++;
        a->scan = true;
        a->pending = false;
        a->failures = 0;
        last_change = now();
        if (relevant(i)) invalidate();
    }
    tal_mutex_unlock(lock);
    if (id) PR_NOTICE("A100 media slot=%u resources=%u", slot+1, count);
    cJSON_Delete(root);
}

void a100_media_reset(void)
{
    tal_kv_del(BOOT_GUARD);
    if (!assets) return;
    tal_mutex_lock(lock);
    stopped = true;
    wanted = -1;
    invalidate();
    tal_mutex_unlock(lock);
}

static bool valid(int i, uint32_t generation)
{
    tal_mutex_lock(lock);
    bool same = !stopped && generation == assets[i].generation;
    tal_mutex_unlock(lock);
    return same;
}

static uint32_t checksum(const uint8_t *p, unsigned n, uint32_t hash)
{
    while (n--) hash = (hash ^ *p++) * 16777619u;
    return hash;
}

static bool header(TUYA_FILE file, record_t *h)
{
    return tkl_fread(h,sizeof(*h),file) == sizeof(*h) && h->size > 0 && h->size <= LIMIT &&
           !h->id[sizeof(h->id)-1] && !h->token[sizeof(h->token)-1];
}

static a100_media_t *load_image(const char *path, const record_t *key, bool validate, bool *exact)
{
    TUYA_FILE f = tkl_fopen(path,"rb");
    if (!f) return NULL;
    record_t h;
    uint8_t *data = NULL;
    bool ok = header(f,&h) && !strcmp(h.id,key->id) && *h.token &&
              tkl_fgetsize(path) == sizeof(h) + h.size;
    if (ok) {
        *exact = !strcmp(h.token,key->token);
        data = tal_psram_malloc(h.size);
        unsigned offset = 0;
        while (data && offset < h.size) {
            int n = tkl_fread(data+offset, h.size-offset > 4096 ? 4096 : h.size-offset, f);
            if (n <= 0) break;
            offset += n;
        }
        ok = data && offset == h.size && checksum(data,h.size,checksum((uint8_t *)&h,
                sizeof(h)-sizeof(h.checksum),2166136261u)) == h.checksum;
    }
    tkl_fclose(f);
    if (ok) return a100_media_decode(data,h.size,validate);
    if (data) tal_psram_free(data);
    return NULL;
}

static bool capacity_pending, capacity_ready, capacity_dirty;

void a100_capacity_changed(void)
{
    if (!lock) return;
    tal_mutex_lock(lock);
    capacity_dirty = true;
    tal_mutex_unlock(lock);
}
static uint64_t capacity_free, capacity_total;

void a100_capacity_request(void)
{
    if (!lock) return;
    tal_mutex_lock(lock);
    capacity_dirty = false;
    capacity_ready = false;
    capacity_pending = mounted && !stopped;
    tal_mutex_unlock(lock);
}

bool a100_capacity_take(uint64_t *available, uint64_t *total)
{
    if (!lock) return false;
    tal_mutex_lock(lock);
    if (capacity_dirty) {
        capacity_dirty = capacity_ready = false;
        capacity_pending = mounted && !stopped;
    }
    bool valid = capacity_ready;
    if (valid) {
        *available = capacity_free;
        *total = capacity_total;
        capacity_ready = false;
    }
    tal_mutex_unlock(lock);
    return valid;
}

// Read-only accounting. File lengths never replace the allocator's free block count.
typedef struct {
    unsigned fonts, pictures, animations, roles, other, files, errors;
} storage_usage_t;

static void scan_storage(char path[256], unsigned depth, storage_usage_t *usage)
{
    TUYA_DIR dir;
    TUYA_FILEINFO info;
    if (depth > 6 || tkl_dir_open(path, &dir)) {
        usage->errors++;
        return;
    }
    size_t base = strlen(path);
    while (!tkl_dir_read(dir, &info)) {
        const char *name = NULL;
        if (tkl_dir_name(info, &name) || !name || !*name || strchr(name, '/')) {
            usage->errors++;
            continue;
        }
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        int n = snprintf(path + base, 256 - base, "%s%s", depth ? "/" : "", name);
        struct stat st = {0};
        unsigned before = usage->other;
        if (n < 0 || (size_t)n >= 256 - base || bk_vfs_stat(path, &st)) {
            usage->errors++;
        } else if (S_ISDIR(st.st_mode)) {
            scan_storage(path, depth + 1, usage);
        } else if (S_ISREG(st.st_mode) && st.st_size >= 0 && st.st_size <= 32 * 1024 * 1024) {
            const char *file = strrchr(path, '/') + 1;
            unsigned bytes = (unsigned)st.st_size;
            usage->files++;
            if (depth == 1 && !strncmp(path, "/font/", 6)) usage->fonts += bytes;
            else if (depth == 1 && !strncmp(path, ROOT "/", sizeof(ROOT)) && !strcmp(file, "incoming.tmp"))
                usage->other += bytes;
            else if (depth == 1 && !strncmp(path, ROOT "/", sizeof(ROOT))) usage->roles += bytes;
            else if (depth == 1 && !strncmp(path, "/a100_album/", sizeof("/a100_album")) &&
                     (!strcmp(file, "home.bin") || (strlen(file) == 12 && !strcmp(file + 8, ".bin")))) {
                if (strtoul(file, NULL, 16) & 1u) usage->animations += bytes;
                else usage->pictures += bytes;
            } else usage->other += bytes;
        } else usage->errors++;
        if (!depth && usage->other > before && usage->other - before >= 4096)
            PR_NOTICE("A100 storage other root=%.48s bytes=%u", path, usage->other - before);
        path[base] = 0;
    }
    tkl_dir_close(dir);
}

static void report_storage(unsigned available, unsigned total)
{
    char path[256] = "/";
    storage_usage_t u = {0};
    scan_storage(path, 0, &u);
    unsigned bytes = u.fonts + u.pictures + u.animations + u.roles + u.other;
    PR_NOTICE("A100 storage bytes free=%u total=%u fonts=%u pictures=%u animations=%u roles=%u",
              available, total, u.fonts, u.pictures, u.animations, u.roles);
    PR_NOTICE("A100 storage audit files=%u other=%u gap=%d errors=%u",
              u.files, u.other, (int)(total - available) - (int)bytes, u.errors);
}

// A display request never waits for network I/O. The worker transfers the
// decoded image by ownership, so a later rename cannot invalidate LVGL data.
static void display_worker(void *arg)
{
    uint32_t done = 0;
    for (;;) {
        tal_system_sleep(60);
        tal_mutex_lock(lock);
        bool service = reader_enabled && !stopped;
        tal_mutex_unlock(lock);
        if (service) a100_album_service();
        tal_mutex_lock(lock);
        if (capacity_pending && !stopped) {
            capacity_pending = false;
            tal_mutex_unlock(lock);
            uint64_t available, total;
            int rc = a100_storage_capacity(&available, &total);
            tal_mutex_lock(lock);
            if (rc == OPRT_OK && !capacity_pending && !stopped) {
                capacity_free = available;
                capacity_total = total;
                capacity_ready = true;
                tal_mutex_unlock(lock);
                report_storage((unsigned)available, (unsigned)total);
                tal_mutex_lock(lock);
            }
        }
        int i = wanted;
        uint32_t seq = request;
        if (stopped || !mounted || i == -1 || done == seq) { tal_mutex_unlock(lock); continue; }
        done = seq;
        if (i == MEDIA_HOME) {
            uint32_t id = photo_id;
            tal_mutex_unlock(lock);
            a100_media_t *photo = a100_album_load(id);
            tal_mutex_lock(lock);
            if (seq == request && !stopped) {
                ready = photo;
                missing_image = !photo;
                photo = NULL;
            }
            tal_mutex_unlock(lock);
            a100_media_free(photo);
            continue;
        }
        int last = i % MEDIA_COUNT == MEDIA_PREVIEW ? i - 1 : i;
        a100_media_t *image = NULL;
        // A local preview may already exist before the startup scan completes.
        // Finish both preview and avatar checks before publishing a miss.
        for (; i >= last && request == seq; --i) {
            record_t key = assets[i].wanted;
            if (!assets[i].usable && !(assets[i].scan && *key.token)) continue;
            tal_mutex_unlock(lock);
            char path[48];
            path_for(i,path);
            bool exact = false;
            image = exists(path) ? load_image(path,&key,false,&exact) : NULL;
            tal_mutex_lock(lock);
            if (image || request != seq) break;
            assets[i].scan = true;
            assets[i].usable = false;
        }
        if (request == seq) {
            missing_image = !image;
            ready = image;
            image = NULL;
        }
        tal_mutex_unlock(lock);
        a100_media_free(image);
    }
}

static bool resolve(const char *token, char *path, bool alternate)
{
    static const char *const prefixes[] = {
        "/smart/miniapp/static/bay17798550780537itk/", "/smart/ai_role/",
        "/smart/electronic/component/infomation/", "/smart/electronic/component/information/"
    };
    if (token[0] < '1' || token[0] > '3' || token[1] != '_' || !token[2] || strstr(token,"..")) return false;
    if (strspn(token+2,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.") != strlen(token+2)) return false;
    int prefix = alternate ? 3 : token[0]-'1';
    return snprintf(path,352,"%s%s",prefixes[prefix],token+2) < 352;
}

// CDN resources are static. Require a complete 200 response and a bounded
// Content-Length. No redirects, credentials or arbitrary hosts from DPs.
static int body_length(char *headers)
{
    if (strncmp(headers,"HTTP/1.1 200 ",13) && strncmp(headers,"HTTP/1.0 200 ",13)) return -1;
    int length = -1;
    char *line;
    while ((line = strstr(headers,"\r\n"))) {
        headers = line + 2;
        if (!strncasecmp(headers,"Transfer-Encoding:",18)) return -1;
        if (strncasecmp(headers,"Content-Length:",15)) continue;
        char *end;
        long n = strtol(headers+15,&end,10);
        if (length != -1 || n <= 0 || n > LIMIT || strncmp(end,"\r\n",2)) return -1;
        length = n;
    }
    return length;
}

static bool fetch(int i, uint32_t gen, record_t *h, bool alternate)
{
    char path[352];
    if (!resolve(h->token,path,alternate)) return false;
    uint8_t *cert = NULL;
    uint16_t len = 0;
    char url[] = "https://" HOST "/";
    int rc = tuya_iotdns_query_domain_certs(url,&cert,&len);
    if (rc || !cert || !len) {
        PR_WARN("A100 media cert rc=%d",rc);
        if (cert) core_free(cert);
        return false;
    }
    bool ok = false;
    TUYA_FILE file = NULL;
    uint8_t *buf = tal_psram_malloc(4097);
    tuya_transporter_t net = tuya_transporter_create(TRANSPORT_TYPE_TLS,NULL);
    tuya_tls_config_t tls = {.ca_cert=(char *)cert,.ca_cert_size=len,.hostname=HOST,.port=443,
                             .mode=TUYA_TLS_SERVER_CERT_MODE,.verify=true};
    if (!net || !buf || tuya_transporter_ctrl(net,TUYA_TRANSPORTER_SET_TLS_CONFIG,&tls) ||
        tuya_transporter_connect(net,HOST,443,5000)) goto done;
    int n = snprintf((char *)buf,4096,"GET %s HTTP/1.1\r\nHost: " HOST "\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n",path);
    if (tuya_transporter_write(net,buf,n,4000) != n) goto done;
    unsigned used = 0, total = 0;
    uint32_t start = now();
    h->size = 0;
    while (now()-start < 60000 && valid(i,gen) && !a100_volume_in_chat()) {
        int bytes = tuya_transporter_read(net,buf+used,4096-used,4000);
        if (bytes <= 0) break;
        used += bytes;
        uint8_t *data = buf;
        if (!file) {
            buf[used] = 0;
            char *split = strstr((char *)buf,"\r\n\r\n");
            if (!split) { if (used == 4096) break; continue; }
            data = (uint8_t *)split+4;
            split[2] = 0;
            int length = body_length((char *)buf);
            if (length < 0) { PR_WARN("A100 media HTTP %.12s", (char *)buf); break; }
            struct statfs space = {0};
            if (!bk_vfs_statfs(ROOT,&space) && space.f_bsize && space.f_blocks &&
                space.f_bavail <= space.f_blocks &&
                (uint64_t)space.f_bavail * space.f_bsize < (uint64_t)length + sizeof(*h) + 4u * space.f_bsize) {
                PR_WARN("A100 media no space slot=%d kind=%d", i / MEDIA_COUNT + 1, i % MEDIA_COUNT);
                break;
            }
            h->size = length;
            h->checksum = checksum((uint8_t *)h,sizeof(*h)-sizeof(h->checksum),2166136261u);
            file = tkl_fopen(TEMP,"wb");
            if (!file || tkl_fwrite(h,sizeof(*h),file) != sizeof(*h)) break;
            used -= data-buf;
        }
        if (used) a100_idle_activity();
        if (total+used > h->size || (used && tkl_fwrite(data,used,file) != (int)used)) break;
        h->checksum = checksum(data,used,h->checksum);
        total += used;
        used = 0;
        if (total == h->size) {
            if (tkl_fseek(file,0,SEEK_SET)) break;
            ok = tkl_fwrite(h,sizeof(*h),file) == sizeof(*h);
            break;
        }
    }
done:
    if (file && tkl_fclose(file)) ok = false;
    if (net) { tuya_transporter_close(net); tuya_transporter_destroy(net); }
    if (buf) tal_psram_free(buf);
    core_free(cert);
    return ok;
}

static int choose(bool online, uint32_t t)
{
    if (stopped || t-last_change < 450) return -1;
    for (int pass = 0; pass < 2; pass++) {
        if (pass && !online) break;
        for (int j = -1; j < ITEMS; j++) {
            int i = j < 0 ? wanted : (j + (active < A100_ROLE_COUNT ? active * MEDIA_COUNT : 0)) % ITEMS;
            if (i < 0) continue;
            asset_t *a = assets+i;
            if (!pass ? a->scan : a->pending && (int32_t)(t-a->retry_at) >= 0) return i;
        }
    }
    return -1;
}

static void process(int i, asset_t job)
{
    record_t *key = &job.wanted;
    char path[48];
    path_for(i,path);
    bool exact = false, ok = false;
    if (job.scan) {
        if (exists(path)) {
            if (!*key->token) {
                if (valid(i,job.generation) && !tkl_fs_remove(path)) a100_capacity_changed();
            } else {
                a100_media_t *m = load_image(path,key,true,&exact);
                ok = m != NULL;
                a100_media_free(m);
                if (!ok) {
                    // Reclaim files belonging to a replaced role. A same-role
                    // file may be temporarily unreadable due to memory pressure.
                    record_t h;
                    TUYA_FILE f = tkl_fopen(path,"rb");
                    if (f) {
                        bool stale = !header(f,&h) || strcmp(h.id,key->id);
                        tkl_fclose(f);
                        if (stale && valid(i,job.generation) && !tkl_fs_remove(path)) a100_capacity_changed();
                    }
                }
            }
        }
    } else {
        PR_NOTICE("A100 media download slot=%d kind=%d", i / MEDIA_COUNT + 1, i % MEDIA_COUNT);
        bool received = fetch(i,job.generation,key,false);
        if (!received && key->token[0]=='3' && !a100_volume_in_chat() && valid(i,job.generation))
            received = fetch(i,job.generation,key,true);
        if (received && valid(i,job.generation)) {
            a100_media_t *m = load_image(TEMP,key,true,&exact);
            ok = m && exact && (i % MEDIA_COUNT == MEDIA_AVATAR || m->animation);
            a100_media_free(m);
        }
    }
    tal_mutex_lock(lock);
    asset_t *a = assets+i;
    if (!stopped && a->generation == job.generation) {
        if (job.scan) {
            a->scan = false;
            a->usable = ok;
            a->pending = *key->token && !(ok && exact);
            a->retry_at = now();
            if (*key->token) PR_NOTICE("A100 media slot=%d kind=%d cache=%d pending=%d",
                                       i / MEDIA_COUNT + 1, i % MEDIA_COUNT, ok, a->pending);
        } else {
            ok = ok && !tkl_fs_rename(TEMP,path);
            if (ok) {
                a->usable = true;
                a->pending = false;
            } else {
                a->retry_at = now() + (5000u << a->failures);
                if (a->failures < 6) a->failures++;
            }
            PR_NOTICE("A100 media slot=%d kind=%d bytes=%u saved=%d retry=%u",i/MEDIA_COUNT+1,
                      i%MEDIA_COUNT,key->size,ok,a->failures);
        }
        if (ok && relevant(i)) invalidate();
    }
    tal_mutex_unlock(lock);
    if (!job.scan) {
        if (exists(TEMP)) tkl_fs_remove(TEMP);
        a100_capacity_changed();
    }
}

// Keep the last unfinished step in the existing boot guard, so that
// serial capture starting after an assertion can still localize the reset.
enum { PROBE = 3, MOUNT, DIRECTORY, WORKERS, SCAN, VFS_INIT, OLD_LFS_MOUNT, LFS_MOUNT };
static bool checkpoint(uint8_t stage)
{
    if (tal_kv_set(BOOT_GUARD,&stage,sizeof(stage)) == OPRT_OK) return true;
    PR_WARN("A100 media cannot persist stage=%u",stage);
    return false;
}

// Called after a100_media_reset. Drain an in-flight download before removing its staging file.
bool a100_media_purge_roles(void)
{
    if (!mounted || !role_io) return false;
    tal_mutex_lock(role_io);
    bool ok = true;
    for (int j = 0; j < ITEMS; ++j) {
        char path[48];
        path_for(j,path);
        if (exists(path) && tkl_fs_remove(path)) ok = false;
    }
    if (exists(TEMP) && tkl_fs_remove(TEMP)) ok = false;
    tal_mutex_unlock(role_io);
    return ok;
}

static void download_worker(void *arg)
{
    // Keep scanning and TLS out of display startup and the power-on sound.
    tal_system_sleep(5000);
    if (stopped || !checkpoint(SCAN)) return;
    uint32_t started = now();
    bool boot_pending = true;
    for (;;) {
        bool online = tuya_iot_is_connected() && !a100_volume_in_chat();
        tal_mutex_lock(lock);
        int i = choose(online,now());
        asset_t job;
        if (i >= 0) job = assets[i];
        bool reset = stopped;
        tal_mutex_unlock(lock);
        if (reset) {
            a100_media_purge_roles();
            return;
        }
        if (i >= 0) {
            tal_mutex_lock(role_io);
            if (valid(i,job.generation)) process(i,job);
            tal_mutex_unlock(role_io);
        }
        if (boot_pending && now() - started >= 10000) {
            boot_pending = false;
            if (tal_kv_del(BOOT_GUARD) == OPRT_OK) PR_NOTICE("A100 media boot stable");
            else PR_WARN("A100 media boot guard retained");
        }
        tal_system_sleep(i < 0 ? 200 : job.scan ? 15 : 250);
    }
}

// Only a deliberate power-key shutdown authorizes another attempt after
// a failed probe. Automatic resets must continue to skip the mount.
void a100_media_prepare_shutdown(void)
{
    if (tal_kv_del(BOOT_GUARD) == OPRT_OK)
        PR_NOTICE("A100 media guard cleared on shutdown");
}

extern int qflash_init(void);
extern int bk_vfs_init(void);

static void migrate_legacy_storage(void)
{
    const char *key = "a100_t5_done";
    uint8_t *value = NULL;
    size_t size = 0;
    int rc = tal_kv_get(key, &value, &size);
    bool done = rc == OPRT_OK && value && size == 1 && value[0] == 1;
    if (value) tal_kv_free(value);
    if (done || !exists("/t5_fs")) return;

    // MOUNT is retryable if power is lost during the one-time removal.
    if (!checkpoint(MOUNT)) return;
    if (!a100_remove_legacy_storage()) {
        PR_WARN("A100 legacy cleanup incomplete /t5_fs");
        return;
    }
    uint8_t flag = 1;
    if (tal_kv_set(key, &flag, sizeof(flag)) != OPRT_OK)
        PR_WARN("A100 legacy cleanup marker unavailable");
    PR_NOTICE("A100 legacy cleanup complete /t5_fs");
}

static void mount_media(void)
{
    uint8_t *previous = NULL;
    size_t size = 0;
    int rc = tal_kv_get(BOOT_GUARD,&previous,&size);
    unsigned stage = previous && size == 1 ? previous[0] : 0;
    if (previous) tal_kv_free(previous);
    if (rc == OPRT_OK && stage != 1 && stage != 2 && stage != MOUNT && stage != OLD_LFS_MOUNT) {
        const char *step = stage == PROBE ? "probe" : stage == VFS_INIT ? "vfs-init" :
                           stage == LFS_MOUNT ? "littlefs-mount" :
                           stage == DIRECTORY ? "directory" : stage == WORKERS ? "workers" :
                           stage == SCAN ? "scan/download" : "unknown";
        PR_WARN("A100 media safe boot: interrupted=%s stage=%u",step,stage);
        return;
    }
    if (!checkpoint(PROBE)) return;
    PR_NOTICE("A100 media probe start");
    rc = qflash_init();
    if (rc) {
        PR_WARN("A100 media probe failed rc=%d",rc);
        return;
    }
    // Allow one retry for pre-isolation mount failures (markers 4 and 9).
    if (!checkpoint(VFS_INIT)) return;
    rc = bk_vfs_init();
    if (rc) {
        PR_WARN("A100 media VFS init failed rc=%d",rc);
        return;
    }
    if (!checkpoint(LFS_MOUNT)) return;
    PR_NOTICE("A100 media early mount");
    rc = tkl_fs_mount("/", DEV_EXT_FLASH);
    if (rc) {
        PR_WARN("A100 media mount failed rc=%d, no format", rc);
        return;
    }
    migrate_legacy_storage();
    if (!checkpoint(DIRECTORY)) return;
    if (!exists(ROOT) && tkl_fs_mkdir(ROOT)) {
        PR_WARN("A100 media directory unavailable");
        return;
    }
    if (exists(TEMP)) tkl_fs_remove(TEMP);
    if (!checkpoint(WORKERS)) return;
    mounted = true;
    PR_NOTICE("A100 media mounted");
    if (tal_mutex_create_init(&lock) || tal_mutex_create_init(&role_io)) return;
    assets = tal_psram_malloc(ITEMS * sizeof(*assets));
    if (!assets) return;
    memset(assets,0,ITEMS * sizeof(*assets));
    THREAD_CFG_T cfg = {.thrdname="a100_media",.stackDepth=14336,.priority=THREAD_PRIO_2};
    if (tal_thread_create_and_start(&downloader,NULL,NULL,download_worker,NULL,&cfg)) {
        PR_WARN("A100 media downloader unavailable");
        return;
    }
    cfg.thrdname = "a100_reader";
    cfg.stackDepth = 8192;
    if (tal_thread_create_and_start(&reader,NULL,NULL,display_worker,NULL,&cfg))
        PR_WARN("A100 media reader unavailable");
    else {
        a100_album_init();
        tal_mutex_lock(lock);
        reader_enabled = true;
        tal_mutex_unlock(lock);
    }
}

void a100_media_init(void)
{
    mount_media();
    a100_font_uart_init(mounted);
}
#endif
