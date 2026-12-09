/* alarm 回差告警单元测试：make test 时在电脑上运行 */
#include <stdio.h>
#include <limits.h>

#include "../src/alarm.h"

static int failed;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            printf("  失败: %s (第 %d 行)\n", #cond, __LINE__);           \
            failed++;                                                     \
        }                                                                 \
    } while (0)

/* 阈值 75/85，回差 3 */
static alarm_t mk(void)
{
    alarm_t a;
    alarm_init(&a, 75, 85, 3);
    return a;
}

static void test_basic_levels(void)
{
    alarm_t a = mk();
    CHECK(alarm_update(&a, 50, 1) == 0);
    CHECK(alarm_update(&a, 74, 1) == 0);
    CHECK(alarm_update(&a, 75, 1) == 1); /* 正好到阈值就升 */
    CHECK(alarm_update(&a, 85, 1) == 2);
}

/* 阈值附近抖动：颜色不能来回跳 */
static void test_no_flicker(void)
{
    alarm_t a = mk();
    int seq[] = {75, 74, 75, 73, 74, 72, 75};
    for (unsigned i = 0; i < sizeof(seq) / sizeof(seq[0]); i++)
        CHECK(alarm_update(&a, seq[i], 1) == 1);
    CHECK(alarm_update(&a, 71, 1) == 0); /* 低于 75-3=72 才降 */
}

static void test_hot_hysteresis(void)
{
    alarm_t a = mk();
    alarm_update(&a, 86, 1);
    CHECK(alarm_update(&a, 83, 1) == 2); /* 82 以上还是红 */
    CHECK(alarm_update(&a, 82, 1) == 2);
    CHECK(alarm_update(&a, 81, 1) == 1); /* 低于 85-3 降到黄 */
}

/* 直接从 90 掉到 50（比如负载突然停了）：一次降两级 */
static void test_drop_two_levels(void)
{
    alarm_t a = mk();
    alarm_update(&a, 90, 1);
    CHECK(alarm_update(&a, 50, 1) == 0);
}

/* 直接从低温跳到过热：一次升两级 */
static void test_jump_two_levels(void)
{
    alarm_t a = mk();
    CHECK(alarm_update(&a, 40, 1) == 0);
    CHECK(alarm_update(&a, 95, 1) == 2);
}

/* 没有数据复位；再有数据时按当前值判断，不沿用旧等级 */
static void test_no_data_resets(void)
{
    alarm_t a = mk();
    alarm_update(&a, 90, 1);
    CHECK(alarm_update(&a, 0, 0) == 0);
    CHECK(alarm_update(&a, 80, 1) == 1);
}

int main(void)
{
    alarm_t a;
    alarm_init(&a, INT_MIN, INT_MIN + 1, 3);
    CHECK(alarm_update(&a, 0, 1) == 2);
    CHECK(alarm_update(&a, INT_MIN, 1) == 2);
    test_basic_levels();
    test_no_flicker();
    test_hot_hysteresis();
    test_drop_two_levels();
    test_jump_two_levels();
    test_no_data_resets();
    printf(failed ? "alarm: %d 个检查失败\n" : "alarm: 全部通过\n", failed);
    return failed ? 1 : 0;
}
