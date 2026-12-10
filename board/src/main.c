/*
 * pcmon - 接收电脑发来的硬件状态，显示在 ST7789 屏上
 *
 * 用法：pcmon [-b spi|fb] [-a 监听IPv4] [-p 端口] [-s SPI频率Hz] [-t 断线判定秒数] [-B 帧数]
 *   默认 -b spi -a 172.32.0.93 -p 9000 -s 10000000 -t 3
 *   -b fb 用内核 fbtft 驱动的 /dev/fb0（需要先加载设备树 overlay）
 *   -B N  性能测试：用假数据连续画 N 帧，打印每帧耗时和 CPU 占用后退出
 *
 * 结构：一个线程，poll() 同时等"监听 socket"和"客户端 socket"，超时 1 秒。
 *   - 新连接到来：如果已有旧连接就关掉（拔线重插后旧连接可能是半开的）
 *   - 收到数据：喂给 protocol 解析器，每解析出一帧就重画屏幕
 *   - 超过 -t 秒没有有效帧：界面变灰，底部显示 DISCONNECTED
 */
#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "alarm.h"
#include "history.h"
#include "lcd.h"
#include "protocol.h"
#include "ui.h"

#define PCMON_VERSION "1.0.0"
#define DEFAULT_LISTEN_IP "172.32.0.93"
/* 温度告警阈值（℃）和回差，CPU、GPU 共用 */
#define TEMP_WARN 75
#define TEMP_HOT 85
#define TEMP_HYST 3
#define STATS_INTERVAL_MS 60000 /* 日志在内存盘里，每分钟一行统计，一天约 100KB */

static volatile sig_atomic_t running = 1;

static void on_signal(int sig)
{
    (void)sig;
    running = 0;
}

/* 单调时钟，不受系统时间被修改的影响（板子没有 RTC，开机时间是错的） */
static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int listen_on(struct in_addr ip, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }
    int one = 1;
    /* 程序重启时端口可能还在 TIME_WAIT，不加这个 bind 会失败 */
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons((uint16_t)port),
        .sin_addr = ip,
    };
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 2) < 0) {
        perror("bind/listen");
        close(fd);
        return -1;
    }
    return fd;
}

typedef struct {
    hw_status_t hw;
    int have_data;   /* 收到过至少一帧 */
    int stale;       /* 当前是否判定为断线 */
    long long last_rx_ms;
    int have_seq;
    uint16_t last_seq;
    uint32_t lost;       /* 根据 seq 跳号估算的丢帧数 */
    uint32_t bad_frame;  /* 版本不对或 payload 解不出来 */
    uint32_t unknown;    /* 不认识的帧类型（以后的新电脑端可能发），忽略 */
    uint32_t connects;
    history_t cpu_hist;  /* 最近 60 帧的占用，画曲线 */
    history_t gpu_hist;
    history_t cpu_temp_hist; /* 最近 60 帧的温度 ℃ */
    history_t gpu_temp_hist;
    alarm_t cpu_alarm;
    alarm_t gpu_alarm;
    sensors_t sens;      /* 最近一次 type 2 帧 */
    int have_sens;
    long long sens_rx_ms;
    int timeout_ms;      /* 超过这么久没有新数据就算过期 */
    int have_img;        /* 已提交过至少一帧图像 */
    int img_active;      /* 当前显示图像页而非硬件监控页 */
    long long img_until_ms; /* 0=常驻，>0=到期自动切回硬件页 */
} state_t;

static uint8_t img_staging[LCD_W * LCD_H * 2];
static uint8_t img_shown[LCD_W * LCD_H * 2];

static int redraw(const state_t *st, const parser_t *p, long long now)
{
    char footer[40];
    if (st->img_active && st->have_img && !st->stale) {
        fb_blit_raw(img_shown);
        return lcd_flush();
    }
    if (!st->have_data) {
        return 0;
    }
    if (st->stale)
        snprintf(footer, sizeof(footer), "DISCONNECTED  %llds", (now - st->last_rx_ms) / 1000);
    else
        snprintf(footer, sizeof(footer), "seq %u lost %u crc %u", st->last_seq, (unsigned)st->lost,
                 (unsigned)p->stats.crc_err);
    /* 旧版电脑端不发 type 2，或者它单独停了：功耗那几项显示 "--"，不显示旧值 */
    int sens_ok = st->have_sens && now - st->sens_rx_ms <= st->timeout_ms;
    ui_view_t v = {
        .hw = &st->hw,
        .sens = sens_ok ? &st->sens : NULL,
        .cpu_use = &st->cpu_hist,
        .gpu_use = &st->gpu_hist,
        .cpu_temp = &st->cpu_temp_hist,
        .gpu_temp = &st->gpu_temp_hist,
        .cpu_alarm = st->cpu_alarm.level,
        .gpu_alarm = st->gpu_alarm.level,
        .stale = st->stale,
        .footer = footer,
    };
    ui_draw_status(&v);
    return lcd_flush();
}

/* type 1：占用、温度等主数据，每帧往曲线里加一个点，并更新温度告警 */
static void record_hw(state_t *st)
{
    const hw_status_t *hw = &st->hw;
    hist_push(&st->cpu_hist, (hw->cpu_pct_x10 + 5) / 10);
    hist_push(&st->gpu_hist, hw->gpu_pct);

    int has_ct = hw->cpu_temp_x10 != NO_CPU_TEMP;
    int ct = (hw->cpu_temp_x10 + 5) / 10;
    if (has_ct)
        hist_push(&st->cpu_temp_hist, ct);
    else
        hist_push_none(&st->cpu_temp_hist);
    alarm_update(&st->cpu_alarm, hw->cpu_temp_x10, has_ct);

    int has_gt = hw->gpu_temp_c != NO_GPU_TEMP;
    if (has_gt)
        hist_push(&st->gpu_temp_hist, hw->gpu_temp_c);
    else
        hist_push_none(&st->gpu_temp_hist);
    alarm_update(&st->gpu_alarm, hw->gpu_temp_c, has_gt);
}

static int on_hw(state_t *st, const frame_t *f)
{
    if (hw_decode(f, &st->hw) != 0)
        return -1;
    record_hw(st);
    return 0;
}

static void state_init(state_t *st, int timeout_ms)
{
    memset(st, 0, sizeof(*st));
    hist_init(&st->cpu_hist);
    hist_init(&st->gpu_hist);
    hist_init(&st->cpu_temp_hist);
    hist_init(&st->gpu_temp_hist);
    alarm_init(&st->cpu_alarm, TEMP_WARN * 10, TEMP_HOT * 10, TEMP_HYST * 10);
    alarm_init(&st->gpu_alarm, TEMP_WARN, TEMP_HOT, TEMP_HYST);
    st->timeout_ms = timeout_ms;
}

static int handle_frame(state_t *st, const frame_t *f, long long now)
{
    if (f->version != PROTO_VERSION) {
        st->bad_frame++;
        return 0;
    }
    switch (f->type) {
    case FRAME_TYPE_HW:
        if (on_hw(st, f) != 0) {
            st->bad_frame++;
            return 0;
        }
        break;
    case FRAME_TYPE_SENS:
        if (sens_decode(f, &st->sens) != 0) {
            st->bad_frame++;
            return 0;
        }
        st->have_sens = 1;
        st->sens_rx_ms = now;
        break;
    case FRAME_TYPE_IMG_CHUNK: {
        uint16_t y = 0, rows = 0;
        const uint8_t *pixels = NULL;
        if (img_chunk_decode(f, &y, &rows, &pixels) != 0) {
            st->bad_frame++;
            return 0;
        }
        memcpy(img_staging + (size_t)y * IMG_ROW_BYTES, pixels, (size_t)rows * IMG_ROW_BYTES);
        break;
    }
    case FRAME_TYPE_IMG_COMMIT: {
        uint16_t hold_sec = 0;
        if (img_commit_decode(f, &hold_sec) != 0) {
            st->bad_frame++;
            return 0;
        }
        memcpy(img_shown, img_staging, sizeof(img_shown));
        st->have_img = 1;
        st->img_active = 1;
        st->img_until_ms = hold_sec ? (now + (long long)hold_sec * 1000LL) : 0;
        break;
    }
    case FRAME_TYPE_MODE: {
        uint8_t mode = 0;
        if (mode_decode(f, &mode) != 0) {
            st->bad_frame++;
            return 0;
        }
        if (mode == 0) {
            st->img_active = 0;
            st->img_until_ms = 0;
        } else if (mode == 1 && st->have_img) {
            st->img_active = 1;
            st->img_until_ms = 0;
        }
        break;
    }
    default:
        /* 不认识的类型：CRC 是对的，说明是新版电脑端发的新数据，跳过不算错，
         * 但 seq 照样算（下面），否则会被误算成丢帧 */
        st->unknown++;
        break;
    }
    if (st->have_seq) {
        /* 无符号相减自动处理 65535 -> 0 回绕。跳号很大（包括重复或倒退）
         * 说明对方重启了计数，不算丢帧 */
        uint16_t gap = (uint16_t)(f->seq - st->last_seq - 1);
        if (gap > 0 && gap < 1000)
            st->lost += gap;
    }
    st->have_seq = 1;
    st->last_seq = f->seq;
    if (f->type == FRAME_TYPE_HW || f->type == FRAME_TYPE_IMG_CHUNK ||
        f->type == FRAME_TYPE_IMG_COMMIT || f->type == FRAME_TYPE_MODE) {
        if (st->stale)
            printf("恢复：重新收到数据\n");
        st->last_rx_ms = now;
        if (f->type == FRAME_TYPE_HW)
            st->have_data = 1;
        st->stale = 0;
    }
    if (f->type == FRAME_TYPE_IMG_COMMIT || f->type == FRAME_TYPE_MODE)
        return 1;
    if (st->img_active)
        return 0;
    return f->type == FRAME_TYPE_HW || f->type == FRAME_TYPE_SENS;
}

static void print_stats(const state_t *st, const parser_t *p)
{
    printf("统计: ok=%u crc_err=%u len_err=%u skipped=%u lost=%u bad=%u unknown=%u connects=%u\n",
           (unsigned)p->stats.frames_ok, (unsigned)p->stats.crc_err, (unsigned)p->stats.len_err,
           (unsigned)p->stats.bytes_skipped, (unsigned)st->lost, (unsigned)st->bad_frame,
           (unsigned)st->unknown, (unsigned)st->connects);
    fflush(stdout);
}

/* 读 /proc/stat 第一行，返回全系统 CPU 的 (总时间, 空闲时间)，单位 jiffies。
 * fb 后端真正发 SPI 的是内核线程，算在系统里，不算在本进程里，所以要看全系统 */
static int read_cpu(unsigned long long *total, unsigned long long *idle)
{
    unsigned long long v[8] = {0};
    FILE *fp = fopen("/proc/stat", "r");
    if (!fp)
        return -1;
    int n = fscanf(fp, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3],
                   &v[4], &v[5], &v[6], &v[7]);
    fclose(fp);
    if (n < 4)
        return -1;
    *total = 0;
    for (int i = 0; i < 8; i++)
        *total += v[i];
    *idle = v[3] + v[4]; /* idle + iowait */
    return 0;
}

/* 性能测试：每帧换一组假数据（数值、进度条、曲线都会变），画完刷屏，统计耗时 */
static int run_bench(int frames)
{
    static state_t st;
    state_init(&st, 1000);
    unsigned long long t0, i0, t1, i1;
    struct rusage ru0, ru1;
    long long max_ms = 0, sum_us = 0;

    int have_cpu = read_cpu(&t0, &i0) == 0;
    int drawn = 0;
    getrusage(RUSAGE_SELF, &ru0);
    long long start = now_ms();
    for (int i = 0; i < frames && running; i++) {
        /* 温度在 40~94 之间来回走，能看到告警颜色变化；每 20 帧有 3 帧 CPU 温度没有数据，看曲线断开 */
        int t = 40 + i % 55;
        st.hw = (hw_status_t){
            .cpu_pct_x10 = (uint16_t)((i % 1000) * 37 % 1000),
            .cpu_temp_x10 = (i % 20 < 3) ? NO_CPU_TEMP : (uint16_t)(t * 10),
            .mem_used_mb = 16000 + (uint32_t)(i % 50) * 100,
            .mem_total_mb = 32000,
            .gpu_pct = (uint8_t)((i % 100) * 13 % 100),
            .gpu_temp_c = (uint8_t)(t - 5),
            .vram_used_mb = 4000,
            .vram_total_mb = 16000,
            .net_rx_kbs = (uint32_t)i * 10,
            .net_tx_kbs = (uint32_t)i,
        };
        record_hw(&st);
        st.sens = (sensors_t){
            .cpu_power_x10 = (uint16_t)(500 + i % 100 * 10),
            .cpu_clock_mhz = (uint16_t)(5000 + i % 600),
            .gpu_power_x10 = (uint16_t)(300 + i % 300 * 10),
            .gpu_clock_mhz = 2730,
            .gpu_fan_pct = (uint8_t)(i % 101),
        };
        st.have_sens = 1;
        st.sens_rx_ms = now_ms();
        st.have_data = 1;
        st.last_seq = (uint16_t)i;
        ui_view_t v = {
            .hw = &st.hw, .sens = &st.sens,
            .cpu_use = &st.cpu_hist, .gpu_use = &st.gpu_hist,
            .cpu_temp = &st.cpu_temp_hist, .gpu_temp = &st.gpu_temp_hist,
            .cpu_alarm = st.cpu_alarm.level, .gpu_alarm = st.gpu_alarm.level,
        };
        char footer[40];
        snprintf(footer, sizeof(footer), "bench %d/%d", i + 1, frames);
        v.footer = footer;
        ui_draw_status(&v);

        struct timespec a, b;
        clock_gettime(CLOCK_MONOTONIC, &a);
        if (lcd_flush() < 0) return 1;
        clock_gettime(CLOCK_MONOTONIC, &b);
        long long us = (b.tv_sec - a.tv_sec) * 1000000LL + (b.tv_nsec - a.tv_nsec) / 1000;
        drawn++;
        sum_us += us;
        if (us / 1000 > max_ms)
            max_ms = us / 1000;
    }
    long long wall = now_ms() - start;
    getrusage(RUSAGE_SELF, &ru1);
    have_cpu = have_cpu && read_cpu(&t1, &i1) == 0;

    double user = (ru1.ru_utime.tv_sec - ru0.ru_utime.tv_sec) + (ru1.ru_utime.tv_usec - ru0.ru_utime.tv_usec) / 1e6;
    double sys = (ru1.ru_stime.tv_sec - ru0.ru_stime.tv_sec) + (ru1.ru_stime.tv_usec - ru0.ru_stime.tv_usec) / 1e6;
    double sys_busy = have_cpu && t1 > t0 && i1 >= i0 && i1 - i0 <= t1 - t0 ? 100.0 * (double)((t1 - t0) - (i1 - i0)) / (double)(t1 - t0) : 0;
    printf("bench[%s]: %d 帧，用时 %lld ms，%.1f 帧/秒\n", lcd_backend_name(), drawn, wall,
           drawn * 1000.0 / (double)(wall ? wall : 1));
    printf("  lcd_flush 平均 %.2f ms，最长 %lld ms\n", drawn ? sum_us / 1000.0 / drawn : 0.0, max_ms);
    printf("  本进程 CPU：用户态 %.2f s，内核态 %.2f s（占用 %.0f%%）\n", user, sys,
           100.0 * (user + sys) * 1000.0 / (double)(wall ? wall : 1));
    printf("  全系统 CPU 忙 %.0f%%（含内核线程）\n", sys_busy);
    return 0;
}

static int positive_arg(const char *s, int base, unsigned long limit, unsigned long *out)
{
    char *end;
    errno = 0;
    unsigned long v = strtoul(s, &end, base);
    if (*s < '0' || *s > '9' || *end || errno || !v || v > limit)
        return -1;
    *out = v;
    return 0;
}

int main(int argc, char **argv)
{
    int port = 9000, timeout_s = 3, opt, bench = 0;
    const char *listen_ip = DEFAULT_LISTEN_IP;
    lcd_config_t lcd = {
        .backend = LCD_BACKEND_SPI,
        .spi_dev = "/dev/spidev0.0",
        .spi_hz = 10000000,
        .invert = 0,
        .madctl = 0x00,
        .fb_dev = "/dev/fb0",
    };

    while ((opt = getopt(argc, argv, "b:a:p:s:t:B:")) != -1) {
        unsigned long value;
        switch (opt) {
        case 'b':
            if (strcmp(optarg, "fb") == 0)
                lcd.backend = LCD_BACKEND_FB;
            else if (strcmp(optarg, "spi") == 0)
                lcd.backend = LCD_BACKEND_SPI;
            else
                goto usage;
            break;
        case 'a':
            listen_ip = optarg;
            break;
        case 'p':
            if (positive_arg(optarg, 10, UINT16_MAX, &value)) goto usage;
            port = (int)value;
            break;
        case 's':
            if (positive_arg(optarg, 0, UINT32_MAX, &value)) goto usage;
            lcd.spi_hz = (uint32_t)value;
            break;
        case 't':
            if (positive_arg(optarg, 10, INT_MAX / 1000, &value)) goto usage;
            timeout_s = (int)value;
            break;
        case 'B':
            if (positive_arg(optarg, 10, INT_MAX, &value)) goto usage;
            bench = (int)value;
            break;
        default:
            goto usage;
        }
    }

    struct in_addr listen_addr;
    if (inet_pton(AF_INET, listen_ip, &listen_addr) != 1) {
        fprintf(stderr, "无效的监听 IPv4 地址: %s\n", listen_ip);
        return 1;
    }

    /* 输出重定向到日志文件时默认是全缓冲，改成行缓冲，每行立刻写进日志 */
    setvbuf(stdout, NULL, _IOLBF, 0);

    struct sigaction sa = {.sa_handler = on_signal};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN); /* 对方断开后再写 socket 不要让进程直接退出 */

    if (lcd_open(&lcd) != 0)
        return 1;

    if (bench > 0) {
        int result = run_bench(bench);
        lcd_close();
        return result;
    }

    int lfd = listen_on(listen_addr, port);
    if (lfd < 0) {
        fprintf(stderr, "无法监听 %s:%d\n", listen_ip, port);
        lcd_close();
        return 1;
    }

    char listen_text[32];
    snprintf(listen_text, sizeof(listen_text), "TCP port %d", port);
    ui_draw_waiting(listen_text);
    if (lcd_flush() < 0) {
        close(lfd);
        lcd_close();
        return 1;
    }
    if (lcd.backend == LCD_BACKEND_FB)
        printf("pcmon %s 启动，监听 %s:%d，后端 fb（%s）\n", PCMON_VERSION, listen_ip, port, lcd.fb_dev);
    else
        printf("pcmon %s 启动，监听 %s:%d，后端 spi（%u Hz）\n", PCMON_VERSION, listen_ip, port, (unsigned)lcd.spi_hz);

    static parser_t parser; /* 2KB 缓冲，放静态区 */
    static frame_t frame;
    static state_t st;      /* 含四个历史缓冲区，也放静态区 */
    parser_init(&parser);
    state_init(&st, timeout_s * 1000);
    int cfd = -1;
    long long last_stats = now_ms();
    long long last_draw = 0;

    int result = 0;
    while (running) {
        struct pollfd fds[] = {{lfd, POLLIN, 0}, {cfd, POLLIN, 0}};
        int r = poll(fds, 2, 1000);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            result = 1;
            perror("poll");
            break;
        }
        long long now = now_ms();
        int got_frame = 0;

        /* 新连接 */
        if (fds[0].revents & POLLIN) {
            struct sockaddr_in peer;
            socklen_t plen = sizeof(peer);
            int nfd = accept(lfd, (struct sockaddr *)&peer, &plen);
            if (nfd >= 0) {
                if (cfd >= 0) {
                    printf("新连接顶替旧连接\n");
                    close(cfd);
                }
                cfd = nfd;
                st.connects++;
                got_frame = st.have_sens;
                st.have_sens = 0;
                st.have_seq = 0; /* 新连接 seq 可能从头开始 */
                parser.n = 0;    /* 丢掉旧连接残留的半帧 */
                printf("客户端连接: %s:%u\n", inet_ntoa(peer.sin_addr), ntohs(peer.sin_port));
                fflush(stdout);
            }
        }

        /* 收数据 */
        if (cfd >= 0 && cfd == fds[1].fd && fds[1].revents) {
            uint8_t buf[1024];
            ssize_t n = recv(cfd, buf, sizeof(buf), 0);
            if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) {
                printf("客户端断开%s%s\n", n < 0 ? ": " : "", n < 0 ? strerror(errno) : "");
                fflush(stdout);
                close(cfd);
                cfd = -1;
            } else if (n > 0) {
                size_t off = 0;
                while (off < (size_t)n) {
                    size_t consumed = parser_feed(&parser, buf + off, (size_t)n - off);
                    if (consumed == 0)
                        break; /* 解析缓冲区满了还喂不进去：剩下的这批数据丢掉，不能死循环 */
                    off += consumed;
                    while (parser_next(&parser, &frame)) {
                        got_frame |= handle_frame(&st, &frame, now);
                    }
                }
            }
        }

        /* 图像弹窗到期自动切回硬件监控页 */
        if (st.img_active && st.img_until_ms > 0 && now >= st.img_until_ms) {
            st.img_active = 0;
            st.img_until_ms = 0;
            got_frame = 1;
        }

        /* 断线判定：超过 timeout_s 秒没有有效帧 */
        if (st.have_data && !st.stale && now - st.last_rx_ms > timeout_s * 1000LL) {
            st.stale = 1;
            got_frame = 1;
            printf("超过 %d 秒没有数据，判定断线\n", timeout_s);
            fflush(stdout);
        }

        /* 收到新帧就重画；断线状态下每秒重画一次，更新断线时长 */
        if (st.have_sens && now - st.sens_rx_ms > st.timeout_ms) {
            st.have_sens = 0;
            got_frame = 1;
        }
        if (got_frame || (st.stale && now - last_draw >= 1000)) {
            if (redraw(&st, &parser, now) < 0) {
                result = 1;
                break;
            }
            last_draw = now;
        }

        if (now - last_stats >= STATS_INTERVAL_MS) {
            print_stats(&st, &parser);
            last_stats = now;
        }
    }

    printf("退出\n");
    print_stats(&st, &parser);
    if (cfd >= 0)
        close(cfd);
    close(lfd);
    lcd_close();
    return result;

usage:
    fprintf(stderr, "用法: %s [-b spi|fb] [-a 监听IPv4] [-p 端口] [-s SPI频率Hz] [-t 断线秒数] [-B 帧数]\n", argv[0]);
    return 2;
}
