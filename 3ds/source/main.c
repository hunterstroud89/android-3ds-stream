#include "app.h"

#include <malloc.h>
#include <stdio.h>
#include <string.h>

#include <curl/curl.h>

static PrintConsole g_bottom;
static uint8_t g_payload[256 * 1024];

static void boot_paint(const char *line) {
    printf("\x1b[2J\x1b[1;1H");
    printf(" NUC STREAM  v%s\n", APP_VERSION);
    printf(" --------------------------\n");
    printf(" %s\n", line ? line : "");
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();
}

static void boot_log_append(app_state_t *st, const char *msg) {
    size_t n = strlen(st->boot_log);
    if (n + 1 >= sizeof(st->boot_log))
        return;
    snprintf(st->boot_log + n, sizeof(st->boot_log) - n, "%s%s",
             n ? " | " : "", msg);
}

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
    if (!st->soc_ok) {
        snprintf(st->status, sizeof(st->status), "soc unavailable");
        return;
    }
    net_disconnect();
    st->connected = false;
    snprintf(st->status, sizeof(st->status), "connecting...");
    ui_draw(st);
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();

    Result r = net_connect(st->host, st->port);
    if (R_SUCCEEDED(r)) {
        st->connected = true;
        snprintf(st->status, sizeof(st->status), "connected");
        uint8_t ctrl[8] = {0};
        ctrl[0] = A3DS_CTRL_SET_MODE;
        ctrl[1] = (uint8_t)st->mode;
        net_send_packet(A3DS_PKT_CONTROL, ctrl, sizeof(ctrl));
    } else {
        snprintf(st->status, sizeof(st->status), "connect failed (%08lX)",
                 (unsigned long)r);
    }
}

/*
 * Launch-time update check: runs once at startup against GitHub Releases.
 * Main-thread stack is 256 KiB (RSF StackSize) — enough for mbedTLS.
 * Fails soft when offline / TLS / JSON issues.
 */
static void launch_update_check(app_state_t *st) {
    if (!st->soc_ok) {
        snprintf(st->status, sizeof(st->status), "update skipped (no soc)");
        st->offer_update = false;
        return;
    }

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
    if (!st->update_url[0] || !st->soc_ok)
        return;
    st->offer_update = false;
    st->update_progress = 0;
    snprintf(st->status, sizeof(st->status), "downloading %s...", st->update_tag);
    ui_draw(st);
    gfxFlushBuffers();
    gfxSwapBuffers();

    Result r = updater_download_and_install(st->update_url, &st->update_progress);
    if (R_SUCCEEDED(r)) {
        snprintf(st->status, sizeof(st->status), "installed %s — reboot app",
                 st->update_tag);
        st->update_progress = 100;
    } else {
        snprintf(st->status, sizeof(st->status), "update failed (%08lX)",
                 (unsigned long)r);
        st->update_progress = -1;
        st->offer_update = true; /* allow retry */
    }
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    /* --- Frame 1: graphics + visible boot screen BEFORE anything risky --- */
    gfxInitDefault();
    gfxSetWide(false);
    osSetSpeedupEnable(true); /* New 3DS 804 MHz before MVD/network work */
    consoleInit(GFX_BOTTOM, &g_bottom);
    boot_paint("booting...");

    /* Optional services — each failure is logged, never abort.
     * apt/fs/hid are already up via libctru __appInit before main(). */
    boot_paint("init: am / irrst / cfg / ptm");
    Result am_rc = amInit();
    Result ir_rc = irrstInit();
    Result cfg_rc = cfguInit();
    Result ptm_rc = ptmuInit();

    app_state_t st;
    config_load(&st);
    st.soc_ok = false;
    st.audio_ok = false;
    st.mvd_ok = false;
    st.soc_rc = 0;
    st.audio_rc = 0;
    st.mvd_rc = 0;
    st.boot_log[0] = 0;

    if (R_FAILED(am_rc))
        boot_log_append(&st, "am!");
    if (R_FAILED(ir_rc))
        boot_log_append(&st, "irrst!");
    if (R_FAILED(cfg_rc))
        boot_log_append(&st, "cfg!");
    if (R_FAILED(ptm_rc))
        boot_log_append(&st, "ptm!");

    ui_init();

    /* soc BEFORE curl — libcurl on 3DS needs the socket sysmodule. */
    boot_paint("init: soc");
    st.soc_rc = net_init();
    st.soc_ok = R_SUCCEEDED(st.soc_rc);
    if (!st.soc_ok) {
        char tmp[48];
        snprintf(tmp, sizeof(tmp), "soc %08lX", (unsigned long)st.soc_rc);
        boot_log_append(&st, tmp);
    } else {
        boot_log_append(&st, "soc ok");
    }

    boot_paint("init: curl");
    curl_global_init(CURL_GLOBAL_DEFAULT);

    boot_paint("init: video buffers (MVD deferred)");
    if (R_FAILED(video_init()))
        boot_log_append(&st, "vbuf!");
    else
        boot_log_append(&st, "vbuf ok");
    /* MVD stays lazy — first NAL triggers mvdstdInit. */
    st.mvd_ok = false;
    st.mvd_rc = 0;

    boot_paint("init: ndsp (needs dspfirm.cdc)");
    st.audio_rc = audio_init();
    st.audio_ok = R_SUCCEEDED(st.audio_rc);
    if (!st.audio_ok) {
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "ndsp %08lX (dump dspfirm?)",
                 (unsigned long)st.audio_rc);
        boot_log_append(&st, tmp);
        snprintf(st.status, sizeof(st.status), "audio off — dump dspfirm.cdc");
    } else {
        boot_log_append(&st, "ndsp ok");
        audio_set_enabled(st.sound_on);
    }

    video_set_mode(st.mode);

    if (st.status[0] == 0 || strcmp(st.status, "offline") == 0)
        snprintf(st.status, sizeof(st.status), "ready");

    /* Visible UI before update check / network connect. */
    ui_draw(&st);
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();

    /* --- automatic update check on launch (non-fatal) --- */
    launch_update_check(&st);
    /* Refresh MVD status flags for UI (still deferred until stream). */
    st.mvd_ok = video_mvd_ready();
    st.mvd_rc = video_mvd_result();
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
                    st.mvd_ok = video_mvd_ready();
                    st.mvd_rc = video_mvd_result();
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
    amExit();
    gfxExit();
    return 0;
}
