#include "ui.h"

#include <stdio.h>
#include <string.h>

#include "font.h"
#include "lcd.h"

#define C_BG RGB565(0, 0, 0)
#define C_TEXT RGB565(255, 255, 255)
#define C_LABEL RGB565(140, 140, 140)
#define C_DIM RGB565(90, 90, 90)
#define C_TITLE RGB565(0, 200, 255)
#define C_BAR_BG RGB565(40, 40, 40)
#define C_GREEN RGB565(0, 200, 80)
#define C_YELLOW RGB565(255, 200, 0)
#define C_RED RGB565(255, 50, 50)
#define C_CPU_LINE RGB565(0, 200, 255)
#define C_GPU_LINE RGB565(255, 140, 0)
#define C_GRID RGB565(60, 60, 60)

/* 布局（竖屏 240x320，y 坐标）
 *   0 CPU 大字 / 32 功耗频率小字 / 49 进度条
 *  58 GPU 大字 / 90 功耗频率风扇 / 107 进度条
 * 116 MEM / 140 VRAM / 164 图例
 * 182 占用曲线（高 40）/ 226 温度曲线（高 40）
 * 270 网速 / 302 底部状态 */
#define Y_CPU 0
#define Y_GPU 58
#define Y_MEM 116
#define Y_VRAM 140
#define Y_LEGEND 164
#define USE_TOP 182
#define TEMP_TOP 226
#define CHART_H 40
#define Y_NET 270
#define Y_FOOTER 302

/* 温度曲线的纵轴范围和参考线（℃） */
#define TEMP_LO 30
#define TEMP_HI 100
#define TEMP_GUIDE 75

enum { SMALL, BIG };

static int char_w(int size) { return size == BIG ? 16 : 8; }

static int text_width(const char *s, int size)
{
    return (int)strlen(s) * char_w(size);
}

/* 画一行 ASCII 文字，背景透明 */
static void draw_text(int x, int y, const char *s, uint16_t color, int size)
{
    for (; *s; s++, x += char_w(size)) {
        unsigned char c = (unsigned char)*s;
        if (c < FONT_FIRST || c > FONT_LAST)
            c = '?';
        int idx = c - FONT_FIRST;
        if (size == BIG) {
            for (int row = 0; row < 32; row++)
                for (int col = 0; col < 16; col++)
                    if (font_16x32[idx][row] & (0x8000 >> col))
                        fb_pixel(x + col, y + row, color);
        } else {
            for (int row = 0; row < 16; row++)
                for (int col = 0; col < 8; col++)
                    if (font_8x16[idx][row] & (0x80 >> col))
                        fb_pixel(x + col, y + row, color);
        }
    }
}

static void draw_text_right(int right, int y, const char *s, uint16_t color, int size)
{
    draw_text(right - text_width(s, size), y, s, color, size);
}

static uint16_t level_color(int pct)
{
    return pct < 60 ? C_GREEN : pct < 85 ? C_YELLOW : C_RED;
}

/* 进度条，pct_x10 是千分比 */
static void draw_bar(int y, int h, int pct_x10, int stale)
{
    if (pct_x10 < 0) pct_x10 = 0;
    if (pct_x10 > 1000) pct_x10 = 1000;
    fb_rect(0, y, LCD_W, h, C_BAR_BG);
    fb_rect(0, y, LCD_W * pct_x10 / 1000, h, stale ? C_DIM : level_color(pct_x10 / 10));
}

/* 大区块（CPU/GPU），高 55：
 *   第 1 行大字：标签、温度（按告警等级变色）、右边占用
 *   第 2 行小字：功耗、频率等
 *   最下面 6 像素进度条 */
static void draw_big_section(int y, const char *label, const char *temp, uint16_t temp_color,
                             const char *value, const char *sub, int pct_x10, int stale)
{
    draw_text(0, y, label, C_LABEL, BIG);
    draw_text(text_width(label, BIG) + 16, y, temp, stale ? C_DIM : temp_color, BIG);
    draw_text_right(LCD_W, y, value, stale ? C_DIM : C_TEXT, BIG);
    draw_text(0, y + 32, sub, stale ? C_DIM : C_LABEL, SMALL);
    draw_bar(y + 49, 6, pct_x10, stale);
}

/* 小区块（MEM/VRAM）：一行小字 + 4 像素进度条，高 22 */
static void draw_small_section(int y, const char *label, const char *detail, const char *value,
                               int pct_x10, int stale)
{
    draw_text(0, y, label, C_LABEL, SMALL);
    draw_text(48, y, detail, stale ? C_DIM : C_LABEL, SMALL);
    draw_text_right(LCD_W, y, value, stale ? C_DIM : C_TEXT, SMALL);
    draw_bar(y + 18, 4, pct_x10, stale);
}

/* Bresenham 画线，线宽 2（多画下面一行），在小屏上更清楚 */
static void draw_line(int x0, int y0, int x1, int y1, uint16_t color)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0; /* 负数 */
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        fb_pixel(x0, y0, color);
        fb_pixel(x0, y0 + 1, color);
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

/* 一个曲线区：纵轴 lo（底）~ hi（顶），超出的值贴边画 */
typedef struct {
    int top, h, lo, hi;
} chart_t;

/* 数值 -> 曲线区域里的 y（留 1 像素给线宽） */
static int chart_y(const chart_t *c, int v)
{
    if (v < c->lo) v = c->lo;
    if (v > c->hi) v = c->hi;
    return c->top + (c->h - 2) * (c->hi - v) / (c->hi - c->lo);
}

/* 一条曲线：最新的点在最右边，数据不满 60 个时左边空着；
 * 遇到"没有数据"的格就断开，不把它画成 0 */
static void draw_series(const chart_t *c, const history_t *h, uint16_t color)
{
    int n = hist_count(h);
    int px = -1, py = -1;
    for (int i = 0; i < n; i++) {
        int v = hist_get(h, i);
        if (v == HIST_NONE) {
            px = -1;
            continue;
        }
        int slot = HIST_LEN - n + i; /* 在 60 格里的位置 */
        int x = slot * (LCD_W - 1) / (HIST_LEN - 1);
        int y = chart_y(c, v);
        if (px >= 0)
            draw_line(px, py, x, y, color);
        else
            fb_pixel(x, y, color);
        px = x;
        py = y;
    }
}

/* 画一个曲线区：上下边框、参考值处的虚线、左上角标题、两条曲线（GPU 先画，CPU 叠在上面） */
static void draw_chart(const chart_t *c, int guide, const char *title, const history_t *cpu,
                       const history_t *gpu, int stale)
{
    fb_rect(0, c->top - 1, LCD_W, 1, C_GRID);
    fb_rect(0, c->top + c->h, LCD_W, 1, C_GRID);
    int gy = chart_y(c, guide);
    for (int x = 0; x < LCD_W; x += 4)
        fb_rect(x, gy, 2, 1, C_GRID);
    draw_text(0, c->top, title, C_DIM, SMALL);
    draw_series(c, gpu, stale ? C_DIM : C_GPU_LINE);
    draw_series(c, cpu, stale ? C_DIM : C_CPU_LINE);
}

static uint16_t alarm_color(int level)
{
    return level >= 2 ? C_RED : level == 1 ? C_YELLOW : C_TEXT;
}

/* "52W 5615MHz"，没有数据的项显示 "--" */
static void fmt_power_clock(char *buf, size_t n, uint16_t power_x10, uint16_t clock_mhz)
{
    char pw[12], ck[12];
    if (power_x10 == NO_U16)
        snprintf(pw, sizeof(pw), "--W");
    else
        snprintf(pw, sizeof(pw), "%uW", ((unsigned)power_x10 + 5) / 10);
    if (clock_mhz == NO_U16)
        snprintf(ck, sizeof(ck), "--MHz");
    else
        snprintf(ck, sizeof(ck), "%uMHz", (unsigned)clock_mhz);
    snprintf(buf, n, "%s %s", pw, ck);
}

/* KB/s 格式化成 "123K" 或 "12.3M" */
static void fmt_rate(char *buf, size_t n, uint32_t kbs)
{
    if (kbs < 1000)
        snprintf(buf, n, "%uK/s", (unsigned)kbs);
    else if (kbs < 1024 * 100)
        snprintf(buf, n, "%.1fM/s", kbs / 1024.0);
    else
        snprintf(buf, n, "%uM/s", (unsigned)(kbs / 1024));
}

static int pct_x10_of(uint32_t used, uint32_t total)
{
    if (!total) return 0;
    if (used >= total) return 1000;
    return (int)((uint64_t)used * 1000 / total);
}

void ui_draw_waiting(const char *listen_text)
{
    fb_fill(C_BG);
    draw_text(0, 4, "PC MONITOR", C_TITLE, SMALL);
    const char *msg = "WAITING";
    draw_text((LCD_W - text_width(msg, BIG)) / 2, 120, msg, C_TEXT, BIG);
    msg = "FOR PC...";
    draw_text((LCD_W - text_width(msg, BIG)) / 2, 156, msg, C_TEXT, BIG);
    draw_text((LCD_W - text_width(listen_text, SMALL)) / 2, 210, listen_text, C_LABEL, SMALL);
}

void ui_draw_status(const ui_view_t *v)
{
    const hw_status_t *hw = v->hw;
    const sensors_t *s = v->sens;
    int stale = v->stale;
    char value[24], detail[24], temp[12], sub[40];
    uint16_t text = stale ? C_DIM : C_TEXT;

    fb_fill(C_BG);

    /* CPU：温度来自电脑端的 Afterburner，没开就显示 "--C" */
    snprintf(value, sizeof(value), "%u.%u%%", hw->cpu_pct_x10 / 10, hw->cpu_pct_x10 % 10);
    if (hw->cpu_temp_x10 != NO_CPU_TEMP)
        snprintf(temp, sizeof(temp), "%uC", ((unsigned)hw->cpu_temp_x10 + 5) / 10);
    else
        snprintf(temp, sizeof(temp), "--C");
    fmt_power_clock(sub, sizeof(sub), s ? s->cpu_power_x10 : NO_U16, s ? s->cpu_clock_mhz : NO_U16);
    draw_big_section(Y_CPU, "CPU", temp, alarm_color(v->cpu_alarm), value, sub, hw->cpu_pct_x10, stale);

    /* GPU */
    snprintf(value, sizeof(value), "%u%%", hw->gpu_pct);
    if (hw->gpu_temp_c != NO_GPU_TEMP)
        snprintf(temp, sizeof(temp), "%uC", hw->gpu_temp_c);
    else
        snprintf(temp, sizeof(temp), "--C");
    fmt_power_clock(detail, sizeof(detail), s ? s->gpu_power_x10 : NO_U16, s ? s->gpu_clock_mhz : NO_U16);
    if (s && s->gpu_fan_pct != NO_U8)
        snprintf(sub, sizeof(sub), "%s FAN %u%%", detail, s->gpu_fan_pct);
    else
        snprintf(sub, sizeof(sub), "%s FAN --", detail);
    draw_big_section(Y_GPU, "GPU", temp, alarm_color(v->gpu_alarm), value, sub, hw->gpu_pct * 10, stale);

    /* 内存 */
    int mem = pct_x10_of(hw->mem_used_mb, hw->mem_total_mb);
    snprintf(value, sizeof(value), "%d%%", (mem + 5) / 10);
    snprintf(detail, sizeof(detail), "%.1f/%.0fG", hw->mem_used_mb / 1024.0, hw->mem_total_mb / 1024.0);
    draw_small_section(Y_MEM, "MEM", detail, value, mem, stale);

    /* 显存 */
    int vram = pct_x10_of(hw->vram_used_mb, hw->vram_total_mb);
    snprintf(value, sizeof(value), "%d%%", (vram + 5) / 10);
    snprintf(detail, sizeof(detail), "%.1f/%.0fG", hw->vram_used_mb / 1024.0, hw->vram_total_mb / 1024.0);
    draw_small_section(Y_VRAM, "VRAM", detail, value, vram, stale);

    /* 图例 + 两个曲线区：上面占用 0~100%（虚线 50%），下面温度 30~100℃（虚线 75℃） */
    draw_text(0, Y_LEGEND, "60s", C_LABEL, SMALL);
    draw_text(LCD_W - 8 * 8, Y_LEGEND, "CPU", stale ? C_DIM : C_CPU_LINE, SMALL);
    draw_text(LCD_W - 3 * 8, Y_LEGEND, "GPU", stale ? C_DIM : C_GPU_LINE, SMALL);
    const chart_t use = {USE_TOP, CHART_H, 0, 100};
    const chart_t tmp = {TEMP_TOP, CHART_H, TEMP_LO, TEMP_HI};
    draw_chart(&use, 50, "USE", v->cpu_use, v->gpu_use, stale);
    draw_chart(&tmp, TEMP_GUIDE, "TEMP", v->cpu_temp, v->gpu_temp, stale);

    /* 网速：左边下载，右边上传 */
    draw_text(0, Y_NET, "DN", C_LABEL, SMALL);
    fmt_rate(value, sizeof(value), hw->net_rx_kbs);
    draw_text(24, Y_NET, value, text, SMALL);
    fmt_rate(detail, sizeof(detail), hw->net_tx_kbs);
    draw_text_right(LCD_W, Y_NET, detail, text, SMALL);
    draw_text_right(LCD_W - text_width(detail, SMALL) - 8, Y_NET, "UP", C_LABEL, SMALL);

    /* 底部状态行 */
    draw_text(0, Y_FOOTER, v->footer, stale ? C_RED : C_LABEL, SMALL);
}
