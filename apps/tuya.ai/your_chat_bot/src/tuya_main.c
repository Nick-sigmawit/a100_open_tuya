/**
 * @file tuya_main.c
 * @brief Implements main audio functionality for IoT device
 *
 * This source file provides the implementation of the main audio functionalities
 * required for an IoT device. It includes functionality for audio processing,
 * device initialization, event handling, and network communication. The
 * implementation supports audio volume control, data point processing, and
 * interaction with the Tuya IoT platform. This file is essential for developers
 * working on IoT applications that require audio capabilities and integration
 * with the Tuya IoT ecosystem.
 *
 * @copyright Copyright (c) 2021-2025 Tuya Inc. All Rights Reserved.
 *
 */

#include "tuya_cloud_types.h"

#include <assert.h>
#include "cJSON.h"
#include "tal_api.h"
#include "tuya_config.h"
#include "tuya_iot.h"
#include "tuya_iot_dp.h"
#include "netmgr.h"
#include "tkl_output.h"
#include "tkl_ota.h"
#include "tal_cli.h"
#include "tuya_authorize.h"
#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1)
#include "netconn_wifi.h"
#include "tkl_wifi.h"
#endif
#if defined(ENABLE_WIRED) && (ENABLE_WIRED == 1)
#include "netconn_wired.h"
#endif
#if defined(ENABLE_CELLULAR) && (ENABLE_CELLULAR == 1)
#include "netconn_cellular.h"
#endif
#if defined(ENABLE_LIBLWIP) && (ENABLE_LIBLWIP == 1)
#include "lwip_init.h"
#endif

#include "board_com_api.h"

#include "app_chat_bot.h"
#include "app_dp.h"
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
#include "a100_roles.h"
#endif
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
#include "a100_keys.h"
#include "a100_ui.h"
#include "a100_media.h"
#endif
#include "reset_netcfg.h"
#if defined(ENABLE_COMP_AI_DISPLAY) && (ENABLE_COMP_AI_DISPLAY == 1)
#include "ai_ui_manage.h"
#endif

#if defined(ENABLE_BATTERY) && (ENABLE_BATTERY == 1)
#include "app_battery.h"
#endif

#if defined(ENABLE_QRCODE) && (ENABLE_QRCODE == 1)
#include "qrencode_print.h"
#endif

/* Tuya device handle */
tuya_iot_client_t ai_client;

/* Tuya license information (uuid authkey) */
tuya_iot_license_t license;

#ifndef PROJECT_VERSION
#define PROJECT_VERSION "1.0.0"
#endif

/**
 * @brief user defined log output api, in this demo, it will use uart0 as log-tx
 *
 * @param str log string
 * @return void
 */
void user_log_output_cb(const char *str)
{
    tal_uart_write(TUYA_UART_NUM_0, (const uint8_t *)str, strlen(str));
}

/**
 * @brief user defined upgrade notify callback, it will notify device a OTA request received
 *
 * @param client device info
 * @param upgrade the upgrade request info
 * @return void
 */
void user_upgrade_notify_on(tuya_iot_client_t *client, cJSON *upgrade)
{
    PR_INFO("----- Upgrade information -----");
    if (!upgrade) {
        PR_WARN("upgrade JSON is NULL");
        return;
    }

    cJSON *type_item    = cJSON_GetObjectItem(upgrade, "type");
    cJSON *version_item = cJSON_GetObjectItem(upgrade, "version");
    cJSON *size_item    = cJSON_GetObjectItem(upgrade, "size");
    cJSON *md5_item     = cJSON_GetObjectItem(upgrade, "md5");
    cJSON *hmac_item    = cJSON_GetObjectItem(upgrade, "hmac");
    cJSON *url_item     = cJSON_GetObjectItem(upgrade, "url");
    cJSON *https_item   = cJSON_GetObjectItem(upgrade, "httpsUrl");

    PR_INFO("OTA Channel: %d", cJSON_IsNumber(type_item) ? type_item->valueint : -1);
    PR_INFO("Version: %s", cJSON_IsString(version_item) ? version_item->valuestring : "N/A");
    PR_INFO("Size: %s", cJSON_IsString(size_item) ? size_item->valuestring : "N/A");
    PR_INFO("MD5: %s", cJSON_IsString(md5_item) ? md5_item->valuestring : "N/A");
    PR_INFO("HMAC: %s", cJSON_IsString(hmac_item) ? hmac_item->valuestring : "N/A");
    PR_INFO("URL: %s", cJSON_IsString(url_item) ? url_item->valuestring : "N/A");
    PR_INFO("HTTPS URL: %s", cJSON_IsString(https_item) ? https_item->valuestring : "N/A");
}

/**
 * @brief user defined event handler
 *
 * @param client device info
 * @param event the event info
 * @return void
 */
void user_event_handler_on(tuya_iot_client_t *client, tuya_event_msg_t *event)
{
    PR_DEBUG("Tuya Event ID:%d(%s)", event->id, EVENT_ID2STR(event->id));
    PR_INFO("Device Free heap %d", tal_system_get_free_heap_size());

    switch (event->id) {
    case TUYA_EVENT_BIND_START:
        PR_INFO("Device Bind Start!");

#if defined(ENABLE_COMP_AI_DISPLAY) && (ENABLE_COMP_AI_DISPLAY == 1)
        ai_ui_disp_msg(AI_UI_DISP_NETCFG_BEGIN, NULL, 0);
#endif

#if defined(ENABLE_COMP_AI_AUDIO) && (ENABLE_COMP_AI_AUDIO == 1)
        ai_audio_player_alert(AI_AUDIO_ALERT_NETWORK_CFG);
#endif

        break;

    /* Print the QRCode for Tuya APP bind */
    case TUYA_EVENT_DIRECT_MQTT_CONNECTED: {
#if defined(ENABLE_QRCODE) && (ENABLE_QRCODE == 1)
        char buffer[255];
        sprintf(buffer, "https://smartapp.tuya.com/s/p?p=%s&uuid=%s&v=2.0", TUYA_PRODUCT_ID, license.uuid);
        qrcode_string_output(buffer, user_log_output_cb, 0);
#endif
    } break;

    case TUYA_EVENT_BIND_TOKEN_ON:
#if defined(ENABLE_COMP_AI_DISPLAY) && (ENABLE_COMP_AI_DISPLAY == 1)
        ai_ui_disp_msg(AI_UI_DISP_NETCFG_TOKEN_RECEIVED, NULL, 0);
#endif
        break;

    /* MQTT with tuya cloud is connected, device online */
    case TUYA_EVENT_MQTT_CONNECTED:
        PR_INFO("Device MQTT Connected!");

#if defined(ENABLE_COMP_AI_DISPLAY) && (ENABLE_COMP_AI_DISPLAY == 1)
        ai_ui_disp_msg(AI_UI_DISP_NETCFG_COMPLETE, NULL, 0);
#endif

        app_dp_connected(client);
        app_chat_bot_set_online(TRUE); // cloud online -> AP associated, allow ULP descent
        break;

    /* MQTT with tuya cloud is disconnected, device offline */
    case TUYA_EVENT_MQTT_DISCONNECT:
        PR_INFO("Device MQTT DisConnected!");
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
        a100_exit_chat();
#endif
        app_chat_bot_set_online(FALSE); // offline -> pin ACTIVE
        break;

    /* RECV upgrade request */
    case TUYA_EVENT_UPGRADE_NOTIFY:
        user_upgrade_notify_on(client, event->value.asJSON);
        break;

    /* Sync time with tuya Cloud */
    case TUYA_EVENT_TIMESTAMP_SYNC:
        PR_INFO("Sync timestamp:%d", event->value.asInteger);
        tal_event_publish("app.time.sync", NULL);
        break;

    case TUYA_EVENT_RESET: {
        tuya_reset_type_t reset_type = (tuya_reset_type_t)event->value.asInteger;
        PR_INFO("Device Reset:%d", reset_type);
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
        if (a100_system_resetting()) a100_roles_reset();
        a100_check_auth_kv("sdk-reset");
#endif

#if defined(ENABLE_COMP_AI_DISPLAY) && (ENABLE_COMP_AI_DISPLAY == 1)
        ai_ui_disp_msg(AI_UI_DISP_NETCFG_RESET, NULL, 0);
#endif

        // TUYA_RESET_TYPE_FACTORY, TUYA_RESET_TYPE_REMOTE_FACTORY, TUYA_RESET_TYPE_DATA_FACTORY
        // Need remove the device application data from the kv store
    } break;
    case TUYA_EVENT_RESET_COMPLETE: {
        PR_INFO("Device Reset Complete!");

#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
        a100_check_auth_kv("sdk-complete");
        // The SDK has completed unbinding. Clear saved station credentials before reboot.
        if (a100_identity_ready()) netmgr_conn_set(NETCONN_WIFI, NETCONN_CMD_RESET, NULL);
        if (a100_pairing_only()) {
            a100_check_auth_kv("key-complete");
            a100_pairing_finish();
            break; // SDK STATE_RESTART restarts the client only.
        }
        a100_check_auth_kv("before-reboot");
        a100_media_prepare_restart("sdk-reset");
#endif
        // Restart the device
        tal_system_reset();
    } break;

    /* RECV OBJ DP */
    case TUYA_EVENT_DP_RECEIVE_OBJ: {
        app_dp_receive(event->value.dpobj);
    } break;

    case TUYA_EVENT_DP_RECEIVE_RAW:
        // No raw DP is defined for this product.
        break;

    default:
        break;
    }
}

/**
 * @brief user defined network check callback, it will check the network every 1sec,
 *        in this demo it alwasy return ture due to it's a wired demo
 *
 * @return true
 * @return false
 */
bool user_network_check(void)
{
    netmgr_status_e status = NETMGR_LINK_DOWN;
    netmgr_conn_get(NETCONN_AUTO, NETCONN_CMD_STATUS, &status);
    return status == NETMGR_LINK_DOWN ? false : true;
}

/* Platform OTA callbacks injected into core; without them tal_ota_* reports
 * OPRT_NOT_SUPPORTED. */
static const TAL_OTA_CBS_T s_ota_cbs = {
    .start_notify = tkl_ota_start_notify,
    .data_process = tkl_ota_data_process,
    .end_notify   = tkl_ota_end_notify,
};

#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
// Read only, before any OTP fallback can repopulate KV. Never log credential bytes.
static int auth_record_status(const char *key, size_t min_len, size_t max_len)
{
    uint8_t *data = NULL;
    size_t len = 0;
    int rc = tal_kv_get(key, &data, &len);
    if (rc == OPRT_OK && (!data || (len != min_len && len != max_len))) rc = OPRT_INVALID_PARM;
    if (data) tal_kv_free(data);
    return rc;
}

static unsigned auth_state = A100_AUTH_ERROR;

a100_auth_state_t a100_auth_state(void)
{
    return (a100_auth_state_t)__atomic_load_n(&auth_state, __ATOMIC_ACQUIRE);
}

static void auth_cli_result(bool verified)
{
    if (!verified) {
        __atomic_store_n(&auth_state, A100_AUTH_ERROR, __ATOMIC_RELEASE);
        return;
    }
    tal_cli_echo("Authorization verified. Restarting...\r\n");
    tal_system_sleep(1500);
    a100_media_prepare_shutdown("authorization");
    tal_system_reset();
}

void a100_check_auth_kv(const char *stage)
{
    int uuid_rc = auth_record_status("UUID_TUYAOPEN", 16, 20);
    int key_rc = auth_record_status("AUTHKEY_TUYAOPEN", 32, 32);
    if (!strcmp(stage, "boot") && uuid_rc == OPRT_NOT_FOUND && key_rc == OPRT_NOT_FOUND)
        __atomic_store_n(&auth_state, A100_AUTH_MISSING, __ATOMIC_RELEASE);
    PR_NOTICE("A100 KV auth stage=%s uuid_rc=%d key_rc=%d", stage, uuid_rc, key_rc);
}

static bool identity_ready;
bool a100_identity_ready(void) { return identity_ready; }
#endif

void user_main(void)
{
    int ret = OPRT_OK;

    //! open iot development kit runtim init
#if defined(ENABLE_EXT_RAM) && (ENABLE_EXT_RAM == 1)
    cJSON_InitHooks(&(cJSON_Hooks){.malloc_fn = tal_psram_malloc, .free_fn = tal_psram_free});
#else
    cJSON_InitHooks(&(cJSON_Hooks){.malloc_fn = tal_malloc, .free_fn = tal_free});
#endif

    tal_log_init(TAL_LOG_LEVEL_DEBUG, 1024, (TAL_LOG_OUTPUT_CB)tkl_log_output);

    PR_NOTICE("Application information:");
    PR_NOTICE("Project name:        %s", PROJECT_NAME);
    PR_NOTICE("App version:         %s", PROJECT_VERSION);
    PR_NOTICE("Product ID:          %s", TUYA_PRODUCT_ID);
    PR_NOTICE("Compile time:        %s", __DATE__);
    PR_NOTICE("TuyaOpen version:    %s", OPEN_VERSION);
    PR_NOTICE("TuyaOpen commit-id:  %s", OPEN_COMMIT);
    PR_NOTICE("Platform chip:       %s", PLATFORM_CHIP);
    PR_NOTICE("Platform board:      %s", PLATFORM_BOARD);
    PR_NOTICE("Platform commit-id:  %s", PLATFORM_COMMIT);

    tal_kv_cfg_t kv_cfg = {
        .seed = "vmlkasdh93dlvlcy",
        .key  = "dflfuap134ddlduq",
    };
    ret = tal_kv_init(&kv_cfg);
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    if (ret != OPRT_OK) {
        PR_ERR("A100 KV unavailable, retrying without erasing");
        tal_system_sleep(300);
        ret = tal_kv_init(&kv_cfg);
    }
    if (ret != OPRT_OK) {
        PR_ERR("A100 KV unavailable, storage left intact; check flash and restart");
        return;
    }
#endif
    tal_sw_timer_init();
    tal_workq_init();
    tal_time_service_init();
    tal_cli_init();
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    tuya_authorize_set_cli_result_cb(auth_cli_result);
#endif
    tuya_authorize_init();

    /* Register before the cloud connection so OTA commands reach the platform. */
    tal_ota_register_cbs(&s_ota_cbs);

#if !BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    reset_netconfig_start(); // A100 deep sleep uses reboot, never count it towards unbinding.
#endif

#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    a100_check_auth_kv("boot");
#endif
    ret = tuya_authorize_read(&license);
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    if (ret != OPRT_OK) {
        tal_system_sleep(300);
        ret = tuya_authorize_read(&license);
    }
#if defined(A100_SAMPLE_UUID) || defined(A100_SAMPLE_AUTHKEY)
    identity_ready = ret == OPRT_OK;
#else
    identity_ready = true;
#endif
    if (identity_ready) __atomic_store_n(&auth_state, A100_AUTH_READY, __ATOMIC_RELEASE);
#endif
    if (ret != OPRT_OK) {
        license.uuid    = TUYA_OPENSDK_UUID;
        license.authkey = TUYA_OPENSDK_AUTHKEY;
        PR_WARN("Replace the TUYA_OPENSDK_UUID and TUYA_OPENSDK_AUTHKEY contents, otherwise the demo cannot work.\n \
                Visit https://platform.tuya.com/purchase/index?type=6 to get the open-sdk uuid and authkey.");
    }

    /* Initialize Tuya device configuration */
    ret = tuya_iot_init(&ai_client, &(const tuya_iot_config_t){
                                        .software_ver = PROJECT_VERSION,
                                        .productkey   = TUYA_PRODUCT_ID,
                                        .uuid         = license.uuid,
                                        .authkey      = license.authkey,
                                        // .firmware_key      = TUYA_DEVICE_FIRMWAREKEY,
                                        .event_handler = user_event_handler_on,
                                        .network_check = user_network_check,
                                    });
    assert(ret == OPRT_OK);

#if defined(ENABLE_LIBLWIP) && (ENABLE_LIBLWIP == 1)
    TUYA_LwIP_Init();
#endif

    // network init
    netmgr_type_e type = 0;
#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1)
    type |= NETCONN_WIFI;
#endif
#if defined(ENABLE_WIRED) && (ENABLE_WIRED == 1)
    type |= NETCONN_WIRED;
#endif
#if defined(ENABLE_CELLULAR) && (ENABLE_CELLULAR == 1)
    type |= NETCONN_CELLULAR;
#endif
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    // Keep local services and serial provisioning available without advertising a demo identity.
    if (identity_ready) {
#endif
    netmgr_init(type);
#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1)
    netmgr_conn_set(NETCONN_WIFI, NETCONN_CMD_NETCFG, &(netcfg_args_t){.type = NETCFG_TUYA_BLE | NETCFG_TUYA_WIFI_AP});
#endif

#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    } else {
        PR_ERR("A100 AUTH MISSING: BLE/AP disabled, restore original authorization via serial then reboot");
    }
#endif
    PR_DEBUG("tuya_iot_init success");

    ret = board_register_hardware();
    if (ret != OPRT_OK) {
        PR_ERR("board_register_hardware failed");
    }

    if (app_dp_init() != OPRT_OK) {
        PR_ERR("DP initialization failed");
        return;
    }

#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    if (a100_roles_init() != OPRT_OK) {
        PR_ERR("A100 role initialization failed");
    }
#endif
    ret = app_chat_bot_init();
    if (ret != OPRT_OK) {
        PR_ERR("app_chat_bot_init failed");
    }

#if defined(ENABLE_BATTERY) && (ENABLE_BATTERY == 1)
    ret = app_battery_init();
    if (ret != OPRT_OK) {
        PR_ERR("app_battery_init failed");
    }
#endif

#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    // Role KV may have been restored before the UI queue existed.
    if (ret == OPRT_OK) a100_roles_action(NULL, 0);
#endif
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    if (!identity_ready) return;
#endif
    /* Start tuya iot task */
    tuya_iot_start(&ai_client);

#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1) && \
    !(defined(ENABLE_APP_LOWPOWER) && (ENABLE_APP_LOWPOWER == 1))
    /* With app low-power enabled, app_chat_bot_init manages Wi-Fi power saving per chat mode. */
    tkl_wifi_set_lp_mode(0, 0);
#endif

#if !BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    reset_netconfig_check(); // A100 deep sleep uses reboot, never count it towards unbinding.
#endif

    for (;;) {
        /* Loop to receive packets, and handles client keepalive */
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
        a100_pairing_poll();
#endif
        tuya_iot_yield(&ai_client);
    }
}

/**
 * @brief main
 *
 * @param argc
 * @param argv
 * @return void
 */
#if OPERATING_SYSTEM == SYSTEM_LINUX
void main(int argc, char *argv[])
{
    user_main();
}
#else

/* Tuya thread handle */
static THREAD_HANDLE ty_app_thread = NULL;

/**
 * @brief  task thread
 *
 * @param[in] arg:Parameters when creating a task
 * @return none
 */
static void tuya_app_thread(void *arg)
{
    user_main();

    tal_thread_delete(ty_app_thread);
    ty_app_thread = NULL;
}

void tuya_app_main(void)
{
    THREAD_CFG_T thrd_param = {0};
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    thrd_param.stackDepth   = 8192; // includes synchronous LittleFS mount
#else
    thrd_param.stackDepth   = 4096;
#endif
    thrd_param.priority     = 4;
    thrd_param.thrdname     = "tuya_app_main";
    /* Stack must be internal DRAM: esp_partition_mmap / flash pause cache (ESP-SR) asserts
     * esp_task_stack_is_sane_cache_disabled() — PSRAM stacks fail that check (see IDF cache_utils.c). */
    tal_thread_create_and_start(&ty_app_thread, NULL, NULL, tuya_app_thread, NULL, &thrd_param);
}
#endif
