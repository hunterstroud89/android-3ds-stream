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

    /* Default: the big L/R shoulders are the analog-style triggers (L2/R2 ->
     * Xbox LT/RT) and ZL/ZR are the bumpers (L1/R1 -> LB/RB). */
    if (st->swap_triggers) {
        u32 l = keys & KEY_L, r = keys & KEY_R, zl = keys & KEY_ZL, zr = keys & KEY_ZR;
        keys &= ~(u32)(KEY_L | KEY_R | KEY_ZL | KEY_ZR);
        if (l) keys |= KEY_ZL;
        if (r) keys |= KEY_ZR;
        if (zl) keys |= KEY_L;
        if (zr) keys |= KEY_R;
    }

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
    /* While a finger drives the touch pad, send pad-relative coordinates
     * scaled to 0..319 x 0..239 (the bridge maps that range to the whole
     * tablet screen). */
    uint16_t tx = touch.px, ty = touch.py;
    if (st->touchpad && touching)
        ui_pad_map(touch, &tx, &ty);
    pkt.touch_x = touching ? tx : 0;
    pkt.touch_y = touching ? ty : 0;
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
        tp.x = (uint16_t)((tx * 1600) / 320);
        tp.y = (uint16_t)((ty * 2560) / 240);
        tp.pressure = 512;
        tp.screen_w = 1600;
        tp.screen_h = 2560;
        net_send_packet(A3DS_PKT_TOUCH, &tp, sizeof(tp));
    }
}
