/*
 * alarm.h - 温度告警，带回差（hysteresis）
 *
 * 等级：0 正常，1 偏高（黄），2 过热（红）。
 * 升级：温度一到阈值立刻升级。
 * 降级：温度要降到"阈值 - 回差"以下才降。
 * 为什么要回差：温度在阈值附近上下抖（74.9、75.1、74.8……）时，没有回差颜色会每秒闪一次；
 * 有了回差，到 75 变黄后要降到 72 以下才变回白。
 * 没有数据（传感器读不到）时复位成 0，下次有数据重新判断。
 */
#ifndef ALARM_H
#define ALARM_H

typedef struct {
    int warn; /* 偏高阈值 ℃ */
    int hot;  /* 过热阈值 ℃ */
    int hyst; /* 回差 ℃ */
    int level;
} alarm_t;

void alarm_init(alarm_t *a, int warn, int hot, int hyst);

/* 输入当前温度（℃），has_value=0 表示没有数据；返回新的等级 */
int alarm_update(alarm_t *a, int temp_c, int has_value);

#endif
