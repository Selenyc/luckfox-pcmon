/*
 * history.h - 固定长度的环形缓冲区，保存最近 HIST_LEN 个采样值（画曲线用）
 *
 * 写满后新数据覆盖最旧的；读取时 index 0 是最旧的一个。
 * 某一秒没有数据（比如 Afterburner 没开，没有 CPU 温度）就 push 一个 HIST_NONE，
 * 画曲线时在这里断开，而不是画成 0。
 */
#ifndef HISTORY_H
#define HISTORY_H

#include <stdint.h>

#define HIST_LEN 60
#define HIST_NONE 255 /* 这一格没有数据 */

typedef struct {
    uint8_t v[HIST_LEN]; /* 0~100，或 HIST_NONE */
    int head;            /* 下一个写入位置 */
    int count;           /* 已有数据个数，最多 HIST_LEN */
} history_t;

void hist_init(history_t *h);
void hist_push(history_t *h, int value); /* 超出 0~100 的值会被截到范围内 */
void hist_push_none(history_t *h);       /* 这一格没有数据 */
int hist_count(const history_t *h);
/* i 从 0（最旧）到 count-1（最新），越界返回 -1，没有数据的格返回 HIST_NONE */
int hist_get(const history_t *h, int i);

#endif
