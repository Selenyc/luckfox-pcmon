/*
 * test_protocol.c - protocol.c 的单元测试，在电脑（WSL）上用原生 gcc 编译运行
 *   make test
 */
#include "../src/protocol.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            failures++;                                                   \
        }                                                                 \
    } while (0)

/* 手工组一帧，和 Python 的 build_frame 做同样的事 */
static size_t make_frame(uint8_t *out, uint8_t type, uint16_t seq, const uint8_t *payload, uint16_t len)
{
    out[0] = PROTO_MAGIC0;
    out[1] = PROTO_MAGIC1;
    out[2] = PROTO_VERSION;
    out[3] = type;
    out[4] = seq >> 8;
    out[5] = seq & 0xFF;
    out[6] = len >> 8;
    out[7] = len & 0xFF;
    memcpy(out + 8, payload, len);
    uint16_t crc = crc16_ccitt(out + 2, 6 + len);
    out[8 + len] = crc >> 8;
    out[9 + len] = crc & 0xFF;
    return 10 + len;
}

static const uint8_t PL[3] = {0x11, 0x22, 0x33};

static void test_crc(void)
{
    CHECK(crc16_ccitt((const uint8_t *)"123456789", 9) == 0x29B1);
}

static void test_single_frame(void)
{
    uint8_t buf[64];
    size_t n = make_frame(buf, 7, 42, PL, 3);
    parser_t p;
    frame_t f;
    parser_init(&p);
    parser_feed(&p, buf, n);
    CHECK(parser_next(&p, &f) == 1);
    CHECK(f.type == 7 && f.seq == 42 && f.len == 3 && memcmp(f.payload, PL, 3) == 0);
    CHECK(parser_next(&p, &f) == 0);
    CHECK(p.n == 0);
}

/* 粘包：两帧一次到达 */
static void test_two_frames_stuck(void)
{
    uint8_t buf[64];
    size_t n = make_frame(buf, 1, 1, PL, 3);
    n += make_frame(buf + n, 1, 2, PL, 0);
    parser_t p;
    frame_t f;
    parser_init(&p);
    parser_feed(&p, buf, n);
    CHECK(parser_next(&p, &f) == 1 && f.seq == 1);
    CHECK(parser_next(&p, &f) == 1 && f.seq == 2 && f.len == 0);
    CHECK(parser_next(&p, &f) == 0);
}

/* 半包：一个字节一个字节喂，只在最后一个字节时出帧 */
static void test_byte_by_byte(void)
{
    uint8_t buf[64];
    size_t n = make_frame(buf, 1, 9, PL, 3);
    parser_t p;
    frame_t f;
    parser_init(&p);
    for (size_t i = 0; i < n; i++) {
        parser_feed(&p, buf + i, 1);
        int got = parser_next(&p, &f);
        CHECK(got == (i == n - 1));
    }
    CHECK(f.seq == 9);
    CHECK(p.stats.bytes_skipped == 0);
}

/* 开头有垃圾字节（包括一个孤立的 A5） */
static void test_leading_garbage(void)
{
    uint8_t buf[64] = {0x00, 0xA5, 0xFF, 0x5A, 0x12};
    size_t n = 5 + make_frame(buf + 5, 1, 3, PL, 3);
    parser_t p;
    frame_t f;
    parser_init(&p);
    parser_feed(&p, buf, n);
    CHECK(parser_next(&p, &f) == 1 && f.seq == 3);
    CHECK(p.stats.bytes_skipped == 5);
}

/* CRC 错的帧被丢掉，紧跟的正确帧能正常取出 */
static void test_crc_error_then_good(void)
{
    uint8_t buf[64];
    size_t n = make_frame(buf, 1, 1, PL, 3);
    buf[9] ^= 0x01; /* 改坏一个 payload 字节 */
    n += make_frame(buf + n, 1, 2, PL, 3);
    parser_t p;
    frame_t f;
    parser_init(&p);
    parser_feed(&p, buf, n);
    CHECK(parser_next(&p, &f) == 1 && f.seq == 2);
    CHECK(p.stats.crc_err == 1);
    CHECK(p.stats.frames_ok == 1);
}

/* 长度超限：不能一直傻等 60000 字节，要马上丢掉重新找帧头 */
static void test_len_too_big(void)
{
    uint8_t buf[64] = {0xA5, 0x5A, 1, 1, 0, 1, 0xEA, 0x60}; /* len = 60000 */
    size_t n = 8 + make_frame(buf + 8, 1, 5, PL, 3);
    parser_t p;
    frame_t f;
    parser_init(&p);
    parser_feed(&p, buf, n);
    CHECK(parser_next(&p, &f) == 1 && f.seq == 5);
    CHECK(p.stats.len_err == 1);
}

/* 缓冲区满了 feed 只收一部分，取完帧后能继续收 */
static void test_buffer_full(void)
{
    static uint8_t big[PROTO_BUF_SIZE + 100];
    memset(big, 0x00, sizeof(big));
    parser_t p;
    frame_t f;
    parser_init(&p);
    CHECK(parser_feed(&p, NULL, 0) == 0);
    size_t took = parser_feed(&p, big, sizeof(big));
    CHECK(took == PROTO_BUF_SIZE);
    CHECK(parser_next(&p, &f) == 0);
    CHECK(p.n == 0); /* 全是垃圾，应该被清空 */
    uint8_t buf[64];
    size_t n = make_frame(buf, 1, 8, PL, 3);
    parser_feed(&p, buf, n);
    CHECK(parser_next(&p, &f) == 1 && f.seq == 8);
}

/* 交叉验证：解析 Python gen_vectors.py 生成的文件 */
static void test_python_vectors(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        printf("  FAIL 打不开 %s（先运行 pc/gen_vectors.py）\n", path);
        failures++;
        return;
    }
    uint8_t buf[256];
    size_t n = fread(buf, 1, sizeof(buf), fp);
    fclose(fp);

    parser_t p;
    frame_t f;
    hw_status_t hw;
    parser_init(&p);
    parser_feed(&p, buf, n);

    CHECK(parser_next(&p, &f) == 1);
    CHECK(f.seq == 1 && hw_decode(&f, &hw) == 0);
    CHECK(hw.cpu_pct_x10 == 123 && hw.cpu_temp_x10 == 0xFFFF);
    CHECK(hw.mem_used_mb == 14567 && hw.mem_total_mb == 31890);
    CHECK(hw.gpu_pct == 42 && hw.gpu_temp_c == 61);
    CHECK(hw.vram_used_mb == 3499 && hw.vram_total_mb == 16303);
    CHECK(hw.net_rx_kbs == 1234 && hw.net_tx_kbs == 56);

    CHECK(parser_next(&p, &f) == 1);
    CHECK(f.seq == 65535 && hw_decode(&f, &hw) == 0);
    CHECK(hw.cpu_pct_x10 == 1000 && hw.cpu_temp_x10 == 755);
    CHECK(hw.mem_used_mb == 0xFFFFFFFF && hw.mem_total_mb == 0xFFFFFFFF);
    CHECK(hw.gpu_pct == 100 && hw.gpu_temp_c == 0xFF);
    CHECK(hw.vram_used_mb == 0xFFFF && hw.vram_total_mb == 0xFFFF);
    CHECK(hw.net_rx_kbs == 0xFFFFFFFF && hw.net_tx_kbs == 0);

    /* 第 3 帧：type 2，各项都有数据 */
    sensors_t s;
    CHECK(parser_next(&p, &f) == 1);
    CHECK(f.seq == 2 && f.type == FRAME_TYPE_SENS && sens_decode(&f, &s) == 0);
    CHECK(s.cpu_power_x10 == 523 && s.cpu_clock_mhz == 5615);
    CHECK(s.gpu_power_x10 == 3240 && s.gpu_clock_mhz == 2730 && s.gpu_fan_pct == 35);
    CHECK(hw_decode(&f, &hw) != 0); /* type 2 不能被当成 type 1 解 */

    /* 第 4 帧：type 2，全部没有数据 */
    CHECK(parser_next(&p, &f) == 1);
    CHECK(f.seq == 3 && sens_decode(&f, &s) == 0);
    CHECK(s.cpu_power_x10 == NO_U16 && s.cpu_clock_mhz == NO_U16);
    CHECK(s.gpu_power_x10 == NO_U16 && s.gpu_clock_mhz == NO_U16 && s.gpu_fan_pct == NO_U8);

    CHECK(parser_next(&p, &f) == 0);
}

static void test_maximum_frame_splits(void)
{
    uint8_t bytes[PROTO_MAX_FRAME], payload[PROTO_MAX_PAYLOAD];
    memset(payload, PROTO_MAGIC0, sizeof(payload));
    size_t n = make_frame(bytes, 42, 65535, payload, sizeof(payload));
    for (size_t cut = 0; cut < n; cut++) {
        parser_t p;
        frame_t f;
        parser_init(&p);
        CHECK(parser_feed(&p, bytes, cut) == cut);
        CHECK(!parser_next(&p, &f));
        CHECK(parser_feed(&p, bytes + cut, n - cut) == n - cut);
        CHECK(parser_next(&p, &f) && f.len == sizeof(payload));
        CHECK(!memcmp(f.payload, payload, sizeof(payload)) && !p.n);
    }
}

static void test_hw_decode_rejects(void)
{
    frame_t f = {.type = FRAME_TYPE_HW, .len = 25};
    hw_status_t hw;
    CHECK(hw_decode(&f, &hw) != 0);
    f.type = 2;
    f.len = HW_PAYLOAD_LEN;
    CHECK(hw_decode(&f, &hw) != 0);
}

/* type 2：太短拒绝；更长（新版电脑端往后追加了字段）照样解前 9 字节 */
static void test_sens_decode_len(void)
{
    frame_t f = {.type = FRAME_TYPE_SENS, .len = SENS_PAYLOAD_LEN - 1};
    sensors_t s;
    CHECK(sens_decode(&f, &s) != 0);
    f.type = FRAME_TYPE_HW;
    f.len = SENS_PAYLOAD_LEN;
    CHECK(sens_decode(&f, &s) != 0);

    f.type = FRAME_TYPE_SENS;
    f.len = SENS_PAYLOAD_LEN + 4;
    const uint8_t pl[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0xEE, 0xEE, 0xEE, 0xEE};
    memcpy(f.payload, pl, sizeof(pl));
    CHECK(sens_decode(&f, &s) == 0);
    CHECK(s.cpu_power_x10 == 0x0102 && s.cpu_clock_mhz == 0x0304);
    CHECK(s.gpu_power_x10 == 0x0506 && s.gpu_clock_mhz == 0x0708 && s.gpu_fan_pct == 0x09);
}

#define RUN(t, ...)                    \
    do {                               \
        int before = failures;         \
        t(__VA_ARGS__);                \
        printf("%s %s\n", failures == before ? "ok  " : "FAIL", #t); \
    } while (0)

int main(int argc, char **argv)
{
    RUN(test_crc);
    RUN(test_single_frame);
    RUN(test_two_frames_stuck);
    RUN(test_byte_by_byte);
    RUN(test_leading_garbage);
    RUN(test_crc_error_then_good);
    RUN(test_len_too_big);
    RUN(test_buffer_full);
    RUN(test_maximum_frame_splits);
    RUN(test_hw_decode_rejects);
    RUN(test_sens_decode_len);
    RUN(test_python_vectors, argc > 1 ? argv[1] : "tests/vectors.bin");
    printf(failures ? "\n%d 个检查失败\n" : "\n全部通过\n", failures);
    return failures ? 1 : 0;
}
