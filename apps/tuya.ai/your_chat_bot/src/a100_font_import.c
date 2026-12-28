#include "tuya_cloud_types.h"
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
/* Offline font-set import. Only the font directory is replaced; identity KV is untouched. */
#include "a100_font_import.h"
#include "tal_hash.h"
#include "tal_system.h"
#include "tkl_fs.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FONT_STAGE A100_STORAGE_FONTS ".incoming"
#define FONT_BACKUP A100_STORAGE_FONTS ".previous"
#define FONT_INTENT A100_STORAGE_FONTS ".commit"
#define FONT_INTENT_TEMP A100_STORAGE_FONTS ".commit.part"
#define FONT_RECEIPT A100_STORAGE_FONTS ".last"
#define FONT_MAX (8U * 1024U * 1024U)
#define FONT_COUNT_MAX 8
#define FONT_IDLE_MS 120000U
static TUYA_FILE s_file;
static char s_hash[65], s_token[9], s_name[33], s_path[160];
static char s_names[FONT_COUNT_MAX][33];
static unsigned s_expected, s_count, s_size, s_offset, s_last_offset;
static unsigned char s_last[168];
static size_t s_last_size;
static uint32_t s_last_time;
static bool s_batch, s_verified, s_committing;

static bool hex_string(const char *s, size_t n)
{
    if (strlen(s) != n) return false;
    for (size_t i = 0; i < n; ++i)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
    return true;
}
static bool exists(const char *path)
{
    BOOL_T yes = false;
    return tkl_fs_is_exist(path, &yes) == 0 && yes;
}
/* Called only with a fixed migration or import directory or one of its checked descendants.
 * Reopen after each deletion so filesystem iteration cannot skip shifted entries. */
static bool remove_tree(const char *path, unsigned depth)
{
    if (depth > 6) return false;
    if (!exists(path)) return true;
    TUYA_DIR dir = NULL;
    if (tkl_dir_open(path, &dir) != 0) return tkl_fs_remove(path) == 0;
    tkl_dir_close(dir);
    for (unsigned entries = 0; entries < 4096; ++entries) {
        if (tkl_dir_open(path, &dir) != 0) return false;
        TUYA_FILEINFO info;
        char child[160] = {0};
        while (tkl_dir_read(dir, &info) == 0) {
            const char *name = NULL;
            if (tkl_dir_name(info, &name) != 0 || !name) { tkl_dir_close(dir); return false; }
            if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
            if (strchr(name, '/') || strchr(name, '\\')) { tkl_dir_close(dir); return false; }
            int n = snprintf(child, sizeof(child), "%s/%s", path, name);
            if (n < 0 || n >= (int)sizeof(child)) { tkl_dir_close(dir); return false; }
            break;
        }
        tkl_dir_close(dir);
        if (!child[0]) return tkl_fs_remove(path) == 0;
        if (!remove_tree(child, depth + 1)) return false;
    }
    return false;
}
// Keep the migration target fixed. Current assets live outside this legacy tree.
bool a100_remove_legacy_storage(void)
{
    TUYA_DIR dir;
    if (tkl_dir_open("/t5_fs", &dir) != 0) return false;
    tkl_dir_close(dir);
    return remove_tree("/t5_fs", 0) && !exists("/t5_fs");
}

static bool read_token(const char *path, char token[9])
{
    TUYA_FILE f = tkl_fopen(path, "rb");
    if (!f) return false;
    int n = tkl_fread(token, 9, f);
    int closed = tkl_fclose(f);
    if (n != 8 || closed) return false;
    token[8] = 0;
    return hex_string(token, 8);
}
/* The durable intent is written only after every staged file is verified.
 * Directory renames preserve complete sets; boot resumes at any interrupted step. */
static bool recover_pending(void)
{
    if (!exists(FONT_INTENT)) { s_committing = false; return true; }
    s_committing = true;
    char token[9];
    if (!read_token(FONT_INTENT, token)) return false;
    if (exists(FONT_STAGE)) {
        if (exists(A100_STORAGE_FONTS)) {
            if (exists(FONT_BACKUP) || tkl_fs_rename(A100_STORAGE_FONTS, FONT_BACKUP) != 0) return false;
        }
        if (tkl_fs_rename(FONT_STAGE, A100_STORAGE_FONTS) != 0) return false;
    } else if (!exists(A100_STORAGE_FONTS)) {
        return false;
    }
    if (!remove_tree(FONT_BACKUP, 0)) return false;
    if (tkl_fs_rename(FONT_INTENT, FONT_RECEIPT) != 0) return false;
    s_committing = false;
    return true;
}
bool a100_font_import_recover(void)
{
    if (!recover_pending()) return false;
    if (exists(FONT_BACKUP)) return false; /* Never discard an unexplained backup. */
    if (!remove_tree(FONT_STAGE, 0)) return false;
    if (exists(FONT_INTENT_TEMP) && tkl_fs_remove(FONT_INTENT_TEMP) != 0) return false;
    return true;
}
static void reset_state(void)
{
    if (s_file) { tkl_fclose(s_file); s_file = NULL; }
    s_hash[0] = s_token[0] = s_name[0] = s_path[0] = 0;
    s_size = s_offset = s_last_size = s_count = s_expected = 0;
    s_batch = s_verified = s_committing = false;
}
static bool font_abort(void)
{
    if (s_committing || exists(FONT_INTENT)) return false; /* Commit is irrevocable once journaled. */
    reset_state();
    bool ok = remove_tree(FONT_STAGE, 0);
    if (exists(FONT_INTENT_TEMP)) ok = tkl_fs_remove(FONT_INTENT_TEMP) == 0 && ok;
    return ok;
}
bool a100_font_import_active(void)
{
    if (s_batch && !s_committing &&
        (uint32_t)(tal_system_get_millisecond() - s_last_time) > FONT_IDLE_MS) font_abort();
    return s_batch || s_committing;
}
static bool file_hash(const char *path, const char *expected)
{
    TUYA_FILE f = tkl_fopen(path, "rb");
    if (!f) return false;
    TAL_HASH_HANDLE ctx = NULL;
    uint8_t buffer[1024], digest[32];
    char hex[65];
    unsigned total = 0;
    bool ok = tal_sha256_create_init(&ctx) == OPRT_OK;
    if (ok) ok = tal_sha256_starts_ret(ctx, 0) == OPRT_OK;
    while (ok) {
        int n = tkl_fread(buffer, sizeof(buffer), f);
        if (n < 0) { ok = false; break; }
        if (!n) break;
        total += (unsigned)n;
        if (total > s_size) { ok = false; break; }
        ok = tal_sha256_update_ret(ctx, buffer, (size_t)n) == OPRT_OK;
    }
    if (ok) ok = total == s_size && tal_sha256_finish_ret(ctx, digest) == OPRT_OK;
    if (ctx) tal_sha256_free(ctx);
    if (tkl_fclose(f) != 0) ok = false;
    if (!ok) return false;
    for (unsigned i = 0; i < 32; ++i) snprintf(hex + 2*i, 3, "%02x", digest[i]);
    return !strcmp(hex, expected);
}
static bool valid_name(const char *name)
{
    size_t n = strlen(name);
    if (n < 5 || n > 32 || name[0] == '.') return false;
    if (strcmp(name+n-4, ".ttf") && strcmp(name+n-4, ".otf")) return false;
    for (size_t i = 0; i < n; ++i)
        if (!((name[i] >= 'a' && name[i] <= 'z') || (name[i] >= 'A' && name[i] <= 'Z') ||
              (name[i] >= '0' && name[i] <= '9') || name[i] == '_' || name[i] == '-' || name[i] == '.')) return false;
    return true;
}
const char *a100_font_import_command(const char *cmd, const char *payload, char answer[65])
{
    bool block = !strcmp(cmd, "FNDATA");
    if (block) a100_font_diag('T', 0, 0);
    (void)a100_font_import_active();
    if (block) a100_font_diag('A', 0, 0);
    s_last_time = tal_system_get_millisecond();
    if (block) a100_font_diag('C', 0, 0);
    if (!strcmp(cmd, "FNHELLO")) { strcpy(answer, "A100-FONT/4:168"); return NULL; }
    if (!a100_storage_is_ready()) return "FONT_FS_NOT_READY";
    if (!strcmp(cmd, "FNREBOOT")) {
        char last[9];
        if (!hex_string(payload, 8)) return "BAD_PAYLOAD";
        if (s_batch || s_committing || exists(FONT_INTENT)) return "BUSY";
        if (!read_token(FONT_RECEIPT, last) || strcmp(last, payload)) return "FONT_INCOMPLETE";
        strcpy(answer, payload);
        return NULL; /* The factory dispatcher schedules reset after validation. */
    }
    if (!strcmp(cmd, "FNABORT")) {
        if (!font_abort()) return "FONT_IO";
        strcpy(answer, "ABORTED"); return NULL;
    }
    if (!strcmp(cmd, "FNSET")) {
        char token[9], last[9];
        size_t n = strlen(payload);
        if (n != 10 || payload[8] != ':' || payload[9] < '1' || payload[9] > '8') return "BAD_PAYLOAD";
        memcpy(token, payload, 8); token[8] = 0;
        if (!hex_string(token, 8)) return "BAD_PAYLOAD";
        if (!recover_pending()) return "FONT_IO";
        if (read_token(FONT_RECEIPT, last) && !strcmp(last, token)) return "FONT_ALREADY_COMMITTED";
        if (s_batch && !strcmp(s_token, token)) {
            if (s_expected != (unsigned)(payload[9]-'0')) return "BAD_PAYLOAD";
            strcpy(answer, "READY"); return NULL;
        }
        if (!font_abort() || tkl_fs_mkdir(FONT_STAGE) != 0) return "FONT_IO";
        strcpy(s_token, token); s_expected = payload[9]-'0'; s_batch = true;
        strcpy(answer, "READY"); return NULL;
    }
    if (!strcmp(cmd, "FNCOMMIT")) {
        char last[9];
        if (!hex_string(payload, 8)) return "BAD_PAYLOAD";
        if (exists(FONT_INTENT)) {
            if (!read_token(FONT_INTENT, last) || strcmp(last, payload) || !recover_pending()) return "FONT_IO";
        }
        if (read_token(FONT_RECEIPT, last) && !strcmp(last, payload)) {
            if (s_batch && strcmp(s_token, payload)) return "BUSY";
            reset_state(); strcpy(answer, payload); return NULL;
        }
        if (!s_batch || strcmp(payload, s_token) || !s_verified || s_count != s_expected) return "FONT_INCOMPLETE";
        TUYA_FILE f = tkl_fopen(FONT_INTENT_TEMP, "wb");
        if (!f) return "FONT_IO";
        bool ok = tkl_fwrite(s_token, 8, f) == 8;
        if (ok) ok = tkl_fsync((int)(intptr_t)f) == 0;
        if (tkl_fclose(f) != 0) ok = false;
        if (!ok || tkl_fs_rename(FONT_INTENT_TEMP, FONT_INTENT) != 0) return "FONT_IO";
        if (!recover_pending()) return "FONT_IO";
        reset_state(); strcpy(answer, payload); return NULL;
    }
    if (!s_batch || s_committing) return "FONT_NO_SESSION";
    if (!strcmp(cmd, "FNFILE")) {
        if (!valid_name(payload)) return "FONT_NAME";
        if (!strcmp(payload, s_name)) { strcpy(answer, "READY"); return NULL; }
        if (s_name[0] && !s_verified) return "BUSY";
        if (s_count >= s_expected) return "FONT_COUNT";
        for (unsigned i = 0; i < s_count; ++i) if (!strcmp(s_names[i], payload)) return "FONT_NAME";
        strcpy(s_name, payload);
        snprintf(s_path, sizeof(s_path), "%s/%s", FONT_STAGE, s_name);
        s_hash[0] = 0; s_size = s_offset = s_last_size = 0; s_verified = false;
        strcpy(answer, "READY"); return NULL;
    }
    if (!strcmp(cmd, "FNHASH")) {
        if (!s_name[0] || !hex_string(payload, 64)) return "BAD_PAYLOAD";
        if (s_hash[0] && strcmp(s_hash, payload)) return "BAD_PAYLOAD";
        strcpy(s_hash, payload); strcpy(answer, "READY"); return NULL;
    }
    if (!strcmp(cmd, "FNBEGIN")) {
        if (!s_hash[0] || !payload[0] || strlen(payload) > 8) return "BAD_PAYLOAD";
        for (const char *c = payload; *c; ++c) if (*c < '0' || *c > '9') return "BAD_PAYLOAD";
        unsigned size = (unsigned)strtoul(payload, NULL, 10);
        if (size < 12 || size > FONT_MAX) return "FONT_SIZE";
        if (s_file) {
            if (s_size != size || s_offset != 0) return "BUSY";
            strcpy(answer, "0"); return NULL;
        }
        if (s_verified) return "BUSY";
        uint64_t available, total;
        if (a100_storage_capacity(&available, &total) != OPRT_OK) return "FONT_FS_NOT_READY";
        if (available < (uint64_t)size + 65536U) return "FONT_NO_SPACE";
        s_file = tkl_fopen(s_path, "wb");
        if (!s_file) return "FONT_IO";
        s_size = size; s_offset = 0; s_last_size = 0;
        strcpy(answer, "0"); return NULL;
    }
    if (block) {
        a100_font_diag('O', 0, 0);
        if (!s_file) return "FONT_NO_SESSION";
        size_t len = strlen(payload);
        if (len < 9 || len > 231 || payload[6] != ':') return "BAD_PAYLOAD";
        char off[7]; memcpy(off, payload, 6); off[6] = 0;
        if (!hex_string(off, 6)) return "BAD_PAYLOAD";
        unsigned offset = (unsigned)strtoul(off, NULL, 16);
        a100_font_diag('X', 0, 0);
        static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
        uint8_t data[168]; size_t n = 0; unsigned acc = 0, bits = 0;
        for (size_t i = 7; i < len; ++i) {
            const char *c = strchr(alphabet, payload[i]);
            if (!c) return "BAD_PAYLOAD";
            acc = (acc << 6) | (unsigned)(c - alphabet); bits += 6;
            if (bits >= 8) {
                if (n >= sizeof(data)) return "BAD_PAYLOAD";
                bits -= 8; data[n++] = (uint8_t)(acc >> bits);
            }
        }
        a100_font_diag('Y', 0, 0);
        if (!n || (len - 7) % 4 == 1 || (bits && (acc & ((1U << bits) - 1U)))) return "BAD_PAYLOAD";
        if (offset == s_last_offset && s_last_size == n && s_offset == offset + n &&
            !memcmp(data, s_last, n)) {
            a100_font_diag('R', 0, 0);
            snprintf(answer, 65, "%u", s_offset); return NULL;
        }
        if (offset != s_offset || offset + n > s_size) return "FONT_OFFSET";
        if (!offset && (n < 4 || (memcmp(data, "\x00\x01\x00\x00", 4) &&
                                memcmp(data, "OTTO", 4)))) return "FONT_FORMAT";
        // V4 acknowledges a block only after its complete write succeeds.
        a100_font_diag('W', (uint32_t)n, 0);
        int written = tkl_fwrite(data, n, s_file);
        a100_font_diag('D', (uint32_t)written, 0);
        if (written != (int)n) { font_abort(); return "FONT_IO"; }
        memcpy(s_last, data, n); s_last_size = n; s_last_offset = offset;
        s_offset += (unsigned)n;
        snprintf(answer, 65, "%u", s_offset); return NULL;
    }
    if (!strcmp(cmd, "FNEND")) {
        if (!s_hash[0] || strcmp(payload, s_hash) || s_offset != s_size) return "FONT_INCOMPLETE";
        if (s_verified) { strcpy(answer, s_hash); return NULL; }
        if (!s_file) return "FONT_NO_SESSION";
        int synced = tkl_fsync((int)(intptr_t)s_file);
        int closed = tkl_fclose(s_file); s_file = NULL;
        if (synced || closed) { font_abort(); return "FONT_IO"; }
        if (!file_hash(s_path, s_hash)) { font_abort(); return "FONT_HASH"; }
        strcpy(s_names[s_count++], s_name); s_verified = true;
        strcpy(answer, s_hash); return NULL;
    }
    return "BAD_CMD";
}

#endif
