/*
 * protocol.h - 电脑和板子之间的二进制帧格式（详见 docs/design.md）
 *
 * | A5 5A | ver(1) | type(1) | seq(2) | len(2) | payload(len) | crc16(2) |
 * 多字节字段一律大端；CRC-16/CCITT-FALSE 覆盖 ver 到 payload 末尾。
 *
 * 这个模块不碰 socket 和屏幕，可以在电脑上单独做单元测试。
 */
#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

#define PROTO_MAGIC0 0xA5
#define PROTO_MAGIC1 0x5A
#define PROTO_VERSION 1
#define PROTO_HDR_LEN 8
#define PROTO_CRC_LEN 2
#define PROTO_MAX_PAYLOAD 1024
#define PROTO_MAX_FRAME (PROTO_HDR_LEN + PROTO_MAX_PAYLOAD + PROTO_CRC_LEN)
#define PROTO_BUF_SIZE 2048

#define FRAME_TYPE_HW 1
#define HW_PAYLOAD_LEN 26
#define NO_CPU_TEMP 0xFFFF /* cpu_temp_x10 取这个值表示没有数据 */
#define NO_GPU_TEMP 0xFF   /* gpu_temp_c 取这个值表示没有数据 */

#define FRAME_TYPE_SENS 2
#define SENS_PAYLOAD_LEN 9 /* 最少 9 字节；以后加字段只往后追加，更长的 payload 也接受 */
#define NO_U16 0xFFFF      /* type 2 里 u16 字段没有数据 */
#define NO_U8 0xFF         /* type 2 里 u8 字段没有数据 */

#define FRAME_TYPE_IMG_CHUNK 3  /* y(u16) | rows(u16) | rgb565_be(rows * 240 * 2) */
#define FRAME_TYPE_IMG_COMMIT 4 /* hold_sec(u16)，0=常驻，>0=停留秒数后切回硬件页 */
#define FRAME_TYPE_MODE 5       /* mode(u8)，0=硬件页，1=图像常驻页 */
#define IMG_WIDTH 240
#define IMG_HEIGHT 320
#define IMG_ROW_BYTES (IMG_WIDTH * 2)
#define IMG_CHUNK_HDR_LEN 4

typedef struct {
    uint8_t version;
    uint8_t type;
    uint16_t seq;
    uint16_t len;
    uint8_t payload[PROTO_MAX_PAYLOAD];
} frame_t;

typedef struct {
    uint32_t frames_ok;     /* 校验通过的帧数 */
    uint32_t crc_err;       /* CRC 错误次数 */
    uint32_t len_err;       /* 长度超限次数 */
    uint32_t bytes_skipped; /* 找帧头时丢掉的字节数 */
} proto_stats_t;

typedef struct {
    uint8_t buf[PROTO_BUF_SIZE];
    size_t n; /* 缓冲区里已有的字节数 */
    proto_stats_t stats;
} parser_t;

/* 硬件状态（type 1）解码后的结果 */
typedef struct {
    uint16_t cpu_pct_x10;
    uint16_t cpu_temp_x10; /* 0xFFFF = 没有数据 */
    uint32_t mem_used_mb;
    uint32_t mem_total_mb;
    uint8_t gpu_pct;
    uint8_t gpu_temp_c; /* 0xFF = 没有数据 */
    uint16_t vram_used_mb;
    uint16_t vram_total_mb;
    uint32_t net_rx_kbs;
    uint32_t net_tx_kbs;
} hw_status_t;

/* 传感器扩展（type 2）解码后的结果；没有数据的字段是 NO_U16 / NO_U8 */
typedef struct {
    uint16_t cpu_power_x10; /* W ×10 */
    uint16_t cpu_clock_mhz;
    uint16_t gpu_power_x10;
    uint16_t gpu_clock_mhz;
    uint8_t gpu_fan_pct;
} sensors_t;

uint16_t crc16_ccitt(const uint8_t *data, size_t len);

void parser_init(parser_t *p);

/* 把收到的数据放进缓冲区，返回实际放进去的字节数（缓冲区满时会少于 len）。
 * 调用方应该先用 parser_next 把帧取完，再喂剩下的数据。 */
size_t parser_feed(parser_t *p, const uint8_t *data, size_t len);

/* 取出下一帧：返回 1 表示 out 里有一帧，返回 0 表示还要更多数据 */
int parser_next(parser_t *p, frame_t *out);

/* 把 type 1 的 payload 解码成 hw_status_t，成功返回 0 */
int hw_decode(const frame_t *f, hw_status_t *out);

/* 把 type 2 的 payload 解码成 sensors_t，成功返回 0 */
int sens_decode(const frame_t *f, sensors_t *out);

/* type 3 图像分片解码：校验坐标与字节数，返回像素指针 */
int img_chunk_decode(const frame_t *f, uint16_t *y_out, uint16_t *rows_out, const uint8_t **pixels_out);

/* type 4 图像提交解码：返回停留秒数（0=常驻） */
int img_commit_decode(const frame_t *f, uint16_t *hold_sec_out);

/* type 5 模式切换解码：0=硬件页，1=图像页 */
int mode_decode(const frame_t *f, uint8_t *mode_out);

#endif
