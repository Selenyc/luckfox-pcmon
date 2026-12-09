/*
 * ui.h - 在帧缓冲上画界面（只画，不刷屏；画完由调用方 lcd_flush）
 */
#ifndef UI_H
#define UI_H

#include "history.h"
#include "protocol.h"

/* 状态界面要用到的全部数据 */
typedef struct {
    const hw_status_t *hw;
    const sensors_t *sens;     /* 功耗/频率/风扇；NULL 表示没收到或已过期，显示 "--" */
    const history_t *cpu_use;  /* 最近 60 次占用 %，画在上面的曲线区 */
    const history_t *gpu_use;
    const history_t *cpu_temp; /* 最近 60 次温度 ℃，画在下面的曲线区 */
    const history_t *gpu_temp;
    int cpu_alarm;             /* 温度告警等级 0/1/2，决定温度数字的颜色 */
    int gpu_alarm;
    int stale;                 /* 1 = 数据过期（断线），全部变灰、底部红字 */
    const char *footer;
} ui_view_t;

/* 还没收到过数据时的等待界面 */
void ui_draw_waiting(const char *listen_text);

/* 硬件状态界面 */
void ui_draw_status(const ui_view_t *v);

#endif
