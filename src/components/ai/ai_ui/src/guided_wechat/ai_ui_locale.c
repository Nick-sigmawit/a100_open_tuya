/**
 * @file ai_ui_locale.c
 * @brief Runtime language preference shared by all AI UI variants.
 */

#include "tal_api.h"
#include "tal_kv.h"
#include "ai_ui_locale.h"

#define AI_UI_LOCALE_KEY "guided_wechat_lang"

// Keep the existing KV encoding: 0 Chinese, 1 English, 2 Korean, 3 Japanese.
static unsigned sg_locale;

bool ai_ui_locale_load(void)
{
    uint8_t *value = NULL;
    size_t len = 0;
    OPERATE_RET rt;

    sg_locale = 0;
    rt = tal_kv_get(AI_UI_LOCALE_KEY, &value, &len);
    if (rt != OPRT_OK || value == NULL || len == 0) {
        if (value != NULL) {
            tal_kv_free(value);
        }
        return false;
    }

    sg_locale = value[0] >= '0' && value[0] <= '3' ? value[0] - '0' : 0;
    tal_kv_free(value);
    return true;
}

bool ai_ui_locale_is_english(void)
{
    return sg_locale == 1;
}

void ai_ui_locale_set_english(bool english)
{
    ai_ui_locale_set_index(english ? 1 : 0);
}

unsigned ai_ui_locale_index(void)
{
    return sg_locale;
}

void ai_ui_locale_set_index(unsigned index)
{
    if (index > 3) return;
    uint8_t value = '0' + index;
    sg_locale = index;
    if (OPRT_OK != tal_kv_set(AI_UI_LOCALE_KEY, &value, 1)) {
        PR_WARN("AI UI language save failed");
    }
}

const char *ai_ui_locale_tr(const char *zh, const char *en)
{
    return ai_ui_locale_is_english() ? en : zh;
}
