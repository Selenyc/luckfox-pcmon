/* White-box host tests. No device, listener or sender is opened. */
#define main pcmon_entry
#include "../src/main.c"
#undef main
#include <assert.h>

int main(void)
{
    state_t st;
    state_init(&st, 3000);
    frame_t f = {.type = FRAME_TYPE_SENS, .version = PROTO_VERSION, .len = SENS_PAYLOAD_LEN};
    handle_frame(&st, &f, 100);
    assert(st.have_sens && !st.have_data);
    f.type = FRAME_TYPE_HW;
    f.len = HW_PAYLOAD_LEN;
    f.payload[2] = 749 >> 8;
    f.payload[3] = 749 & 255;
    handle_frame(&st, &f, 200);
    assert(st.have_data && st.last_rx_ms == 200 && !st.cpu_alarm.level);
    f.payload[3]++;
    handle_frame(&st, &f, 300);
    assert(st.cpu_alarm.level == 1);
    st.stale = 1;
    f.type = 42;
    handle_frame(&st, &f, 400);
    assert(st.unknown == 1 && st.stale && st.last_rx_ms == 300);
    f.type = FRAME_TYPE_SENS;
    f.len = SENS_PAYLOAD_LEN;
    handle_frame(&st, &f, 500);
    assert(st.sens_rx_ms == 500 && st.stale && st.last_rx_ms == 300);
    puts("monitor: OK");
    return 0;
}
