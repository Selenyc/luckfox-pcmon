/*
 * lcd.h - ST7789 240x320 显示，带一块内存帧缓冲，两种输出后端：
 *
 *   spi：用户态驱动。sysfs 控制 DC/RES/BLK 三个 GPIO，spidev 发 SPI 数据，
 *        初始化序列和刷屏命令都由本程序发。刷屏是同步的，发完才返回。
 *   fb ：内核驱动 fbtft（fb_st7789v）。设备树 overlay 把屏幕注册成 /dev/fb0，
 *        本程序 mmap 显存，刷屏只是把像素拷进去；内核按 fps 定时把改动发给屏幕。
 *
 * 接线（Luckfox Pico Mini B，以丝印为准）：
 *   SCL -> GPIO1_C1 (SPI0_CLK)   SDA -> GPIO1_C2 (SPI0_MOSI)   CS -> GPIO1_C0 (SPI0_CS0)
 *   DC  -> GPIO1_C4 (gpio52)     RES -> GPIO1_C5 (gpio53)      BLK -> GPIO1_D0 (gpio56)
 */
#ifndef LCD_DRIVER_H
#define LCD_DRIVER_H

#include <stdint.h>

#define LCD_W 240
#define LCD_H 320

/* RGB565 */
#define RGB565(r, g, b) (uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))

typedef enum { LCD_BACKEND_SPI, LCD_BACKEND_FB } lcd_backend_t;

typedef struct {
    lcd_backend_t backend;
    const char *spi_dev; /* spi 后端：默认 /dev/spidev0.0 */
    uint32_t spi_hz;     /* spi 后端：默认 10MHz（fb 后端的频率在设备树里） */
    int invert;          /* spi 后端：0x21 INVON / 0x20 INVOFF，这块屏是 0 */
    uint8_t madctl;      /* spi 后端：扫描方向，这块屏是 0x00 */
    const char *fb_dev;  /* fb 后端：默认 /dev/fb0 */
} lcd_config_t;

int lcd_open(const lcd_config_t *cfg); /* 成功返回 0 */
void lcd_close(void);
void lcd_backlight(int on);
const char *lcd_backend_name(void);

/* 帧缓冲操作，画完调用 lcd_flush 一次性输出 */
void fb_fill(uint16_t color);
void fb_rect(int x, int y, int w, int h, uint16_t color);
void fb_pixel(int x, int y, uint16_t color);
void fb_blit_raw(const uint8_t *rgb565_be);
int lcd_flush(void);

#endif
