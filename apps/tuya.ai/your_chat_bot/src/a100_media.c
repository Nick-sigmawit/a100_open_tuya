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
#include "a100_shake.h"
#include "svc_ai_player.h"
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
    unsigned failures, file;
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

// Use an avatar only for a role without a configured preview animation.
static int display_asset(int index)
{
    if (index >= 0 && index % MEDIA_COUNT == MEDIA_PREVIEW && !assets[index].wanted.token[0])
        return index - 1;
    return index;
}

bool a100_preview_configured(unsigned slot)
{
    if (!assets || slot >= A100_ROLE_COUNT) return false;
    tal_mutex_lock(lock);
    bool configured = assets[display_asset(slot * MEDIA_COUNT + MEDIA_PREVIEW)].wanted.token[0] != 0;
    tal_mutex_unlock(lock);
    return configured;
}

static bool relevant(int i)
{
    return wanted == i || display_asset(wanted) == i;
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
        a->scan = *token != 0;
        a->retry_at = 0;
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
    if (!assets) return;
    tal_mutex_lock(lock);
    stopped = true;
    // A stopped worker cannot reach the normal stable checkpoint.
    if (reader_enabled) {
        int rc = tal_kv_del(BOOT_GUARD);
        PR_NOTICE("A100 media guard source=roles-reset ready=1 delete rc=%d", rc);
    } else {
        PR_WARN("A100 media guard source=roles-reset ready=0 skip=workers");
    }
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
    int length = tkl_fgetsize(path);
    bool ok = header(f,&h) && !strcmp(h.id,key->id) && *h.token &&
              (length == sizeof(h) + h.size || length == sizeof(h) + h.size + sizeof(h.checksum));
    if (ok) {
        *exact = !strcmp(h.token,key->token);
        data = tal_psram_malloc(h.size);
        unsigned offset = 0;
        while (data && offset < h.size) {
            int n = tkl_fread(data+offset, h.size-offset > 4096 ? 4096 : h.size-offset, f);
            if (n <= 0) break;
            offset += n;
        }
        // Legacy files store the final checksum in the header. New files append it.
        uint32_t seed = checksum((uint8_t *)&h,sizeof(h)-sizeof(h.checksum),2166136261u);
        uint32_t expected = h.checksum;
        if (length != sizeof(h) + h.size)
            ok = expected == seed && tkl_fread(&expected,sizeof(expected),f) == sizeof(expected);
        ok = ok && data && offset == h.size && checksum(data,h.size,seed) == expected;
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
// Separate mailbox: a shake must not replace a pending album or chat request.
static unsigned shake_event;
static a100_media_t *shake_ready;
static unsigned shake_slot, shake_generation;

void a100_media_on_shake(void)
{
    if (!a100_volume_in_chat()) __atomic_store_n(&shake_event, 1, __ATOMIC_RELEASE);
}

void a100_shake_sound(void)
{
    if (!a100_volume_in_chat()) a100_queue_shake();
}

a100_media_t *a100_shake_take(unsigned *slot)
{
    if (!assets) return NULL;
    tal_mutex_lock(lock);
    a100_media_t *image = shake_ready;
    shake_ready = NULL;
    *slot = shake_slot;
    bool stale = image && (stopped || active != shake_slot ||
                 assets[shake_slot * MEDIA_COUNT + MEDIA_SHAKE].generation != shake_generation);
    tal_mutex_unlock(lock);
    if (stale) { a100_media_free(image); return NULL; }
    return image;
}

static void read_shake(void)
{
    if (!__atomic_exchange_n(&shake_event, 0, __ATOMIC_ACQ_REL) || a100_volume_in_chat()) return;
    tal_mutex_lock(lock);
    unsigned slot = active;
    if (stopped || slot >= A100_ROLE_COUNT || shake_ready) {
        tal_mutex_unlock(lock);
        return;
    }
    int i = slot * MEDIA_COUNT + MEDIA_SHAKE;
    asset_t job = assets[i];
    tal_mutex_unlock(lock);
    if (!job.usable || !*job.wanted.token) {
        PR_NOTICE("A100 shake slot=%u GIF unavailable", slot + 1);
        return;
    }
    char path[48];
    path_for(job.file, path);
    bool exact = false;
    a100_media_t *image = load_image(path, &job.wanted, false, &exact);
    if (image && exact && image->animation && !a100_volume_in_chat()) {
        tal_mutex_lock(lock);
        if (!stopped && active == slot && assets[i].generation == job.generation) {
            shake_slot = slot;
            shake_generation = job.generation;
            shake_ready = image;
            image = NULL;
        }
        tal_mutex_unlock(lock);
    }
    a100_media_free(image);
}

static void display_worker(void *arg)
{
    uint32_t done = 0;
    for (;;) {
        tal_system_sleep(60);
        tal_mutex_lock(lock);
        bool service = reader_enabled && !stopped;
        tal_mutex_unlock(lock);
        if (service) { a100_album_service(); read_shake(); }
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
        i = display_asset(i);
        a100_media_t *image = NULL;
        record_t key = assets[i].wanted;
        if (assets[i].usable || (assets[i].scan && *key.token)) {
            char path[48];
            path_for(assets[i].file,path);
            tal_mutex_unlock(lock);
            bool exact = false;
            image = exists(path) ? load_image(path,&key,false,&exact) : NULL;
            if (image && !exact) {
                a100_media_free(image);
                image = NULL;
            }
            tal_mutex_lock(lock);
            if (!image && request == seq) {
                assets[i].scan = true;
                assets[i].retry_at = now() + 1000;
                assets[i].usable = false;
            }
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

// Single downloader, one verified origin. Never share connections with other tasks.
static tuya_transporter_t cdn_net;
static uint8_t *cdn_cert;
static uint32_t cdn_idle;

static void cdn_close(void)
{
    if (cdn_net) {
        tuya_transporter_close(cdn_net);
        tuya_transporter_destroy(cdn_net);
        cdn_net = NULL;
    }
    if (cdn_cert) core_free(cdn_cert);
    cdn_cert = NULL;
}

static bool cdn_connect(void)
{
    uint8_t *cert = NULL;
    uint16_t len = 0;
    char url[] = "https://" HOST "/";
    int rc = tuya_iotdns_query_domain_certs(url,&cert,&len);
    if (rc || !cert || !len) {
        PR_WARN("A100 media cert rc=%d",rc);
        if (cert) core_free(cert);
        return false;
    }
    cdn_cert = cert;
    cdn_net = tuya_transporter_create(TRANSPORT_TYPE_TLS,NULL);
    tuya_tls_config_t tls = {.ca_cert=(char *)cert,.ca_cert_size=len,.hostname=HOST,.port=443,
                             .mode=TUYA_TLS_SERVER_CERT_MODE,.verify=true};
    if (!cdn_net || tuya_transporter_ctrl(cdn_net,TUYA_TRANSPORTER_SET_TLS_CONFIG,&tls) ||
        tuya_transporter_connect(cdn_net,HOST,443,5000)) {
        cdn_close();
        return false;
    }
    return true;
}

static bool fetch_once(int i, uint32_t gen, record_t *h, const char *path, bool *stale)
{
    bool ok = false, reusable = false;
    TUYA_FILE file = NULL;
    uint8_t *buf = tal_psram_malloc(4097);
    if (!buf || (!cdn_net && !cdn_connect())) goto done;
    int n = snprintf((char *)buf,4096,"GET %s HTTP/1.1\r\nHost: " HOST "\r\nAccept-Encoding: identity\r\nConnection: keep-alive\r\n\r\n",path);
    if (tuya_transporter_write(cdn_net,buf,n,4000) != n) { *stale = true; goto done; }
    unsigned used = 0, total = 0;
    uint32_t start = now();
    h->size = 0;
    while (now()-start < 60000 && valid(i,gen) && !a100_volume_in_chat()) {
        int bytes = tuya_transporter_read(cdn_net,buf+used,4096-used,4000);
        if (bytes <= 0) { *stale = !file && !used; break; }
        used += bytes;
        uint8_t *data = buf;
        if (!file) {
            buf[used] = 0;
            char *split = strstr((char *)buf,"\r\n\r\n");
            if (!split) { if (used == 4096) break; continue; }
            data = (uint8_t *)split+4;
            split[2] = 0;
            int length = body_length((char *)buf);
            reusable = !strncmp((char *)buf,"HTTP/1.1 ",9);
            for (char *line = (char *)buf; (line = strstr(line,"\r\n")); ) {
                line += 2;
                if (!strncasecmp(line,"Connection:",11) && strncasecmp(line+11," keep-alive\r\n",13))
                    reusable = false;
            }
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
        if (used && total < h->size) tal_system_sleep(5);
        used = 0;
        if (total == h->size) {
            // Avoid rewriting the entire LittleFS file when closing a large download.
            ok = tkl_fwrite(&h->checksum,sizeof(h->checksum),file) == sizeof(h->checksum);
            break;
        }
    }
done:
    if (file && tkl_fclose(file)) ok = false;
    if (!ok || !reusable) cdn_close();
    else cdn_idle = now();
    if (buf) tal_psram_free(buf);
    return ok;
}

static bool fetch(int i, uint32_t gen, record_t *h, bool alternate)
{
    char path[352];
    if (!resolve(h->token,path,alternate)) return false;
    if (cdn_net && now() - cdn_idle >= 3000) cdn_close();
    bool reused = cdn_net != NULL, stale = false;
    if (fetch_once(i,gen,h,path,&stale)) return true;
    // A server may close an idle socket. Retry this GET once on a fresh connection.
    return reused && stale && valid(i,gen) && !a100_volume_in_chat() &&
           fetch_once(i,gen,h,path,&stale);
}

static bool recheck_on_pair;

void a100_media_recheck_on_pair(void)
{
    if (!assets) return;
    tal_mutex_lock(lock);
    recheck_on_pair = true;
    tal_mutex_unlock(lock);
}

static int choose(bool online, uint32_t t)
{
    if (stopped) return -1;
    // The SDK can resend identical DPs or omit them. Check the saved inventory
    // once after pairing, after allowing the panel to publish updated slots.
    if (online && recheck_on_pair) {
        recheck_on_pair = false;
        last_change = t;
        for (unsigned i = 0; i < ITEMS; i++) {
            asset_t *a = assets + i;
            if (!*a->wanted.token) continue;
            a->scan = true;
            a->pending = false;
            a->retry_at = a->failures = 0;
        }
    }
    if (t-last_change < 450) return -1;
    for (int pass = 0; pass < 2; pass++) {
        if (pass && !online) break;
        // Requested frame first, then all four picker previews before background animations.
        for (int j = -1 - A100_ROLE_COUNT; j < ITEMS; j++) {
            int i;
            if (j == -1 - A100_ROLE_COUNT) i = display_asset(wanted);
            else if (j < 0) {
                unsigned slot = ((active < A100_ROLE_COUNT ? active : 0) + j + A100_ROLE_COUNT) % A100_ROLE_COUNT;
                i = display_asset(slot * MEDIA_COUNT + MEDIA_PREVIEW);
            } else i = (j + (active < A100_ROLE_COUNT ? active * MEDIA_COUNT : 0)) % ITEMS;
            if (i < 0) continue;
            asset_t *a = assets+i;
            if (a->retry_at && (int32_t)(t-a->retry_at) < 0) continue;
            if (!pass ? a->scan : !a->scan && a->pending) return i;
        }
    }
    return -1;
}

// Files were decoded before commit. Verify bytes without allocating a second GIF
// or treating temporary decoder memory pressure as missing content.
enum cache_result { CACHE_HIT, CACHE_ABSENT, CACHE_CHANGED, CACHE_BAD, CACHE_RETRY };
static enum cache_result probe(unsigned file, const record_t *key)
{
    char path[48];
    path_for(file,path);
    TUYA_FILE f = tkl_fopen(path,"rb");
    if (!f) return exists(path) ? CACHE_RETRY : CACHE_ABSENT;
    record_t h;
    int length = tkl_fgetsize(path);
    enum cache_result result = CACHE_RETRY;
    if (length < 0) goto done;
    if ((unsigned)length < sizeof(h)) { result = CACHE_BAD; goto done; }
    if (tkl_fread(&h,sizeof(h),f) != sizeof(h)) goto done;
    if (!h.size || h.size > LIMIT || h.id[sizeof(h.id)-1] || h.token[sizeof(h.token)-1] ||
        (length != sizeof(h)+h.size && length != sizeof(h)+h.size+sizeof(h.checksum))) {
        result = CACHE_BAD;
        goto done;
    }
    if (strcmp(key->id,h.id) || strcmp(key->token,h.token)) { result = CACHE_CHANGED; goto done; }
    uint32_t seed = checksum((uint8_t *)&h,sizeof(h)-sizeof(h.checksum),2166136261u);
    uint32_t hash = seed, expected = h.checksum;
    uint8_t chunk[2048];
    for (unsigned offset = 0; offset < h.size;) {
        unsigned n = h.size-offset;
        if (n > sizeof(chunk)) n = sizeof(chunk);
        if (tkl_fread(chunk,n,f) != (int)n) goto done;
        hash = checksum(chunk,n,hash);
        offset += n;
    }
    if (length != sizeof(h)+h.size) {
        if (h.checksum != seed) { result = CACHE_BAD; goto done; }
        if (tkl_fread(&expected,sizeof(expected),f) != sizeof(expected)) goto done;
    }
    result = hash == expected ? CACHE_HIT : CACHE_BAD;
done:
    tkl_fclose(f);
    return result;
}

// The downloader serializes mapping changes. Swap physical files in memory
// when a role moves to another panel slot, without rewriting Flash.
static enum cache_result locate(int i, const asset_t *job)
{
    enum cache_result result = probe(job->file,&job->wanted);
    if (result == CACHE_HIT || result == CACHE_RETRY) return result;
    for (int j = i % MEDIA_COUNT; j < ITEMS; j += MEDIA_COUNT) {
        if (j == i) continue;
        unsigned file = assets[j].file;
        if (probe(file,&job->wanted) != CACHE_HIT) continue;
        tal_mutex_lock(lock);
        asset_t *other = &assets[j];
        if (!stopped && assets[i].generation == job->generation &&
            (strcmp(other->wanted.id,job->wanted.id) || strcmp(other->wanted.token,job->wanted.token))) {
            other->file = job->file;
            other->usable = other->pending = false;
            other->scan = *other->wanted.token != 0;
            other->retry_at = 0;
            assets[i].file = file;
            if (relevant(j)) invalidate();
            result = CACHE_HIT;
        }
        tal_mutex_unlock(lock);
        if (result == CACHE_HIT) break;
    }
    return result;
}

static void process(int i, asset_t job)
{
    record_t *key = &job.wanted;
    char path[48];
    path_for(job.file,path);
    bool exact = false, ok = false;
    enum cache_result result = CACHE_ABSENT;
    if (job.scan) {
        result = locate(i,&job);
        ok = result == CACHE_HIT;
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
            static const char *const reason[] = {"hit","missing","changed","corrupt","read-retry"};
            a->scan = result == CACHE_RETRY || (result == CACHE_ABSENT && !a->failures);
            a->usable = ok;
            a->pending = !a->scan && !ok && *key->token;
            if (a->scan && a->failures < 6) a->failures++;
            if (!a->scan) a->failures = 0;
            a->retry_at = a->scan ? now() + (250u << a->failures) : 0;
            if (!a->scan || a->failures == 1)
                PR_NOTICE("A100 media slot=%d kind=%d cache=%d pending=%d reason=%s",
                          i / MEDIA_COUNT + 1, i % MEDIA_COUNT, ok, a->pending, reason[result]);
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
    int rc = tal_kv_set(BOOT_GUARD, &stage, sizeof(stage));
    PR_NOTICE("A100 media guard stage=%u write rc=%d", stage, rc);
    if (rc == OPRT_OK) return true;
    PR_WARN("A100 media cannot persist stage=%u",stage);
    return false;
}

// The SDK can request a clean reboot before the delayed SCAN checkpoint.
// Serialize that write with the restart decision. Do not use stopped here:
// that flag also asks the downloader to purge role resources.
static bool restarting;

static bool begin_scan(void)
{
    tal_mutex_lock(lock);
    bool run = !stopped && !restarting && checkpoint(SCAN);
    if (stopped || restarting)
        PR_NOTICE("A100 media guard scan skip=%s", stopped ? "stopped" : "restart");
    tal_mutex_unlock(lock);
    return run;
}

static void prepare_guard(const char *source, bool shutdown)
{
    // A worker can only exist after the media lock has been created.
    if (lock) {
        tal_mutex_lock(lock);
        restarting = true;
    }
    bool ready = lock && mounted && reader_enabled;
    if (!shutdown && !ready) {
        PR_WARN("A100 media guard source=%s mounted=%d lock=%d ready=0 skip=%s",
                source, mounted, lock != NULL, !lock ? "no-lock" : !mounted ? "mount" : "workers");
    } else {
        int rc = tal_kv_del(BOOT_GUARD);
        PR_NOTICE("A100 media guard source=%s mounted=%d lock=%d ready=%d delete rc=%d",
                  source, mounted, lock != NULL, ready, rc);
        if (rc == OPRT_OK && shutdown) PR_NOTICE("A100 media guard cleared on shutdown");
        if (!shutdown) PR_NOTICE("A100 media planned restart guard delete rc=%d", rc);
    }
    if (lock) tal_mutex_unlock(lock);
}

void a100_media_prepare_restart(const char *source)
{
    prepare_guard(source, false);
}

void a100_media_prepare_shutdown(const char *source)
{
    prepare_guard(source, true);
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

static bool role_writing, power_hold;

bool a100_low_storage_hold(bool hold)
{
    if (lock) {
        tal_mutex_lock(lock);
        if (hold && role_writing) {
            tal_mutex_unlock(lock);
            return false;
        }
        power_hold = hold;
        tal_mutex_unlock(lock);
    }
    if (!hold) {
        a100_album_resume();
        return true;
    }
    if (a100_album_hold()) return true;
    if (lock) {
        tal_mutex_lock(lock);
        power_hold = false;
        tal_mutex_unlock(lock);
    }
    return false;
}

static void download_worker(void *arg)
{
    // Keep scanning and TLS out of display startup and the power-on sound.
    tal_system_sleep(5000);
    if (!begin_scan()) return;
    uint32_t started = now();
    bool boot_pending = true;
    for (;;) {
        bool online = tuya_iot_is_connected() && !a100_volume_in_chat();
        tal_mutex_lock(lock);
        int i = power_hold ? -1 : choose(online,now());
        asset_t job;
        role_writing = i >= 0;
        if (i >= 0) job = assets[i];
        bool reset = stopped;
        tal_mutex_unlock(lock);
        if (cdn_net && (reset || !online || now() - cdn_idle >= 3000)) cdn_close();
        if (reset) {
            a100_media_purge_roles();
            return;
        }
        if (i >= 0) {
            tal_mutex_lock(role_io);
            if (valid(i,job.generation)) process(i,job);
            tal_mutex_unlock(role_io);
            tal_mutex_lock(lock);
            role_writing = false;
            tal_mutex_unlock(lock);
        }
        if (boot_pending && now() - started >= 10000) {
            boot_pending = false;
            tal_mutex_lock(lock);
            if (!restarting && !stopped) {
                int rc = tal_kv_del(BOOT_GUARD);
                PR_NOTICE("A100 media guard source=stable ready=%d delete rc=%d", reader_enabled, rc);
                if (rc == OPRT_OK) PR_NOTICE("A100 media boot stable");
                else PR_WARN("A100 media boot guard retained");
            }
            tal_mutex_unlock(lock);
        }
        tal_system_sleep(i < 0 ? 200 : job.scan ? 15 : 250);
    }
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
    if (tal_mutex_create_init(&lock) || tal_mutex_create_init(&role_io)) {
        PR_WARN("A100 media guard stage=6 skip=mutex");
        return;
    }
    assets = tal_psram_malloc(ITEMS * sizeof(*assets));
    if (!assets) {
        PR_WARN("A100 media guard stage=6 skip=allocation");
        return;
    }
    memset(assets,0,ITEMS * sizeof(*assets));
    for (unsigned i = 0; i < ITEMS; ++i) assets[i].file = i;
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
        PR_NOTICE("A100 media guard workers ready=1");
        tal_mutex_unlock(lock);
        a100_shake_init();
    }
}

void a100_media_init(void)
{
    mount_media();
    a100_font_uart_init(mounted);
}
#endif
