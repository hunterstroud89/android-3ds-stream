#include "app.h"

#include <stdio.h>
#include <string.h>

/* Bottom screen 320x240 — dark monospace homelab UI (console). */

typedef struct {
    int x, y, w, h;
    const char *label;
    int action;
} ui_btn_t;

static ui_btn_t g_btns[16];
static int g_nbtn = 0;

static void add_btn(int x, int y, int w, int h, const char *label, int action) {
    if (g_nbtn >= 16)
        return;
    g_btns[g_nbtn++] = (ui_btn_t){x, y, w, h, label, action};
}

void ui_init(void) {
    g_nbtn = 0;
    /* 2x2 big taps */
    add_btn(8, 70, 148, 48, "MODE", UI_ACT_MODE);
    add_btn(164, 70, 148, 48, "SOUND", UI_ACT_SOUND);
    add_btn(8, 126, 148, 48, "TOUCHPAD", UI_ACT_TOUCHPAD);
    add_btn(164, 126, 148, 48, "ABXY", UI_ACT_ABXY);
    /* bottom action bar */
    add_btn(8, 190, 96, 40, "RECONNECT", UI_ACT_RECONNECT);
    add_btn(112, 190, 96, 40, "UPDATE", UI_ACT_UPDATE);
    add_btn(216, 190, 96, 40, "EXIT", UI_ACT_EXIT);
}

static void draw_box(PrintConsole *con, int x, int y, int w, int h) {
    (void)con;
    (void)x;
    (void)y;
    (void)w;
    (void)h;
}

static const char *mode_name(ui_video_mode_t m) {
    switch (m) {
    case UI_MODE_FILL: return "Fill";
    case UI_MODE_WIDE: return "Wide";
    default: return "Fit";
    }
}

void ui_draw(app_state_t *st) {
    printf("\x1b[2J"); /* clear bottom console */

    /* Header */
    printf("\x1b[1;1H");
    printf("\x1b[37;40m NUC STREAM ");
    if (st->connected)
        printf("\x1b[32m*\x1b[37m LIVE ");
    else
        printf("\x1b[31m*\x1b[37m DOWN ");
    printf("  v%s \n", APP_VERSION);

    /* Telemetry strip */
    printf("\x1b[3;1H");
    printf(" %s:%u\n", st->host, (unsigned)st->port);
    printf(" FPS %.1f  BR %u kbps  AUD %s\n",
           st->fps,
           (unsigned)(st->bitrate_bps / 1000),
           st->audio_active ? "On" : "Off");
    printf(" %s\n", st->status);
    /* Subsystem health — soc / ndsp / mvd (lazy) */
    printf(" soc:%s ndsp:%s mvd:%s\n",
           st->soc_ok ? "ok" : "FAIL",
           st->audio_ok ? "ok" : "off",
           st->mvd_ok ? "ok" : (st->mvd_rc ? "FAIL" : "lazy"));
    if (st->boot_log[0])
        printf(" %s\n", st->boot_log);

    /* Update offer banner (below telemetry / boot diagnostics) */
    if (st->offer_update) {
        printf("\x1b[9;1H");
        printf("\x1b[30;42m UPDATE %s available!          \x1b[0m\n", st->update_tag);
        printf("\x1b[30;42m Tap INSTALL or dismiss UPDATE \x1b[0m\n");
    } else if (st->update_progress >= 0) {
        printf("\x1b[9;1H");
        printf(" Downloading update... %d%%\n", st->update_progress);
        int bars = st->update_progress / 5;
        printf(" [");
        for (int i = 0; i < 20; i++)
            putchar(i < bars ? '#' : '-');
        printf("]\n");
    }

    /* Buttons */
    printf("\x1b[10;1H");
    printf(" +--------------+  +--------------+\n");
    printf(" | MODE %-6s |  | SOUND %-5s |\n",
           mode_name(st->mode), st->sound_on ? "On" : "Off");
    printf(" +--------------+  +--------------+\n");
    printf(" +--------------+  +--------------+\n");
    printf(" | TOUCH %-5s |  | ABXY %-6s |\n",
           st->touchpad ? "On" : "Off",
           st->abxy_xbox ? "Xbox" : "Nint");
    printf(" +--------------+  +--------------+\n");
    printf("\n");
    printf(" [RECONNECT] [UPDATE] [EXIT]\n");

    if (st->offer_update) {
        printf("\n [INSTALL UPDATE]  [DISMISS]\n");
    }

    (void)draw_box;
}

int ui_handle_touch(app_state_t *st, touchPosition touch, bool pressed) {
    if (!pressed)
        return UI_ACT_NONE;

    int x = touch.px;
    int y = touch.py;

    if (st->offer_update) {
        /* Install / dismiss hit zones near bottom text */
        if (y >= 210 && x < 160)
            return UI_ACT_INSTALL_UPDATE;
        if (y >= 210 && x >= 160)
            return UI_ACT_DISMISS_UPDATE;
    }

    for (int i = 0; i < g_nbtn; i++) {
        ui_btn_t *b = &g_btns[i];
        if (x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h)
            return b->action;
    }
    return UI_ACT_NONE;
}
