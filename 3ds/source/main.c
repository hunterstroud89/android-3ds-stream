#include "app.h"

#include <malloc.h>
#include <stdio.h>
#include <string.h>

#include <curl/curl.h>

#include "power.h"

bool g_irrst_ok = false;
static bool g_am_ok = false;
static bool g_curl_ok = false;
static bool g_soc_ok = false;
extern bool g_irrst_ok;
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

static void present(app_state_t *st);

static void do_reconnect(app_state_t *st) {
    net_disconnect();
    video_reset();
    st->connected = false;
    st->connecting = true;
    snprintf(st->status, sizeof(st->status), "connecting...");
    present(st); /* show "Connecting..." before the (blocking) connect */
    Result r = net_connect(st->host, st->port);
    st->connecting = false;
    if (R_SUCCEEDED(r)) {
        st->connected = true;
        snprintf(st->status, sizeof(st->status), "connected");
        net_log("hello v%s mode=%d sound=%d touchpad=%d", APP_VERSION, (int)st->mode, (int)st->sound_on,
                (int)st->touchpad);
        video_log_state();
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
    if (!g_am_ok) {
        snprintf(st->status, sizeof(st->status), "install unavailable (am)");
        return;
    }
    st->offer_update = false;
    st->update_progress = 0;
    snprintf(st->status, sizeof(st->status), "downloading %s...", st->update_tag);
    ui_draw(st);
    gfxFlushBuffers();
    gfxSwapBuffers();

    Result r = updater_download_and_install(st->update_url, &st->update_progress);
    if (R_SUCCEEDED(r)) {
        snprintf(st->status, sizeof(st->status), "installed %s - restart app", st->update_tag);
        st->update_progress = 100;
    } else {
        snprintf(st->status, sizeof(st->status), "update failed (%08lX)", (unsigned long)r);
        st->update_progress = -1;
        st->offer_update = true; /* allow retry */
    }
}

static void do_disconnect(app_state_t *st) {
    net_disconnect();
    video_reset();
    st->connected = false;
    st->connecting = false;
    snprintf(st->status, sizeof(st->status), "disconnected");
}

/* Fit -> Wide -> Zoom -> Fit */
static void cycle_mode(app_state_t *st) {
    switch (st->mode) {
    case UI_MODE_FIT: st->mode = UI_MODE_WIDE; break;
    case UI_MODE_WIDE: st->mode = UI_MODE_FILL; break;
    default: st->mode = UI_MODE_FIT; break;
    }
    video_set_mode(st->mode);
    net_log("mode -> %d", (int)st->mode);
    if (net_is_connected()) {
        uint8_t ctrl[8] = {0};
        ctrl[0] = A3DS_CTRL_SET_MODE;
        ctrl[1] = (uint8_t)st->mode;
        net_send_packet(A3DS_PKT_CONTROL, ctrl, sizeof(ctrl));
    }
    config_save(st);
}

static void boot_msg(const char *what, Result r) {
    if (R_FAILED(r))
        ui_log("%s init failed: %08lX", what, (unsigned long)r);
}

static void present(app_state_t *st) {
    power_poll();
    ui_draw(st);
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    /* 1. Graphics first, then paint a splash so something always renders. */
    gfxInitDefault();
    gfxSetWide(false);
    osSetSpeedupEnable(true); /* New 3DS 804 MHz + L2; harmless on Old 3DS */

    app_state_t st;
    config_load(&st);
    st.touchpad = false; /* touchpad is a screen you enter, never a boot state */
    ui_init();
    snprintf(st.status, sizeof(st.status), "starting...");
    present(&st);
    present(&st); /* both buffers */

    /* apt/hid/fs/sdmc are already brought up by libctru's __appInit. */

    /* 2. Optional services: each failure is logged, never fatal. */
    Result r = irrstInit();
    g_irrst_ok = R_SUCCEEDED(r);
    boot_msg("irrst", r);

    r = cfguInit();
    boot_msg("cfgu", r);
    bool cfgu_ok = R_SUCCEEDED(r);
    r = power_init(); /* ptmu: real battery level + charge state */
    boot_msg("ptmu", r);

    r = amInit();
    g_am_ok = R_SUCCEEDED(r);
    boot_msg("am", r);

    r = net_init();
    g_soc_ok = R_SUCCEEDED(r);
    boot_msg("soc", r);

    if (g_soc_ok) {
        CURLcode cc = curl_global_init(CURL_GLOBAL_DEFAULT);
        g_curl_ok = (cc == CURLE_OK);
        if (!g_curl_ok)
            ui_log("curl init failed: %d", (int)cc);
    }

    /* MVD is initialised lazily on the first video frame, not here. */
    video_init();
    r = audio_init();
    if (R_FAILED(r))
        ui_log("no audio: dspfirm.cdc? (%08lX)", (unsigned long)r);
    audio_set_enabled(st.sound_on);
    video_set_mode(st.mode);

    snprintf(st.status, sizeof(st.status), "ready");
    present(&st);

    /* 3. Update check on launch (needs net + curl); non-fatal. */
    if (g_soc_ok && g_curl_ok)
        launch_update_check(&st);
    else
        snprintf(st.status, sizeof(st.status), "no network (update check skipped)");
    present(&st);

    /* 4. Connect to NUC bridge (non-fatal if offline) */
    if (g_soc_ok)
        do_reconnect(&st);

    bool touch_was = false;
    bool tp_hold = false; /* finger that tapped "Touchpad" must lift before it drives the tablet */

    while (aptMainLoop() && !st.quit) {
        hidScanInput();
        u32 down = hidKeysDown();
        u32 held_keys = hidKeysHeld();
        if ((down & KEY_START) && (held_keys & KEY_L) && (held_keys & KEY_R))
            st.quit = true;
        else if (down & KEY_START)
            ui_menu_set(!ui_menu_is_open());
        if ((down & KEY_B) && ui_menu_is_open())
            ui_menu_set(false);
        if ((down & KEY_SELECT) && !ui_menu_is_open())
            cycle_mode(&st);
        power_poll();

        touchPosition touch;
        hidTouchRead(&touch);
        bool touching = (hidKeysHeld() & KEY_TOUCH) != 0;
        if (touching && !touch_was) {
            int act = ui_handle_touch(&st, touch, true);
            switch (act) {
            case UI_ACT_MENU:
                ui_menu_set(true);
                break;
            case UI_ACT_MODE:
                cycle_mode(&st);
                break;
            case UI_ACT_SOUND:
                st.sound_on = !st.sound_on;
                audio_set_enabled(st.sound_on);
                config_save(&st);
                break;
            case UI_ACT_TOUCHPAD:
                st.touchpad = true;
                tp_hold = true;
                break;
            case UI_ACT_TOUCHPAD_EXIT:
                st.touchpad = false; /* before input_poll_and_send: no tap leaks to the tablet */
                break;
            case UI_ACT_ABXY:
                st.abxy_xbox = !st.abxy_xbox;
                config_save(&st);
                break;
            case UI_ACT_RECONNECT:
                if (g_soc_ok)
                    do_reconnect(&st);
                break;
            case UI_ACT_WAKE:
                /* The bridge wakes a sleeping tablet (KEYCODE_WAKEUP) when a new
                 * session has no keyframe yet, so a fresh session is the wake. */
                if (g_soc_ok) {
                    do_reconnect(&st);
                    if (st.connected)
                        snprintf(st.status, sizeof(st.status), "waking tablet...");
                }
                break;
            case UI_ACT_DISCONNECT:
                do_disconnect(&st);
                break;
            case UI_ACT_INSTALL_UPDATE:
                do_install_update(&st);
                break;
            case UI_ACT_EXIT:
                st.quit = true;
                break;
            default:
                break;
            }
        }
        touch_was = touching;
        if (!touching)
            tp_hold = false;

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
                video_reset();
                st.connected = false;
                snprintf(st.status, sizeof(st.status), "disconnected");
            }
            {
                /* menu taps must not reach the tablet through touchpad mode */
                bool tp = st.touchpad;
                if (ui_menu_is_open() || tp_hold)
                    st.touchpad = false;
                input_poll_and_send(&st);
                st.touchpad = tp;
            }
        } else {
            st.connected = false;
        }

        video_present();
        video_stats_tick();
        ui_draw(&st);

        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }

    config_save(&st);
    audio_exit();
    video_exit();
    net_exit();
    if (g_curl_ok)
        curl_global_cleanup();

    power_exit();
    if (cfgu_ok)
        cfguExit();
    if (g_irrst_ok)
        irrstExit();
    if (g_am_ok)
        amExit();
    gfxExit();
    return 0;
}
