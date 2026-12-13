#include "app.h"

#include <malloc.h>
#include <stdio.h>
#include <string.h>

#include <curl/curl.h>

static PrintConsole g_bottom;
static uint8_t g_payload[256 * 1024];

static void apply_telemetry(app_state_t *st, const uint8_t *p, uint32_t len) {
    if (len < 18)
        return;
    uint32_t fps_x100 = a3ds_read_u32_le(p + 0);
    st->fps = fps_x100 / 100.0f;
    st->bitrate_bps = a3ds_read_u32_le(p + 4);
    st->audio_active = p[17] != 0;
    st->connected = p[16] != 0;
}

static void do_reconnect(app_state_t *st) {
    net_disconnect();
    st->connected = false;
    snprintf(st->status, sizeof(st->status), "connecting...");
    Result r = net_connect(st->host, st->port);
    if (R_SUCCEEDED(r)) {
        st->connected = true;
        snprintf(st->status, sizeof(st->status), "connected");
        uint8_t ctrl[8] = {0};
        ctrl[0] = A3DS_CTRL_SET_MODE;
        ctrl[1] = (uint8_t)st->mode;
        net_send_packet(A3DS_PKT_CONTROL, ctrl, sizeof(ctrl));
    } else {
        snprintf(st->status, sizeof(st->status), "connect failed (%08lX)", (unsigned long)r);
    }
}

/*
 * Launch-time update check: runs once at startup against GitHub Releases.
 * Fails gracefully when offline or already on latest. If a newer tag exists,
 * offers Install on the bottom screen before/while streaming.
 */
static void launch_update_check(app_state_t *st) {
    snprintf(st->status, sizeof(st->status), "checking updates...");
    ui_draw(st);
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();

    update_info_t info;
    Result r = updater_check(&info);
    if (R_FAILED(r) || !info.ok) {
        snprintf(st->status, sizeof(st->status),
                 info.error[0] ? info.error : "update check skipped");
        st->offer_update = false;
        return;
    }

    if (!info.newer) {
        snprintf(st->status, sizeof(st->status), "up to date (%s)", info.tag);
        st->offer_update = false;
        return;
    }

    st->update_available = true;
    st->offer_update = true;
    strncpy(st->update_tag, info.tag, sizeof(st->update_tag) - 1);
    strncpy(st->update_url, info.cia_url, sizeof(st->update_url) - 1);
    snprintf(st->status, sizeof(st->status), "update %s available", info.tag);
}

static void do_install_update(app_state_t *st) {
    if (!st->update_url[0])
        return;
    st->offer_update = false;
    st->update_progress = 0;
    snprintf(st->status, sizeof(st->status), "downloading %s...", st->update_tag);
    ui_draw(st);
    gfxFlushBuffers();
    gfxSwapBuffers();

    Result r = updater_download_and_install(st->update_url, &st->update_progress);
    if (R_SUCCEEDED(r)) {
        snprintf(st->status, sizeof(st->status), "installed %s — reboot app", st->update_tag);
        st->update_progress = 100;
    } else {
        snprintf(st->status, sizeof(st->status), "update failed (%08lX)", (unsigned long)r);
        st->update_progress = -1;
        st->offer_update = true; /* allow retry */
    }
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    gfxInitDefault();
    gfxSetWide(false);
    consoleInit(GFX_BOTTOM, &g_bottom);

    aptInit();
    amInit();
    hidInit();
    irrstInit();
    cfguInit();
    ptmuInit();

    curl_global_init(CURL_GLOBAL_DEFAULT);

    app_state_t st;
    config_load(&st);
    ui_init();

    Result r = net_init();
    if (R_FAILED(r)) {
        printf("socInit failed: %08lX\n", (unsigned long)r);
    }

    video_init();
    audio_init();
    audio_set_enabled(st.sound_on);
    video_set_mode(st.mode);

    /* --- automatic update check on launch --- */
    launch_update_check(&st);
    ui_draw(&st);
    gfxFlushBuffers();
    gfxSwapBuffers();

    /* Connect to NUC bridge (non-fatal if offline) */
    do_reconnect(&st);

    bool touch_was = false;

    while (aptMainLoop() && !st.quit) {
        hidScanInput();
        u32 down = hidKeysDown();
        if (down & KEY_START)
            st.quit = true;

        touchPosition touch;
        hidTouchRead(&touch);
        bool touching = (hidKeysHeld() & KEY_TOUCH) != 0;
        if (touching && !touch_was) {
            int act = ui_handle_touch(&st, touch, true);
            switch (act) {
            case UI_ACT_MODE:
                st.mode = (ui_video_mode_t)(((int)st.mode + 1) % 3);
                video_set_mode(st.mode);
                if (net_is_connected()) {
                    uint8_t ctrl[8] = {0};
                    ctrl[0] = A3DS_CTRL_SET_MODE;
                    ctrl[1] = (uint8_t)st.mode;
                    net_send_packet(A3DS_PKT_CONTROL, ctrl, sizeof(ctrl));
                }
                config_save(&st);
                break;
            case UI_ACT_SOUND:
                st.sound_on = !st.sound_on;
                audio_set_enabled(st.sound_on);
                config_save(&st);
                break;
            case UI_ACT_TOUCHPAD:
                st.touchpad = !st.touchpad;
                config_save(&st);
                break;
            case UI_ACT_ABXY:
                st.abxy_xbox = !st.abxy_xbox;
                config_save(&st);
                break;
            case UI_ACT_RECONNECT:
                do_reconnect(&st);
                break;
            case UI_ACT_UPDATE:
                launch_update_check(&st);
                break;
            case UI_ACT_INSTALL_UPDATE:
                do_install_update(&st);
                break;
            case UI_ACT_DISMISS_UPDATE:
                st.offer_update = false;
                break;
            case UI_ACT_EXIT:
                st.quit = true;
                break;
            default:
                break;
            }
        }
        touch_was = touching;

        /* Network receive */
        if (net_is_connected()) {
            st.connected = true;
            uint16_t type = 0;
            uint32_t len = 0;
            int n;
            while ((n = net_poll_packet(&type, g_payload, sizeof(g_payload), &len)) > 0) {
                switch (type) {
                case A3DS_PKT_VIDEO:
                    video_feed_nal(g_payload, len);
                    break;
                case A3DS_PKT_AUDIO:
                    audio_feed_pcm((const int16_t *)g_payload, len);
                    break;
                case A3DS_PKT_TELEMETRY:
                    apply_telemetry(&st, g_payload, len);
                    break;
                default:
                    break;
                }
            }
            if (n < 0) {
                st.connected = false;
                snprintf(st.status, sizeof(st.status), "disconnected");
            }
            input_poll_and_send(&st);
        } else {
            st.connected = false;
        }

        video_present();
        ui_draw(&st);

        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }

    config_save(&st);
    audio_exit();
    video_exit();
    net_exit();
    curl_global_cleanup();

    ptmuExit();
    cfguExit();
    irrstExit();
    hidExit();
    amExit();
    aptExit();
    gfxExit();
    return 0;
}
