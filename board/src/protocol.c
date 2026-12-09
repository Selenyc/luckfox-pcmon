#include "protocol.h"

#include <string.h>

uint16_t crc16_ccitt(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

/* 大端读取。用移位拼字节，不依赖本机字节序，也不会有非对齐访问问题 */
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

void parser_init(parser_t *p)
{
    memset(p, 0, sizeof(*p));
}

size_t parser_feed(parser_t *p, const uint8_t *data, size_t len)
{
    size_t space = sizeof(p->buf) - p->n;
    if (len > space)
        len = space;
    if (len == 0) return 0;
    memcpy(p->buf + p->n, data, len);
    p->n += len;
    return len;
}

/* 从缓冲区头部移走 k 个字节 */
static void consume(parser_t *p, size_t k)
{
    memmove(p->buf, p->buf + k, p->n - k);
    p->n -= k;
}

int parser_next(parser_t *p, frame_t *out)
{
    for (;;) {
        /* 1. 找帧头 A5 5A，前面的字节都丢掉 */
        size_t i = 0;
        while (i + 1 < p->n && !(p->buf[i] == PROTO_MAGIC0 && p->buf[i + 1] == PROTO_MAGIC1))
            i++;
        /* 最后剩一个字节时：如果它是 A5，可能是下一个帧头的前半，先留着 */
        if (i + 1 >= p->n && !(p->n > 0 && p->buf[p->n - 1] == PROTO_MAGIC0))
            i = p->n;
        if (i > 0) {
            p->stats.bytes_skipped += i;
            consume(p, i);
        }

        /* 2. 帧头没收齐 */
        if (p->n < PROTO_HDR_LEN)
            return 0;

        /* 3. 检查长度 */
        uint16_t len = rd16(p->buf + 6);
        if (len > PROTO_MAX_PAYLOAD) {
            p->stats.len_err++;
            p->stats.bytes_skipped++;
            consume(p, 1); /* 这个 A5 不是真帧头，跳过它重新找 */
            continue;
        }

        /* 4. 整帧没收齐（半包） */
        size_t total = PROTO_HDR_LEN + len + PROTO_CRC_LEN;
        if (p->n < total)
            return 0;

        /* 5. 校验 CRC（覆盖 version 到 payload 末尾） */
        uint16_t want = rd16(p->buf + PROTO_HDR_LEN + len);
        uint16_t got = crc16_ccitt(p->buf + 2, PROTO_HDR_LEN - 2 + len);
        if (want != got) {
            p->stats.crc_err++;
            p->stats.bytes_skipped++;
            consume(p, 1);
            continue;
        }

        /* 6. 一帧完整，取出来；剩下的字节留给下一次（粘包） */
        out->version = p->buf[2];
        out->type = p->buf[3];
        out->seq = rd16(p->buf + 4);
        out->len = len;
        memcpy(out->payload, p->buf + PROTO_HDR_LEN, len);
        consume(p, total);
        p->stats.frames_ok++;
        return 1;
    }
}

int hw_decode(const frame_t *f, hw_status_t *out)
{
    if (f->type != FRAME_TYPE_HW || f->len != HW_PAYLOAD_LEN)
        return -1;
    const uint8_t *d = f->payload;
    out->cpu_pct_x10 = rd16(d + 0);
    out->cpu_temp_x10 = rd16(d + 2);
    out->mem_used_mb = rd32(d + 4);
    out->mem_total_mb = rd32(d + 8);
    out->gpu_pct = d[12];
    out->gpu_temp_c = d[13];
    out->vram_used_mb = rd16(d + 14);
    out->vram_total_mb = rd16(d + 16);
    out->net_rx_kbs = rd32(d + 18);
    out->net_tx_kbs = rd32(d + 22);
    return 0;
}

int sens_decode(const frame_t *f, sensors_t *out)
{
    /* 只要求不短于 9 字节：新版电脑端在后面追加字段时，旧板子程序照样能解前面的 */
    if (f->type != FRAME_TYPE_SENS || f->len < SENS_PAYLOAD_LEN)
        return -1;
    const uint8_t *d = f->payload;
    out->cpu_power_x10 = rd16(d + 0);
    out->cpu_clock_mhz = rd16(d + 2);
    out->gpu_power_x10 = rd16(d + 4);
    out->gpu_clock_mhz = rd16(d + 6);
    out->gpu_fan_pct = d[8];
    return 0;
}

int img_chunk_decode(const frame_t *f, uint16_t *y_out, uint16_t *rows_out, const uint8_t **pixels_out)
{
    if (f->type != FRAME_TYPE_IMG_CHUNK || f->len < IMG_CHUNK_HDR_LEN)
        return -1;
    uint16_t y = rd16(f->payload + 0);
    uint16_t rows = rd16(f->payload + 2);
    if (rows == 0 || (uint32_t)y + (uint32_t)rows > IMG_HEIGHT)
        return -1;
    uint32_t expected = IMG_CHUNK_HDR_LEN + (uint32_t)rows * IMG_ROW_BYTES;
    if (f->len != expected)
        return -1;
    *y_out = y;
    *rows_out = rows;
    *pixels_out = f->payload + IMG_CHUNK_HDR_LEN;
    return 0;
}

int img_commit_decode(const frame_t *f, uint16_t *hold_sec_out)
{
    if (f->type != FRAME_TYPE_IMG_COMMIT || f->len < 2)
        return -1;
    *hold_sec_out = rd16(f->payload + 0);
    return 0;
}

int mode_decode(const frame_t *f, uint8_t *mode_out)
{
    if (f->type != FRAME_TYPE_MODE || f->len < 1)
        return -1;
    *mode_out = f->payload[0];
    return 0;
}
