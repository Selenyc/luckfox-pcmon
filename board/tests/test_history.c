/* history 环形缓冲区单元测试：make test 时在电脑上运行 */
#include <stdio.h>

#include "../src/history.h"

static int failed;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            printf("  失败: %s (第 %d 行)\n", #cond, __LINE__);           \
            failed++;                                                     \
        }                                                                 \
    } while (0)

static void test_empty(void)
{
    history_t h;
    hist_init(&h);
    CHECK(hist_count(&h) == 0);
    CHECK(hist_get(&h, 0) == -1);
    CHECK(hist_get(&h, -1) == -1);
}

static void test_partial(void)
{
    history_t h;
    hist_init(&h);
    for (int i = 0; i < 5; i++)
        hist_push(&h, i * 10);
    CHECK(hist_count(&h) == 5);
    CHECK(hist_get(&h, 0) == 0);  /* 最旧 */
    CHECK(hist_get(&h, 4) == 40); /* 最新 */
    CHECK(hist_get(&h, 5) == -1);
}

static void test_exact_full(void)
{
    history_t h;
    hist_init(&h);
    for (int i = 0; i < HIST_LEN; i++)
        hist_push(&h, i % 101);
    CHECK(hist_count(&h) == HIST_LEN);
    CHECK(hist_get(&h, 0) == 0);
    CHECK(hist_get(&h, HIST_LEN - 1) == (HIST_LEN - 1) % 101);
}

static void test_overwrite(void)
{
    history_t h;
    hist_init(&h);
    /* 写 HIST_LEN + 7 个，最旧的 7 个应被覆盖 */
    for (int i = 0; i < HIST_LEN + 7; i++)
        hist_push(&h, i % 100);
    CHECK(hist_count(&h) == HIST_LEN);
    CHECK(hist_get(&h, 0) == 7);
    CHECK(hist_get(&h, HIST_LEN - 1) == (HIST_LEN + 6) % 100);
    /* 连续性：每个都比前一个大 1（模 100） */
    int ok = 1;
    for (int i = 1; i < HIST_LEN; i++)
        if (hist_get(&h, i) != (hist_get(&h, i - 1) + 1) % 100)
            ok = 0;
    CHECK(ok);
}

static void test_clamp(void)
{
    history_t h;
    hist_init(&h);
    hist_push(&h, -5);
    hist_push(&h, 250);
    CHECK(hist_get(&h, 0) == 0);
    CHECK(hist_get(&h, 1) == 100);
}

static void test_many_wraps(void)
{
    history_t h;
    hist_init(&h);
    for (int i = 0; i < HIST_LEN * 1000 + 3; i++)
        hist_push(&h, i % 2 ? 100 : 0);
    CHECK(hist_count(&h) == HIST_LEN);
    /* 最后写的是 i = HIST_LEN*1000+2（偶数）-> 0 */
    CHECK(hist_get(&h, HIST_LEN - 1) == 0);
    CHECK(hist_get(&h, HIST_LEN - 2) == 100);
}

/* 没有数据的格：占一个位置，读出来是 HIST_NONE，不会被截成 100 */
static void test_none(void)
{
    history_t h;
    hist_init(&h);
    hist_push(&h, 30);
    hist_push_none(&h);
    hist_push(&h, 40);
    CHECK(hist_count(&h) == 3);
    CHECK(hist_get(&h, 0) == 30);
    CHECK(hist_get(&h, 1) == HIST_NONE);
    CHECK(hist_get(&h, 2) == 40);
    hist_push(&h, HIST_NONE); /* 用普通 push 传 255 会被截成 100，不会变成"没有数据" */
    CHECK(hist_get(&h, 3) == 100);
    for (int i = 0; i < HIST_LEN - 2; i++) hist_push_none(&h);
    CHECK(hist_count(&h) == HIST_LEN);
    CHECK(hist_get(&h, 0) == 40);
    CHECK(hist_get(&h, 1) == 100);
    CHECK(hist_get(&h, HIST_LEN - 1) == HIST_NONE);
    CHECK(hist_get(&h, HIST_LEN) == -1);
}

int main(void)
{
    struct { const char *name; void (*fn)(void); } cases[] = {
        {"空缓冲区", test_empty},
        {"未写满", test_partial},
        {"刚好写满", test_exact_full},
        {"写满后覆盖最旧", test_overwrite},
        {"超范围截断", test_clamp},
        {"多次回绕", test_many_wraps},
        {"没有数据的格", test_none},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int before = failed;
        cases[i].fn();
        printf("%s %s\n", failed == before ? "通过" : "失败", cases[i].name);
    }
    if (failed)
        printf("history: 有 %d 项检查失败\n", failed);
    else
        printf("history: 全部通过\n");
    return failed ? 1 : 0;
}
