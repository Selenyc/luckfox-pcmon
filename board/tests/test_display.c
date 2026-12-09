/* Exercise the in-memory rendering path without opening hardware. */
#include "../src/lcd.c"
#include "../src/ui.c"
#include <assert.h>
#include <limits.h>

int main(void)
{
    assert(pct_x10_of(UINT32_MAX, 1) == 1000);
    assert(pct_x10_of(UINT32_MAX, 0) == 0);
    assert(pct_x10_of(1, 4) == 250);
    struct fb_var_screeninfo var = {.xres = LCD_W, .yres = LCD_H, .bits_per_pixel = 16};
    struct fb_fix_screeninfo fix = {.line_length = LCD_W * 2, .smem_len = sizeof(framebuf)};
    assert(fb_layout_ok(&var, &fix));
    fix.line_length--;
    assert(!fb_layout_ok(&var, &fix));
    fix.line_length++;
    fix.smem_len--;
    assert(!fb_layout_ok(&var, &fix));
    fix.line_length = UINT32_MAX;
    assert(!fb_layout_ok(&var, &fix));
    fb_fill(0);
    fb_rect(INT_MAX, INT_MIN, INT_MAX, INT_MIN, 1);
    fb_rect(INT_MIN, 0, INT_MIN, 1, 1);
    fb_rect(LCD_W - 1, LCD_H - 1, INT_MAX, INT_MAX, 0xabcd);
    assert(framebuf[sizeof(framebuf) - 2] == 0xab);
    assert(framebuf[sizeof(framebuf) - 1] == 0xcd);
    for (size_t i = 0; i < sizeof(framebuf) - 2; i++) assert(framebuf[i] == 0);
    puts("display: OK");
    return 0;
}
