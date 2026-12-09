#include "alarm.h"
#include <stdint.h>

void alarm_init(alarm_t *a, int warn, int hot, int hyst)
{
    a->warn = warn;
    a->hot = hot;
    a->hyst = hyst;
    a->level = 0;
}

int alarm_update(alarm_t *a, int t, int has_value)
{
    if (!has_value) {
        a->level = 0;
        return 0;
    }
    /* 先看要不要升级：直接按阈值算出"应该至少是几级" */
    int up = t >= a->hot ? 2 : t >= a->warn ? 1 : 0;
    if (up > a->level) {
        a->level = up;
        return a->level;
    }
    /* 再看要不要降级：每一级都要低于"该级阈值 - 回差"才降。可能一次降两级 */
    if (a->level == 2 && t < (int64_t)a->hot - a->hyst)
        a->level = 1;
    if (a->level == 1 && t < (int64_t)a->warn - a->hyst)
        a->level = 0;
    return a->level;
}
