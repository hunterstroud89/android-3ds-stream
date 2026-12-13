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
#define NET_MAX_VIDEO_PER_VBLANK 3
#define NET_BUDGET_MS 12
static bool g_sound_cfg = true;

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

/* CONTROL opcode 1: mute/unmute - the bridge stops/starts sending audio. */
static void send_mute(const app_state_t *st) {
    if (!net_is_connected())
        return;
    uint8_t ctrl[8] = {0};
    ctrl[0] = A3DS_CTRL_MUTE;
    ctrl[1] = st->sound_on ? 0 : 1;
    net_send_packet(A3DS_PKT_CONTROL, ctrl, sizeof(ctrl));
}

/* Tell the NUC journal whether tablet audio can work on this 3DS. */
static void log_audio_status(void) {
    bool fw = audio_dspfirm_present();
    if (audio_is_ready())
        net_log("audio_init=OK ndsp=ready dspfirm=%s sound_on=%d", fw ? "present" : "absent", (int)g_sound_cfg);
    else
        net_log("audio_init=FAILED rc=0x%08lX dspfirm=%s (%s)", (unsigned long)audio_init_result(),
                fw ? "present" : "MISSING /3ds/dspfirm.cdc", fw ? "ndspInit failed" : "dump DSP firmware with DSP1");
}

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
        /* audio=mono: this build plays 32728 Hz s16le MONO (the bridge keeps
         * sending stereo to older builds that don't say so) */
        net_log("hello v%s mode=%d sound=%d touchpad=%d swap_triggers=%d audio=mono", APP_VERSION, (int)st->mode,
                (int)st->sound_on, (int)st->touchpad, (int)st->swap_triggers);
        video_log_state();
        log_audio_status();
        {
            int rrc = 0, rv = 0;
            net_rcvbuf_info(&rrc, &rv);
            net_log("net rcvbuf set_rc=%d value=%d rx=256K ring=512K rxthread=1", rrc, rv);
        }
        send_mute(st);
        uint8_t ctrl[8] = {0};
        ctrl[0] = A3DS_CTRL_SET_MODE;
        ctrl[1] = (uint8_t)st->mode;
        net_send_packet(A3DS_PKT_CONTROL, ctrl, sizeof(ctrl));
    } else {
        snprintf(st->status, sizeof(st->status), "connect failed (%08lX)", (unsigned long)r);
    }
}

/*
 * Update check: runs on a background thread so it never blocks connecting,
 * video or input. Started once automatically after the first connect and on
 * demand from the quick menu ("Check for Updates").
 */
static volatile int g_upd_state = 0; /* 0 idle, 1 running, 2 finished */
static update_info_t g_upd_info;
static Result g_upd_rc = 0;
static Thread g_upd_thread = NULL;
static bool g_upd_manual = false;

static void update_thread(void *arg) {
    (void)arg;
    g_upd_rc = updater_check(&g_upd_info);
    g_upd_state = 2;
}

static void start_update_check(app_state_t *st, bool manual) {
    if (!g_soc_ok || !g_curl_ok) {
        if (manual)
            snprintf(st->status, sizeof(st->status), "no network (update check skipped)");
        return;
    }
    if (g_upd_state == 1)
        return; /* already running */
    if (g_upd_thread) {
        threadJoin(g_upd_thread, U64_MAX);
        threadFree(g_upd_thread);
        g_upd_thread = NULL;
    }
    g_upd_manual = manual;
    g_upd_state = 1;
    st->checking_update = true;
    if (manual)
        snprintf(st->status, sizeof(st->status), "checking updates...");
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    /* lower priority than the UI thread; big stack for mbedTLS */
    g_upd_thread = threadCreate(update_thread, NULL, 128 * 1024, prio + 1, -2, false);
    if (!g_upd_thread) {
        g_upd_state = 0;
        st->checking_update = false;
        if (manual)
            snprintf(st->status, sizeof(st->status), "update check failed to start");
    }
}

static void poll_update_check(app_state_t *st) {
    if (g_upd_state != 2)
        return;
    g_upd_state = 0;
    st->checking_update = false;
    if (g_upd_thread) {
        threadJoin(g_upd_thread, U64_MAX);
        threadFree(g_upd_thread);
        g_upd_thread = NULL;
    }
    const update_info_t *info = &g_upd_info;
    if (R_FAILED(g_upd_rc) || !info->ok) {
        if (g_upd_manual)
            snprintf(st->status, sizeof(st->status), "%s", info->error[0] ? info->error : "update check failed");
        return;
    }
    if (!info->newer) {
        if (g_upd_manual)
            snprintf(st->status, sizeof(st->status), "up to date (%s)", info->tag);
        return;
    }
    st->update_available = true;
    st->offer_update = true;
    strncpy(st->update_tag, info->tag, sizeof(st->update_tag) - 1);
    strncpy(st->update_url, info->cia_url, sizeof(st->update_url) - 1);
    snprintf(st->status, sizeof(st->status), "update %s available", info->tag);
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

/* Video mode from the Menu's Fit / Fill / Wide segments */
static void set_mode(app_state_t *st, ui_video_mode_t m) {
    if (m == st->mode)
        return;
    st->mode = m;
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
    st.touchpad = false; /* runtime only: true while a finger drives the touch pad */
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
    g_sound_cfg = st.sound_on;
    audio_set_enabled(st.sound_on);
    video_set_mode(st.mode);

    snprintf(st.status, sizeof(st.status), "ready");
    present(&st);

    /* 3. Connect to the NUC bridge immediately (non-fatal if offline). The
     * update check no longer runs first - it goes on a background thread below. */
    if (g_soc_ok)
        do_reconnect(&st);
    else
        snprintf(st.status, sizeof(st.status), "no network");

    /* 4. Background update check (non-blocking; result shows up in the menu). */
    start_update_check(&st, false);

    bool touch_was = false;
    bool pad_drive = false; /* this finger went down on the touch pad (not a wake tap / button) */
    u64 rx_log_ms = 0;

    while (aptMainLoop() && !st.quit) {
        /* Every physical button belongs to the tablet: the UI is touch only
         * (no START/SELECT/B shortcuts). Quit lives in the Menu (top-left pill). */
        hidScanInput();
        power_poll();

        touchPosition touch;
        hidTouchRead(&touch);
        bool touching = (hidKeysHeld() & KEY_TOUCH) != 0;
        if (touching && !touch_was) {
            int act = ui_handle_touch(&st, touch, true);
            pad_drive = (act == UI_ACT_PAD);
            switch (act) {
            case UI_ACT_MENU:
                ui_menu_set(true);
                break;
            case UI_ACT_MENU_CLOSE:
                ui_menu_set(false);
                break;
            case UI_ACT_TRIGGERS:
                st.swap_triggers = !st.swap_triggers;
                net_log("swap_triggers -> %d", (int)st.swap_triggers);
                config_save(&st);
                break;
            case UI_ACT_MODE_FIT:
                set_mode(&st, UI_MODE_FIT);
                break;
            case UI_ACT_MODE_FILL:
                set_mode(&st, UI_MODE_FILL);
                break;
            case UI_ACT_MODE_WIDE:
                set_mode(&st, UI_MODE_WIDE);
                break;
            case UI_ACT_SOUND:
                st.sound_on = !st.sound_on;
                g_sound_cfg = st.sound_on;
                audio_set_enabled(st.sound_on);
                send_mute(&st); /* bridge stops/starts streaming audio mid-session */
                net_log("sound -> %d", (int)st.sound_on);
                config_save(&st);
                break;
            case UI_ACT_ABXY:
                st.abxy_xbox = !st.abxy_xbox;
                config_save(&st);
                break;
            case UI_ACT_RECONNECT:
                if (g_soc_ok)
                    do_reconnect(&st);
                break;
            case UI_ACT_DISCONNECT:
                do_disconnect(&st);
                break;
            case UI_ACT_INSTALL_UPDATE:
                do_install_update(&st);
                break;
            case UI_ACT_UPDATE:
                start_update_check(&st, true);
                break;
            case UI_ACT_DISMISS_UPDATE:
                st.offer_update = false;
                st.update_available = false;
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
            pad_drive = false;
        else
            ui_touch_activity(); /* no idle dim while a finger is down */

        /* Network receive */
        if (net_is_connected()) {
            st.connected = true;
            uint16_t type = 0;
            uint32_t len = 0;
            int n = 0;
            /* Pull everything the socket has into the receive buffer, then decode
             * at most NET_MAX_VIDEO_PER_VBLANK video NALs / NET_BUDGET_MS per
             * vblank so a burst can't starve input polling and the UI. The rest
             * stays buffered for the next vblank. */
            net_pump();
            int video_n = 0;
            u64 t0 = osGetTime();
            while ((n = net_poll_packet(&type, g_payload, sizeof(g_payload), &len)) > 0) {
                switch (type) {
                case A3DS_PKT_VIDEO:
                    video_feed_nal(g_payload, len);
                    video_n++;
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
                if (video_n >= NET_MAX_VIDEO_PER_VBLANK || osGetTime() - t0 >= NET_BUDGET_MS)
                    break;
            }
            if (n < 0) {
                video_reset();
                st.connected = false;
                snprintf(st.status, sizeof(st.status), "disconnected");
            }
            /* only a finger that went down on the pad (menu closed) touches the tablet */
            st.touchpad = pad_drive && touching && !ui_menu_is_open();
            input_poll_and_send(&st);
            {
                u64 nowms = osGetTime();
                if (nowms - rx_log_ms >= 10000) {
                    rx_log_ms = nowms;
                    u32 peak = 0, fullw = 0;
                    int c2 = 0;
                    net_rx_info(&peak, &fullw, &c2);
                    net_log("rxthread peak_ring=%luB full_waits=%lu n3ds=%d", (unsigned long)peak,
                            (unsigned long)fullw, c2);
                }
            }
        } else {
            st.connected = false;
        }

        poll_update_check(&st);
        video_present();
        video_stats_tick();
        ui_draw(&st);

        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }

    config_save(&st);
    if (g_upd_thread) {
        /* give an in-flight check a moment; process exit reaps it anyway */
        if (threadJoin(g_upd_thread, 1500000000ULL) == 0)
            threadFree(g_upd_thread);
        g_upd_thread = NULL;
    }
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
