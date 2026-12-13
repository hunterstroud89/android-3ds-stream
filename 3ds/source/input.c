#include "app.h"

#include <string.h>

static uint32_t g_seq = 0;

void input_poll_and_send(app_state_t *st) {
    if (!net_is_connected())
        return;

    hidScanInput();

    u32 keys = hidKeysHeld();
    circlePosition circle, cstick;
    memset(&cstick, 0, sizeof(cstick));
    if (g_irrst_ok) {
        irrstScanInput();
        keys |= irrstKeysHeld();
        irrstCstickRead(&cstick);
    }
    hidCircleRead(&circle);

    touchPosition touch;
    hidTouchRead(&touch);
    bool touching = (keys & KEY_TOUCH) != 0;

    a3ds_input_t pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.keys = keys;
    pkt.circle_x = circle.dx;
    pkt.circle_y = circle.dy;
    pkt.cstick_x = cstick.dx;
    pkt.cstick_y = cstick.dy;
    pkt.touch_x = touching ? touch.px : 0;
    pkt.touch_y = touching ? touch.py : 0;
    pkt.touch_active = touching ? 1 : 0;
    pkt.abxy_xbox = st->abxy_xbox ? 1 : 0;
    pkt.touchpad = st->touchpad ? 1 : 0;
    pkt.seq = g_seq++;

    net_send_packet(A3DS_PKT_INPUT, &pkt, sizeof(pkt));

    /* Dedicated absolute touch packet when touchpad mode is on */
    if (st->touchpad && touching) {
        a3ds_touch_t tp;
        memset(&tp, 0, sizeof(tp));
        tp.action = A3DS_TOUCH_MOVE;
        tp.x = (uint16_t)((touch.px * 1600) / 320);
        tp.y = (uint16_t)((touch.py * 2560) / 240);
        tp.pressure = 512;
        tp.screen_w = 1600;
        tp.screen_h = 2560;
        net_send_packet(A3DS_PKT_TOUCH, &tp, sizeof(tp));
    }
}
