#include "lcd.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/spi/spidev.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define PIN_DC 52
#define PIN_RES 53
#define PIN_BLK 56
#define CHUNK 4096 /* spidev 默认单次传输上限 bufsiz=4096 */

static lcd_backend_t backend;

/* 帧缓冲：按 ST7789 要求的顺序存（每像素高字节在前）。
 * spi 后端刷屏时直接整块发出去；fb 后端拷进显存时再换成 CPU 的小端序。 */
static uint8_t framebuf[LCD_W * LCD_H * 2];

/* ================= spi 后端 ================= */

static int spi_fd = -1;
static uint32_t spi_hz;
static int gpio_exported[3];
static const int gpio_pins[3] = {PIN_DC, PIN_RES, PIN_BLK};

static int write_file(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    size_t len = strlen(val);
    ssize_t n;
    do {
        n = write(fd, val, len);
    } while (n < 0 && errno == EINTR);
    int error = n < 0 ? errno : EIO;
    close(fd);
    if (n == (ssize_t)len) return 0;
    errno = error;
    return -1;
}

static int gpio_setup(int idx)
{
    int pin = gpio_pins[idx];
    char path[64], buf[16];
    snprintf(path, sizeof(path), "/sys/class/gpio/gpio%d", pin);
    if (access(path, F_OK) != 0) {
        snprintf(buf, sizeof(buf), "%d", pin);
        if (write_file("/sys/class/gpio/export", buf) < 0) {
            /* EBUSY 一般是这个脚已被内核驱动占用（比如加载了 fbtft overlay） */
            fprintf(stderr, "export gpio%d 失败: %s\n", pin, strerror(errno));
            return -1;
        }
        gpio_exported[idx] = 1;
    }
    snprintf(path, sizeof(path), "/sys/class/gpio/gpio%d/direction", pin);
    if (write_file(path, "out") < 0) {
        fprintf(stderr, "设置 gpio%d 为输出失败: %s\n", pin, strerror(errno));
        return -1;
    }
    return 0;
}

/* 退出时把导出的 GPIO 还回去。不还的话这几个脚一直被 sysfs 占着，
 * 之后加载内核驱动（fbtft）申请同一个脚会失败（EBUSY） */
static void gpio_release_all(void)
{
    char buf[16];
    for (int i = 0; i < 3; i++) {
        if (!gpio_exported[i])
            continue;
        snprintf(buf, sizeof(buf), "%d", gpio_pins[i]);
        write_file("/sys/class/gpio/unexport", buf);
        gpio_exported[i] = 0;
    }
}

static int gpio_set(int pin, int value)
{
    char path[64];
    snprintf(path, sizeof(path), "/sys/class/gpio/gpio%d/value", pin);
    return write_file(path, value ? "1" : "0");
}

static int spi_write(const uint8_t *buf, size_t len)
{
    while (len > 0) {
        size_t n = len > CHUNK ? CHUNK : len;
        struct spi_ioc_transfer tr = {
            .tx_buf = (unsigned long)buf,
            .len = n,
            .speed_hz = spi_hz,
            .bits_per_word = 8,
        };
        int sent = ioctl(spi_fd, SPI_IOC_MESSAGE(1), &tr);
        if (sent != (int)n) {
            if (sent >= 0) errno = EIO;
            fprintf(stderr, "SPI 传输失败: %s\n", strerror(errno));
            return -1;
        }
        buf += n;
        len -= n;
    }
    return 0;
}

/* DC=0 表示命令，DC=1 表示数据 */
static int lcd_cmd(uint8_t cmd)
{
    if (gpio_set(PIN_DC, 0) < 0) return -1;
    return spi_write(&cmd, 1);
}

static int lcd_data(const uint8_t *data, size_t len)
{
    if (gpio_set(PIN_DC, 1) < 0) return -1;
    return spi_write(data, len);
}

static int lcd_cmd_data(uint8_t cmd, const uint8_t *data, size_t len)
{
    if (lcd_cmd(cmd) < 0) return -1;
    return len ? lcd_data(data, len) : 0;
}

static int st7789_init(const lcd_config_t *cfg)
{
    if (gpio_set(PIN_RES, 1) < 0) return -1; /* 硬件复位 */
    usleep(10 * 1000);
    if (gpio_set(PIN_RES, 0) < 0) return -1;
    usleep(20 * 1000);
    if (gpio_set(PIN_RES, 1) < 0) return -1;
    usleep(120 * 1000);

    if (lcd_cmd(0x01) < 0) return -1; /* SWRESET */
    usleep(150 * 1000);
    if (lcd_cmd(0x11) < 0) return -1; /* SLPOUT，手册要求之后等 120ms */
    usleep(120 * 1000);

    uint8_t colmod = 0x55; /* RGB565 */
    if (lcd_cmd_data(0x3A, &colmod, 1) < 0 || lcd_cmd_data(0x36, &cfg->madctl, 1) < 0 ||
        lcd_cmd(cfg->invert ? 0x21 : 0x20) < 0 || lcd_cmd(0x13) < 0 || lcd_cmd(0x29) < 0)
        return -1;
    usleep(20 * 1000);
    return 0;
}

static int spi_open(const lcd_config_t *cfg)
{
    const char *dev = cfg->spi_dev ? cfg->spi_dev : "/dev/spidev0.0";
    uint8_t mode = SPI_MODE_0, bits = 8;
    spi_hz = cfg->spi_hz ? cfg->spi_hz : 10000000;

    for (int i = 0; i < 3; i++) {
        if (gpio_setup(i) != 0) {
            gpio_release_all();
            return -1;
        }
    }
    spi_fd = open(dev, O_RDWR);
    if (spi_fd < 0) {
        fprintf(stderr, "打开 %s 失败: %s\n", dev, strerror(errno));
        gpio_release_all();
        return -1;
    }
    if (ioctl(spi_fd, SPI_IOC_WR_MODE, &mode) < 0 ||
        ioctl(spi_fd, SPI_IOC_WR_BITS_PER_WORD, &bits) < 0 ||
        ioctl(spi_fd, SPI_IOC_WR_MAX_SPEED_HZ, &spi_hz) < 0) {
        fprintf(stderr, "配置 SPI 失败: %s\n", strerror(errno));
        close(spi_fd);
        spi_fd = -1;
        gpio_release_all();
        return -1;
    }
    if (st7789_init(cfg) < 0) {
        lcd_close();
        return -1;
    }
    return 0;
}

static int spi_flush(void)
{
    uint8_t caset[4] = {0, 0, (LCD_W - 1) >> 8, (LCD_W - 1) & 0xFF};
    uint8_t raset[4] = {0, 0, (LCD_H - 1) >> 8, (LCD_H - 1) & 0xFF};
    if (lcd_cmd_data(0x2A, caset, 4) < 0 || lcd_cmd_data(0x2B, raset, 4) < 0 ||
        lcd_cmd(0x2C) < 0)
        return -1;
    return lcd_data(framebuf, sizeof(framebuf));
}

/* ================= fb 后端 ================= */

static int fb_fd = -1;
static uint8_t *fb_mem;
static size_t fb_size;
static unsigned fb_stride; /* 一行多少字节 */

static int fb_layout_ok(const struct fb_var_screeninfo *var, const struct fb_fix_screeninfo *fix)
{
    return var->xres == LCD_W && var->yres == LCD_H && var->bits_per_pixel == 16 &&
           !var->xoffset && !var->yoffset && fix->line_length >= LCD_W * 2 &&
           (uint64_t)fix->line_length * LCD_H <= fix->smem_len;
}

static int fbdev_open(const lcd_config_t *cfg)
{
    const char *dev = cfg->fb_dev ? cfg->fb_dev : "/dev/fb0";
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;

    fb_fd = open(dev, O_RDWR);
    if (fb_fd < 0) {
        fprintf(stderr, "打开 %s 失败: %s（overlay 加载了吗？）\n", dev, strerror(errno));
        return -1;
    }
    if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &var) < 0 || ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix) < 0) {
        fprintf(stderr, "读取 %s 参数失败: %s\n", dev, strerror(errno));
        goto fail;
    }
    /* 只支持和屏幕一致的 240x320 RGB565，不一致说明 overlay 配错了，直接报错 */
    if (!fb_layout_ok(&var, &fix)) {
        fprintf(stderr, "%s: unsupported framebuffer %ux%u %ubpp stride=%u size=%u\n",
                dev, var.xres, var.yres, var.bits_per_pixel, fix.line_length, fix.smem_len);
        goto fail;
    }
    fb_stride = fix.line_length;
    fb_size = (size_t)fb_stride * LCD_H;
    fb_mem = mmap(NULL, fb_size, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
    if (fb_mem == MAP_FAILED) {
        fprintf(stderr, "mmap %s 失败: %s\n", dev, strerror(errno));
        fb_mem = NULL;
        goto fail;
    }
    printf("%s: %s %ux%u, line_length=%u\n", dev, fix.id, var.xres, var.yres, fix.line_length);
    return 0;
fail:
    close(fb_fd);
    fb_fd = -1;
    return -1;
}

/* 把内存帧缓冲拷进显存，只拷有变化的行。
 * fbtft 用 deferred io：哪一页显存被写过，内核就只把那一段重新发给屏幕。
 * 状态界面每秒大部分像素不变，只写变化的行能少发很多 SPI 数据。 */
static int fbdev_flush(void)
{
    uint16_t row[LCD_W];
    for (int y = 0; y < LCD_H; y++) {
        const uint8_t *src = framebuf + y * LCD_W * 2;
        for (int x = 0; x < LCD_W; x++)
            row[x] = (uint16_t)(src[2 * x] << 8 | src[2 * x + 1]); /* 大端 -> CPU 字节序 */
        uint8_t *dst = fb_mem + (size_t)y * fb_stride;
        if (memcmp(dst, row, sizeof(row)) != 0)
            memcpy(dst, row, sizeof(row));
    }
    return 0;
}

/* ================= 公共接口 ================= */

int lcd_open(const lcd_config_t *cfg)
{
    backend = cfg->backend;
    int r = backend == LCD_BACKEND_FB ? fbdev_open(cfg) : spi_open(cfg);
    if (r == 0)
        lcd_backlight(1);
    return r;
}

void lcd_close(void)
{
    if (backend == LCD_BACKEND_FB) {
        if (fb_mem)
            munmap(fb_mem, fb_size);
        fb_mem = NULL;
        if (fb_fd >= 0)
            close(fb_fd);
        fb_fd = -1;
    } else {
        if (spi_fd >= 0)
            close(spi_fd);
        spi_fd = -1;
        gpio_release_all();
    }
}

void lcd_backlight(int on)
{
    if (backend == LCD_BACKEND_FB) {
        /* fbtft 收到 blank 会关显示和背光 */
        if (fb_fd >= 0)
            ioctl(fb_fd, FBIOBLANK, on ? FB_BLANK_UNBLANK : FB_BLANK_POWERDOWN);
    } else if (spi_fd >= 0) {
        gpio_set(PIN_BLK, on);
    }
}

const char *lcd_backend_name(void)
{
    return backend == LCD_BACKEND_FB ? "fb" : "spi";
}

int lcd_flush(void)
{
    return backend == LCD_BACKEND_FB ? fbdev_flush() : spi_flush();
}

void fb_pixel(int x, int y, uint16_t color)
{
    if (x < 0 || y < 0 || x >= LCD_W || y >= LCD_H)
        return;
    uint8_t *p = framebuf + (y * LCD_W + x) * 2;
    p[0] = color >> 8;
    p[1] = color & 0xFF;
}

void fb_rect(int x, int y, int w, int h, uint16_t color)
{
    /* 裁剪到屏幕范围内 */
    if (w <= 0 || h <= 0 || x >= LCD_W || y >= LCD_H) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (w > LCD_W - x) w = LCD_W - x;
    if (h > LCD_H - y) h = LCD_H - y;
    if (w <= 0 || h <= 0)
        return;
    for (int j = y; j < y + h; j++) {
        uint8_t *p = framebuf + (j * LCD_W + x) * 2;
        for (int i = 0; i < w; i++) {
            *p++ = color >> 8;
            *p++ = color & 0xFF;
        }
    }
}

void fb_fill(uint16_t color)
{
    fb_rect(0, 0, LCD_W, LCD_H, color);
}

void fb_blit_raw(const uint8_t *rgb565_be)
{
    memcpy(framebuf, rgb565_be, sizeof(framebuf));
}
