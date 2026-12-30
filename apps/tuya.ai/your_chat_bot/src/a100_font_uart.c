// A200-compatible font channel only. No device provisioning commands.
#include "tuya_cloud_types.h"
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
#include "tal_api.h"
#include "tal_sw_timer.h"
#include "tkl_fs.h"
#include "bk_filesystem.h"
#include "a100_font_import.h"
#include "a100_font_data.h"
#include "a100_media.h"
#include "a100_ui.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

extern OPERATE_RET tkl_system_get_hw_unique_id(uint8_t *, uint8_t *);
extern int shell_log_raw_data(const uint8_t *, uint16_t);
extern void shell_set_a100_rx_hook(int (*hook)(unsigned char));
static QUEUE_HANDLE load_requests, fonts;
static MUTEX_HANDLE font_lock;
static TIMER_ID reboot_timer;
static char reboot_token[9];
static THREAD_HANDLE worker;
static char s_chip_id[65], s_boot_id[33];
static bool storage_ready;
enum { FONT_IDLE, FONT_WORKING, FONT_BLOCKED };
static unsigned font_access;

bool a100_font_block_import(bool block)
{
    unsigned expected = block ? FONT_IDLE : FONT_BLOCKED;
    return __atomic_compare_exchange_n(&font_access, &expected, block ? FONT_BLOCKED : FONT_IDLE,
                                       false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

bool a100_font_busy(void)
{
    return __atomic_load_n(&font_access, __ATOMIC_ACQUIRE) == FONT_WORKING;
}

bool a100_storage_is_ready(void) { return storage_ready; }

int a100_storage_capacity(uint64_t *available, uint64_t *total)
{
    struct statfs info = {0};
    if (bk_vfs_statfs("/", &info) || !info.f_bsize || !info.f_blocks ||
        info.f_bavail > info.f_blocks) return OPRT_COM_ERROR;
    *available = (uint64_t)info.f_bavail * info.f_bsize;
    *total = (uint64_t)info.f_blocks * info.f_bsize;
    return OPRT_OK;
}

static uint16_t id_crc16(const char *data, size_t length)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < length; ++i) {
        crc ^= (uint16_t)(uint8_t)data[i] << 8;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}
static bool id_hex(const char *text, size_t length)
{
    if (strlen(text) != length) return false;
    for (size_t i = 0; i < length; ++i)
        if (!((text[i] >= '0' && text[i] <= '9') || (text[i] >= 'A' && text[i] <= 'F'))) return false;
    return true;
}

static void factory_boot_info(void)
{
    uint8_t chip[32], count = sizeof(chip);
    if (tkl_system_get_hw_unique_id(chip, &count) == OPRT_OK && count <= sizeof(chip)) {
        for (unsigned i = 0; i < count; ++i)
            snprintf(s_chip_id + 2 * i, 3, "%02x", (unsigned)chip[i]);
    }
    for (unsigned i = 0; i < 16; ++i)
        snprintf(s_boot_id + 2 * i, 3, "%02x", (unsigned)(uint8_t)tal_system_get_random(256));
}

static void dispatch(char *line);

// The AP shell task (not the mailbox ISR) delivers the complete CP frame.
// Finish the command on this task before accepting the next frame, as on A200.
static int receive_byte(unsigned char byte)
{
    static char frame[289];
    static unsigned used;
    static uint32_t last;
    static bool discard;
    if (!used && byte != '@') return 0;
    uint32_t now = tal_system_get_millisecond();
    if (byte == '@') {
        used = 0;
        discard = false;
    } else if ((uint32_t)(now - last) > 1000U) {
        discard = true;
    }
    last = now;
    if (byte == '\n') {
        if (!discard) {
            if (used && frame[used - 1] == '\r') --used;
            frame[used] = 0;
            dispatch(frame);
        }
        used = 0;
    } else if (used >= sizeof(frame) - 1 || (byte != '\r' && (byte < 32 || byte > 126))) {
        discard = true;
    } else if (!discard) {
        frame[used++] = byte;
    }
    return 1;
}

static void reboot_after_receipt(TIMER_ID timer, void *arg)
{
    (void)timer;
    (void)arg;
    a100_media_prepare_shutdown("font-commit");
    tal_system_reset();
}

// The worker and shell share this lock. The atomic gate stays held between
// frames so a system reset can only claim it outside a transfer.
static bool font_enter(bool block)
{
    if (block) a100_font_diag('L', 0, 0);
    tal_mutex_lock(font_lock);
    if (block) a100_font_diag('M', 0, 0);
    // While the mutex is held only this task can release FONT_WORKING.
    // Reset can claim FONT_IDLE only. Do not issue an exclusive operation
    // on each block of a session which already owns the gate.
    unsigned state = __atomic_load_n(&font_access, __ATOMIC_ACQUIRE);
    if (state == FONT_WORKING) {
        if (block) a100_font_diag('S', 0, 0);
        return true;
    }
    if (state == FONT_IDLE && __atomic_compare_exchange_n(&font_access, &state, FONT_WORKING, false,
                                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return true;
    tal_mutex_unlock(font_lock);
    return false;
}

static void font_leave(void)
{
    if (!reboot_token[0] && !a100_font_import_active()) {
        // Also covers idle expiry in the worker with no final serial command.
        // Invalidate queued sleep requests before making the gate available.
        a100_idle_activity();
        __atomic_store_n(&font_access, FONT_IDLE, __ATOMIC_RELEASE);
    }
    tal_mutex_unlock(font_lock);
}

static const char *font_command(const char *cmd, const char *data, char answer[65])
{
    bool block = !strcmp(cmd, "FNDATA");
    if (!font_enter(block)) return "BUSY";
    if (block) a100_font_diag('G', 0, 0);
    const char *error = NULL;
    if (reboot_token[0]) {
        if (!strcmp(cmd, "FNREBOOT") && !strcmp(data, reboot_token))
            strcpy(answer, reboot_token);
        else
            error = "BUSY";
    } else {
        a100_idle_activity();
        if (block) a100_font_diag('I', 0, 0);
        error = a100_font_import_command(cmd, data, answer);
        if (!error && !strcmp(cmd, "FNREBOOT")) {
            if ((!reboot_timer && tal_sw_timer_create(reboot_after_receipt, NULL, &reboot_timer) != OPRT_OK) ||
                tal_sw_timer_start(reboot_timer, 1500, TAL_TIMER_ONCE) != OPRT_OK)
                error = "FONT_REBOOT";
            else
                strcpy(reboot_token, answer);
        }
    }
    if (block) a100_font_diag('U', 0, 0);
    font_leave();
    if (block) a100_font_diag('F', 0, 0);
    return error;
}

static void dispatch(char *line)
{
    if (strncmp(line, "@A100|", 6)) return;
    char *tail = strrchr(line, '|');
    if (tail <= line + 6 || !id_hex(tail+1, 4)) return;
    char check[5];
    snprintf(check, sizeof(check), "%04X", (unsigned)id_crc16(line+6, tail-line-6));
    if (strcmp(check, tail+1)) return;
    *tail = 0;
    char *parts[5] = {line+6};
    for (int i=1; i<5; ++i) {
        char *sep = strchr(parts[i-1], '|');
        if (!sep) return;
        *sep = 0;
        parts[i] = sep+1;
    }
    const char *seq=parts[1], *cmd=parts[2], *data=parts[4];
    if (strcmp(parts[0],"1") || !id_hex(seq,8) || strcmp(parts[3],"REQ") ||
        !*cmd || strlen(cmd)>12 || strspn(cmd,"ABCDEFGHIJKLMNOPQRSTUVWXYZ") != strlen(cmd) ||
        !*data || strlen(data) > (!strcmp(cmd,"FNDATA") ? 231 : 64) ||
        strspn(data,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:/-") != strlen(data)) return;

    bool block = !strcmp(cmd, "FNDATA");
    uint32_t tag = block ? (uint32_t)strtoul(seq, NULL, 16) : 0;
    if (block) a100_font_diag('P', tag, (uint32_t)strtoul(data, NULL, 16));
    char answer[65] = {0};
    const char *result = answer, *error = NULL;
    if (!strcmp(cmd,"FHELLO")) result = "A100-FACTORY/3";
    else if (!strcmp(cmd,"FBOOT")) result = s_boot_id;
    else if (!strcmp(cmd,"FCHIP") && *s_chip_id) result = s_chip_id;
    else if (!strcmp(cmd,"FID") || !strcmp(cmd,"FCHIP")) error = "NOT_READY";
    else if (!strncmp(cmd,"FN",2)) error = font_command(cmd,data,answer);
    else error = "UNSUPPORTED";
    char body[128], reply[160];
    int n = snprintf(body,sizeof(body),"1|%s|%s|%s|%s",seq,cmd,error?"ERR":"OK",error?error:result);
    if (n <= 0 || n >= (int)sizeof(body)) return;
    n = snprintf(reply,sizeof(reply),"\r\n@A100|%s|%04X\n",body,(unsigned)id_crc16(body,n));
    if (n > 0 && n < (int)sizeof(reply)) {
        if (block) a100_font_diag('B', tag, error ? UINT32_MAX : (uint32_t)strtoul(answer, NULL, 10));
        int posted = shell_log_raw_data((const uint8_t *)reply, (uint16_t)n);
        if (block) a100_font_diag('Q', tag, (uint32_t)posted);
    }
    if (!error && (!strcmp(cmd,"FNCOMMIT") || !strcmp(cmd,"FNABORT"))) a100_capacity_changed();
}

bool a100_font_take(a100_font_data_t *out)
{
    return fonts && tal_queue_fetch(fonts,out,0) == OPRT_OK;
}

bool a100_font_request(uint8_t language)
{
    return load_requests && language > A100_EN && language < A100_LANG_COUNT &&
           tal_queue_post(load_requests, &language, 0) == OPRT_OK;
}

static const char *const paths[A100_LANG_COUNT] = {
    NULL, A100_STORAGE_FONTS "/cn.ttf", A100_STORAGE_FONTS "/kr.ttf", A100_STORAGE_FONTS "/jp.ttf"
};

static int font_size(unsigned language)
{
    const char *path = paths[language];
    if (!storage_ready || tkl_faccess(path, 0)) return 0;
    int size = tkl_fgetsize(path);
    return size >= 12 && size <= 3 * 1024 * 1024 ? size : 0;
}

static void load_face(uint8_t language)
{
    a100_font_data_t face = {.language = language};
    if (!a100_font_import_active()) face.size = font_size(language);
    TUYA_FILE file = face.size ? tkl_fopen(paths[language], "rb") : NULL;
    if (file) {
        face.data = tal_psram_malloc(face.size);
        unsigned offset = 0;
        while (face.data && offset < face.size) {
            unsigned n = face.size - offset;
            int got = tkl_fread(face.data + offset, n > 4096 ? 4096 : n, file);
            if (got <= 0) break;
            offset += got;
        }
        tkl_fclose(file);
        if (face.data && offset != face.size) {
            tal_psram_free(face.data);
            face.data = NULL;
        }
    }
    if (tal_queue_post(fonts, &face, 0) != OPRT_OK && face.data) tal_psram_free(face.data);
}

static void font_worker(void *arg)
{
    (void)arg;
    uint8_t language;
    a100_font_data_t scan = {.available = 1};
    for (unsigned i = A100_CN; i < A100_LANG_COUNT; ++i)
        if (font_size(i)) scan.available |= 1u << i;
    tal_queue_post(fonts, &scan, 0);
    for (;;) {
        a100_font_diag('H', 1, 0);
        bool received = tal_queue_fetch(load_requests, &language, 1000) == OPRT_OK;
        if (!received && __atomic_load_n(&font_access, __ATOMIC_ACQUIRE) != FONT_WORKING) continue;
        a100_font_diag('H', 2, 0);
        if (!font_enter(false)) continue;
        a100_font_diag('H', 3, 0);
        if (received && !reboot_token[0]) load_face(language);
        font_leave(); // also expires an abandoned session
    }
}

void a100_font_uart_init(bool mounted)
{
    storage_ready = mounted && a100_font_import_recover();
    factory_boot_info();
    THREAD_CFG_T cfg = {.thrdname="a100_font",.stackDepth=12288,.priority=THREAD_PRIO_2};
    if (tal_mutex_create_init(&font_lock) ||
        tal_queue_create_init(&load_requests,sizeof(uint8_t),3) ||
        tal_queue_create_init(&fonts,sizeof(a100_font_data_t),1) ||
        tal_thread_create_and_start(&worker,NULL,NULL,font_worker,NULL,&cfg)) {
        PR_ERR("A100 font worker unavailable");
        return;
    }
    shell_set_a100_rx_hook(receive_byte);
    PR_NOTICE("A100 font V4 baud=921600 chunk=168 storage=%d direct=1 diag=3 sleep_guard=1",storage_ready);
}
#endif
