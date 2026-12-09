#include "history.h"

#include <string.h>

void hist_init(history_t *h)
{
    memset(h, 0, sizeof(*h));
}

static void put(history_t *h, uint8_t v)
{
    h->v[h->head] = v;
    h->head = (h->head + 1) % HIST_LEN;
    if (h->count < HIST_LEN)
        h->count++;
}

void hist_push(history_t *h, int value)
{
    if (value < 0) value = 0;
    if (value > 100) value = 100;
    put(h, (uint8_t)value);
}

void hist_push_none(history_t *h)
{
    put(h, HIST_NONE);
}

int hist_count(const history_t *h)
{
    return h->count;
}

int hist_get(const history_t *h, int i)
{
    if (i < 0 || i >= h->count)
        return -1;
    /* 最旧的数据在 head - count 处（加 HIST_LEN 防止负数取模） */
    int start = (h->head - h->count + HIST_LEN) % HIST_LEN;
    return h->v[(start + i) % HIST_LEN];
}
