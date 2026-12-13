#include "app.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "gfx2d.h"

/*
 * Software-rendered UI (no libctru console, no GPU): every frame is fully
 * repainted into the back buffer, so there is no flicker / half-drawn text.
 *
 * Layout ideas borrowed from 3dsDL (ankushKun/3dsDL): the top screen shows
 * (status), the bottom screen does (touch controls); few large buttons;
 * action tabs along the bottom edge; one accent colour.
 *
 * Bottom screen is 320x240. All hitboxes below are the exact rectangles
 * that get drawn.
 */

/* Palette: dark homelab + emerald (matches icon/banner). */
#define C_BG_TOP    0x0B0E14
#define C_BG_BOT    0x131A24
#define C_PANEL     0x1A2230
#define C_PANEL_HI  0x2A3547
#define C_TEXT      0xE5E7EB
#define C_MUTED     0x8B95A5
#define C_ACCENT    0x10B981
#define C_ACCENT_DK 0x0B7A56
#define C_WARN      0xF59E0B
#define C_BAD       0xEF4444
#define C_BTN_TOP   0x3A475C
#define C_BTN_BOT   0x242E3F
#define C_BTN_PRESS 0x10B981

typedef struct {
    int x, y, w, h;
    int action;
    int kind; /* 0 = toggle tile (label+value), 1 = action tab */
    const char *label;
} ui_btn_t;

enum { KIND_TILE = 0, KIND_TAB = 1 };

/* Toggle tiles (2x2) */
#define TILE_W 148
#define TILE_H 40
static const ui_btn_t g_btns[] = {
    {8, 68, TILE_W, TILE_H, UI_ACT_MODE, KIND_TILE, "MODE"},
    {164, 68, TILE_W, TILE_H, UI_ACT_SOUND, KIND_TILE, "SOUND"},
    {8, 114, TILE_W, TILE_H, UI_ACT_TOUCHPAD, KIND_TILE, "TOUCH"},
    {164, 114, TILE_W, TILE_H, UI_ACT_ABXY, KIND_TILE, "ABXY"},
    /* Bottom action tabs */
    {8, 202, 96, 30, UI_ACT_RECONNECT, KIND_TAB, "RECONNECT"},
    {112, 202, 96, 30, UI_ACT_UPDATE, KIND_TAB, "UPDATE"},
    {216, 202, 96, 30, UI_ACT_EXIT, KIND_TAB, "EXIT"},
};
#define NBTN ((int)(sizeof(g_btns) / sizeof(g_btns[0])))

/* Update banner (y 160..194) */
#define BANNER_X 8
#define BANNER_Y 160
#define BANNER_W 304
#define BANNER_H 34
static const ui_btn_t g_install = {150, 164, 80, 26, UI_ACT_INSTALL_UPDATE, KIND_TAB, "INSTALL"};
static const ui_btn_t g_dismiss = {236, 164, 72, 26, UI_ACT_DISMISS_UPDATE, KIND_TAB, "LATER"};

static int g_press_action = UI_ACT_NONE;
static int g_press_frames = 0;

/* Small boot/diagnostic log, shown on the top screen. */
#define LOG_LINES 5
#define LOG_LEN 50
static char g_log[LOG_LINES][LOG_LEN];
static int g_log_n = 0;

void ui_log(const char *fmt, ...) {
    char line[LOG_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (g_log_n == LOG_LINES) {
        memmove(g_log[0], g_log[1], sizeof(g_log[0]) * (LOG_LINES - 1));
        g_log_n--;
    }
    memcpy(g_log[g_log_n++], line, LOG_LEN);
}

void ui_init(void) {
    g_press_action = UI_ACT_NONE;
    g_press_frames = 0;
}

static const char *mode_name(ui_video_mode_t m) {
    switch (m) {
    case UI_MODE_FILL: return "Fill";
    case UI_MODE_WIDE: return "Wide";
    default: return "Fit";
    }
}

static void draw_button(const g2d_surf_t *s, const ui_btn_t *b, const char *value, bool on) {
    bool pressed = (g_press_frames > 0 && g_press_action == b->action);
    uint32_t top = pressed ? C_BTN_PRESS : C_BTN_TOP;
    uint32_t bot = pressed ? C_ACCENT_DK : C_BTN_BOT;
    g2d_rrect(s, b->x, b->y + 2, b->w, b->h, 7, 0x070A0F); /* drop shadow */
    g2d_rrect_grad(s, b->x, b->y, b->w, b->h, 7, top, bot);
    g2d_rect(s, b->x + 7, b->y, b->w - 14, 1, pressed ? 0x6EE7B7 : 0x5B6B85); /* top highlight */

    if (b->kind == KIND_TILE) {
        g2d_text_center(s, b->x + b->w / 2, b->y + 6, b->label, 1, pressed ? 0xD1FAE5 : C_MUTED);
        g2d_text_bold(s, b->x + b->w / 2 - g2d_text_width(value, 2) / 2, b->y + 19, value, 2,
                      pressed ? 0xFFFFFF : (on ? C_ACCENT : C_TEXT));
    } else {
        int tx = b->x + b->w / 2 - g2d_text_width(b->label, 1) / 2;
        g2d_text_bold(s, tx, b->y + b->h / 2 - 4, b->label, 1, C_TEXT);
    }
}

static void draw_pill(const g2d_surf_t *s, int x, int y, const char *txt, uint32_t col) {
    int w = g2d_text_width(txt, 1) + 24;
    g2d_rrect(s, x, y, w, 16, 7, col);
    g2d_rect(s, x + 7, y + 5, 6, 6, 0xFFFFFF); /* status dot */
    g2d_text_bold(s, x + 17, y + 4, txt, 1, 0xFFFFFF);
}

static void draw_bottom(app_state_t *st) {
    g2d_surf_t s;
    g2d_begin(&s, GFX_BOTTOM);
    g2d_rrect_grad(&s, 0, 0, 320, 240, 0, C_BG_TOP, C_BG_BOT);

    /* Header */
    g2d_rect(&s, 0, 0, 320, 28, C_PANEL);
    g2d_rect(&s, 0, 28, 320, 2, C_ACCENT);
    g2d_text_bold(&s, 8, 6, "NUC STREAM", 2, C_TEXT);
    {
        const char *t = st->connected ? "LIVE" : "DOWN";
        int w = g2d_text_width(t, 1) + 24;
        draw_pill(&s, 312 - w, 6, t, st->connected ? C_ACCENT_DK : 0x7F1D1D);
    }

    /* Info lines (each fits 304 px = 38 chars) */
    char line[48], buf[96];
    snprintf(buf, sizeof(buf), "%s:%u", st->host, (unsigned)st->port);
    g2d_fit_text(line, sizeof(line), buf, 304, 1);
    g2d_text(&s, 8, 36, line, 1, C_TEXT);

    g2d_fit_text(line, sizeof(line), st->status, 304, 1);
    g2d_text(&s, 8, 47, line, 1, C_ACCENT);

    snprintf(buf, sizeof(buf), "FPS %.1f  BR %u kbps  AUD %s", st->fps,
             (unsigned)(st->bitrate_bps / 1000), st->audio_active ? "On" : "Off");
    g2d_fit_text(line, sizeof(line), buf, 304, 1);
    g2d_text(&s, 8, 58, line, 1, C_MUTED);

    /* Buttons */
    for (int i = 0; i < NBTN; i++) {
        const ui_btn_t *b = &g_btns[i];
        const char *val = "";
        bool on = false;
        switch (b->action) {
        case UI_ACT_MODE: val = mode_name(st->mode); on = true; break;
        case UI_ACT_SOUND: val = st->sound_on ? "On" : "Off"; on = st->sound_on; break;
        case UI_ACT_TOUCHPAD: val = st->touchpad ? "On" : "Off"; on = st->touchpad; break;
        case UI_ACT_ABXY: val = st->abxy_xbox ? "Xbox" : "Nint"; on = st->abxy_xbox; break;
        default: break;
        }
        draw_button(&s, b, val, on);
    }

    /* Update banner / progress */
    if (st->offer_update) {
        g2d_rrect(&s, BANNER_X, BANNER_Y, BANNER_W, BANNER_H, 6, 0x0F3D2E);
        g2d_rrect_outline(&s, BANNER_X, BANNER_Y, BANNER_W, BANNER_H, 6, C_ACCENT);
        g2d_text_bold(&s, 16, 166, "UPDATE", 1, C_ACCENT);
        g2d_fit_text(line, sizeof(line), st->update_tag, 80, 1);
        g2d_text(&s, 16, 178, line, 1, C_TEXT);
        draw_button(&s, &g_install, "", false);
        draw_button(&s, &g_dismiss, "", false);
    } else if (st->update_progress >= 0) {
        g2d_rrect(&s, BANNER_X, BANNER_Y, BANNER_W, BANNER_H, 6, C_PANEL);
        g2d_text(&s, 16, 166, st->update_progress >= 100 ? "Installed - restart the app" : "Downloading update", 1, C_TEXT);
        int pct = st->update_progress > 100 ? 100 : st->update_progress;
        g2d_rrect(&s, 16, 180, 288, 8, 3, 0x0B0E14);
        if (pct > 0)
            g2d_rrect(&s, 16, 180, 288 * pct / 100 < 6 ? 6 : 288 * pct / 100, 8, 3, C_ACCENT);
    }

    if (g_press_frames > 0)
        g_press_frames--;
}

static void draw_top_status(app_state_t *st, bool video_waiting) {
    g2d_surf_t s;
    g2d_begin(&s, GFX_TOP);
    g2d_rect(&s, 0, 0, s.w, 240, C_BG_TOP);
    const int ox = (s.w - 400) / 2; /* centre the 400 px layout in wide mode */
    const int cx = ox + 200;

    /* Header strip */
    g2d_rect(&s, ox, 0, 400, 28, C_PANEL);
    g2d_rect(&s, ox, 28, 400, 2, C_ACCENT);
    g2d_text_bold(&s, ox + 10, 6, "NUC STREAM", 2, C_TEXT);
    char ver[16];
    snprintf(ver, sizeof(ver), "v%s", APP_VERSION);
    g2d_text(&s, ox + 390 - g2d_text_width(ver, 1), 10, ver, 1, C_MUTED);

    /* Monitor glyph */
    g2d_rrect(&s, cx - 34, 48, 68, 46, 5, 0x2A3547);
    g2d_rrect(&s, cx - 30, 52, 60, 34, 3, 0x0B0E14);
    g2d_rect(&s, cx - 8, 94, 16, 6, 0x2A3547);
    g2d_rect(&s, cx - 16, 100, 32, 3, 0x2A3547);
    g2d_rect(&s, cx - 6, 64, 12, 12, st->connected ? C_ACCENT : C_MUTED);

    /* Headline */
    const char *head = st->connected ? (video_waiting ? "WAITING FOR VIDEO" : "CONNECTED") : "NO STREAM";
    g2d_text_center(&s, cx, 116, head, 2, st->connected ? C_ACCENT : C_TEXT);

    char line[64], buf[128];
    snprintf(buf, sizeof(buf), "Bridge %s:%u", st->host, (unsigned)st->port);
    g2d_fit_text(line, sizeof(line), buf, 380, 1);
    g2d_text_center(&s, cx, 142, line, 1, C_MUTED);

    g2d_fit_text(line, sizeof(line), st->status, 380, 1);
    g2d_text_center(&s, cx, 156, line, 1, C_TEXT);

    if (!st->connected)
        g2d_text_center(&s, cx, 172, "Start the NUC bridge, then tap RECONNECT", 1, C_MUTED);

    if (st->update_available) {
        snprintf(buf, sizeof(buf), "Update %s available - tap UPDATE", st->update_tag);
        g2d_fit_text(line, sizeof(line), buf, 380, 1);
        g2d_text_center(&s, cx, 188, line, 1, C_ACCENT);
    }

    /* Diagnostics log (only shows init problems / notes) */
    for (int i = 0; i < g_log_n && i < 2; i++) {
        g2d_fit_text(line, sizeof(line), g_log[g_log_n - 1 - i], 380, 1);
        g2d_text_center(&s, cx, 202 + i * 10, line, 1, C_WARN);
    }

    g2d_rect(&s, ox, 224, 400, 16, C_PANEL);
    g2d_text(&s, ox + 10, 228, "START = exit", 1, C_MUTED);
}

static bool g_top_video_fmt = false;

void ui_draw(app_state_t *st) {
    video_update_screen();
    bool vid = video_active();
    if (vid != g_top_video_fmt) {
        gfxSetScreenFormat(GFX_TOP, vid ? GSP_RGB565_OES : GSP_BGR8_OES);
        g_top_video_fmt = vid;
    }
    if (!vid)
        draw_top_status(st, st->connected);
    draw_bottom(st);
}

int ui_handle_touch(app_state_t *st, touchPosition touch, bool pressed) {
    if (!pressed)
        return UI_ACT_NONE;

    int x = touch.px;
    int y = touch.py;
    int act = UI_ACT_NONE;

    if (st->offer_update) {
        const ui_btn_t *u[2] = {&g_install, &g_dismiss};
        for (int i = 0; i < 2; i++)
            if (x >= u[i]->x && x < u[i]->x + u[i]->w && y >= u[i]->y && y < u[i]->y + u[i]->h)
                act = u[i]->action;
    }
    for (int i = 0; act == UI_ACT_NONE && i < NBTN; i++) {
        const ui_btn_t *b = &g_btns[i];
        if (x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h)
            act = b->action;
    }
    if (act != UI_ACT_NONE) {
        g_press_action = act;
        g_press_frames = 8;
    }
    return act;
}
