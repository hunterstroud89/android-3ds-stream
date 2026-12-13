#include "app.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "gfx2d.h"
#include "power.h"

/*
 * Cocoon-style UI, modelled on the rgds shell's in-game companion
 * (rgds-menu/companion.py, theme "violet-night"), at half its 640x480 scale:
 *
 *  - Now Playing (v0.1.9): soft violet-tinted background, battery pill
 *    top-right (no clock) and one big plain dark touch pad - no logo, no
 *    tablet name, no fps counter, no buttons. Touching/dragging inside the pad
 *    drives the tablet's touchscreen directly. Video mode lives in the Menu.
 *  - LIVE indicator: a small translucent pill in the top-left of the TOP
 *    screen, composited over the video (ui_live_badge_rgb565).
 *  - Idle dim: like companion.py (IDLE_DIM_S 4.0, DIM_MS 600, DIM_ALPHA 230)
 *    the screen fades to ~10% after 4 s without a touch while video plays.
 *    The first tap only wakes it (it never presses a button).
 *  - Tapping the top-left "Menu" pill (hamburger) opens the Menu page
 *    (companion "Paused" sheet); the battery pill is a plain readout.
 *  - Touch only: physical buttons always go to the tablet.
 *
 * Text is Inter 500/600/700 and icons are Phosphor, pre-rasterized into
 * source/ui_assets.c. A frame is only re-rendered when what it shows changes;
 * otherwise the last frame is copied (keeps the CPU free for video).
 */

#define C_BG_A      0x1E2030
#define C_BG_B      0x14161F
#define C_CARD0     0x2A2D3C
#define C_CARD1     0x232633
#define C_EDGE      0x35384A
#define C_INK       0xE8E9EF
#define C_SUB       0x9AA0B0
#define C_MUTED     0x7D8294
#define C_FAINT     0x5A5E70
#define C_TRACK     0x3A3E4E
#define C_ACCENT    0x8B7CF6
#define C_ACCENT_LT 0xA99DF8
#define C_ACCENT_DP 0x5A4ED8
#define C_GREEN     0x3CCF7E
#define C_LOW       0xF0603F
#define C_QUIT      0xE0603F
#define C_AMBER     0xF5B841
#define C_WARN_A    0xF08A6A
#define C_WARN_B    0xC94B32

#define IDLE_DIM_MS   4000
#define DIM_DOWN_MS   600
#define DIM_UP_MS     180
#define DIM_ALPHA     230 /* ~90% black */

typedef struct { int x, y, w, h; } rect_t;

static inline bool in_rect(rect_t r, int x, int y) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

/* ---- layout (bottom screen, 320x240) ---- */
#define PILL_Y 8
#define PILL_H 20
static const rect_t R_TOUCH  = {10, 36, 300, 194}; /* the plain touch pad (below the top bar) */
#define MENU_PILL_W 62
static const rect_t R_MENU   = {10, PILL_Y, MENU_PILL_W, PILL_H}; /* top-left "Menu" pill */

/* menu page */
static const rect_t R_M_RESUME = {12, 38, 84, 42};
static const rect_t R_M_RECON  = {101, 38, 101, 42};
static const rect_t R_M_DISC   = {207, 38, 101, 42};
#define M_ROW_Y0 86
#define M_ROW_H  21
static const rect_t R_M_MODE   = {12, M_ROW_Y0, 296, M_ROW_H};
static const rect_t R_M_SOUND  = {12, M_ROW_Y0 + M_ROW_H, 296, M_ROW_H};
static const rect_t R_M_ABXY   = {12, M_ROW_Y0 + 2 * M_ROW_H, 296, M_ROW_H};
static const rect_t R_M_TRIG   = {12, M_ROW_Y0 + 3 * M_ROW_H, 296, M_ROW_H};
/* Video mode segments (Fit / Fill / Wide), right side of the mode row */
#define SEG_W 42
#define SEG_H 16
#define SEG_X0 (308 - 2 - 3 * SEG_W)
#define M_BOT_Y 178
#define M_BOT_H 38

static bool g_menu = false;
static int g_press_action = UI_ACT_NONE;
static int g_press_frames = 0;

/* idle dim */
static u64 g_last_touch_ms = 0;
static u64 g_last_frame_ms = 0;
static float g_dim = 0; /* 0..DIM_ALPHA */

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
    g_menu = false;
    g_press_action = UI_ACT_NONE;
    g_press_frames = 0;
    g_last_touch_ms = osGetTime();
    g_last_frame_ms = g_last_touch_ms;
    g_dim = 0;
}

bool ui_menu_is_open(void) { return g_menu; }
void ui_menu_set(bool open) {
    g_menu = open;
    g_last_touch_ms = osGetTime();
}

static const char *mode_name(ui_video_mode_t m) {
    switch (m) {
    case UI_MODE_FILL: return "Fill";
    case UI_MODE_WIDE: return "Wide";
    default: return "Fit";
    }
}

/* ---- stream state ---- */
typedef enum { ST_LIVE, ST_WAIT, ST_CONNECTING, ST_DOWN } stream_state_t;

static stream_state_t stream_state(const app_state_t *st) {
    if (st->connecting) return ST_CONNECTING;
    if (!st->connected) return ST_DOWN;
    return video_active() ? ST_LIVE : ST_WAIT;
}

static uint32_t state_color(stream_state_t k) {
    switch (k) {
    case ST_LIVE: return C_GREEN;
    case ST_DOWN: return C_LOW;
    default: return C_AMBER;
    }
}

/* ---- backgrounds (cached) ---- */
static u8 g_bg_bot[320 * 240 * 3];
static bool g_bg_bot_ready = false;
static u8 g_bg_top[400 * 240 * 3];
static bool g_bg_top_ready = false;

static void make_bg(u8 *buf, int w, int glow_cx, int glow_cy) {
    g2d_surf_t t = {buf, w, 240};
    g2d_vgrad(&t, 0, 0, w, 240, C_BG_A, C_BG_B);
    /* accent wash at the top (theme._accent_wash, dark: top alpha 40) */
    for (int y = 0; y < 120; y++)
        g2d_rect_a(&t, 0, y, w, 1, C_ACCENT, 40 * (120 - y) / 120 / 2);
    /* stands in for companion.py's blurred, tinted cover art */
    g2d_glow(&t, glow_cx, glow_cy, 150, C_ACCENT_DP, 46);
    g2d_glow(&t, glow_cx + 70, glow_cy + 120, 120, 0x2E6F9E, 22);
}

static void paint_bg(const g2d_surf_t *s, bool top) {
    if (!top) {
        if (!g_bg_bot_ready) {
            make_bg(g_bg_bot, 320, 160, 90);
            g_bg_bot_ready = true;
        }
        memcpy(s->fb, g_bg_bot, sizeof(g_bg_bot));
    } else if (s->w == 400) {
        if (!g_bg_top_ready) {
            make_bg(g_bg_top, 400, 200, 80);
            g_bg_top_ready = true;
        }
        memcpy(s->fb, g_bg_top, sizeof(g_bg_top));
    } else {
        g2d_vgrad(s, 0, 0, s->w, s->h, C_BG_A, C_BG_B);
    }
}

/* ---- primitives ---- */
/* gfx.card: soft shadow, card gradient, 1px edge */
static void card(const g2d_surf_t *s, rect_t r, int rad) {
    g2d_shadow(s, r.x, r.y, r.x + r.w, r.y + r.h, rad, 70, 3, 2);
    g2d_rrect_aa(s, r.x, r.y, r.x + r.w, r.y + r.h, rad, 0, C_EDGE, C_EDGE, 255);
    g2d_rrect_aa(s, r.x + 1, r.y + 1, r.x + r.w - 1, r.y + r.h - 1, rad - 1, 0, C_CARD0, C_CARD1, 255);
}

/* filled accent card (companion "filled" button) */
static void card_fill(const g2d_surf_t *s, rect_t r, int rad, uint32_t top, uint32_t bot) {
    g2d_shadow(s, r.x, r.y, r.x + r.w, r.y + r.h, rad, 70, 3, 2);
    g2d_rrect_aa(s, r.x, r.y, r.x + r.w, r.y + r.h, rad, 0, top, bot, 255);
}

static bool pressed(int act) {
    return g_press_frames > 0 && g_press_action == act;
}

/* card button: icon at left, label (+ optional sub line) */
static void button(const g2d_surf_t *s, rect_t r, int rad, const g2d_icon_t *ic, uint32_t icol,
                   const char *label, const char *sub, bool filled, int act) {
    bool p = pressed(act);
    uint32_t ink = C_INK, subc = C_SUB;
    if (filled || p) {
        card_fill(s, r, rad, C_ACCENT_LT, C_ACCENT_DP);
        ink = 0xFFFFFF;
        subc = 0xE6E2FF;
        icol = 0xFFFFFF;
    } else {
        card(s, r, rad);
    }
    int cy = r.y + r.h / 2;
    int tx = r.x + 10;
    if (ic) {
        g2d_icon_c(s, ic, r.x + 16, cy, icol, 255);
        tx = r.x + 28;
    }
    int maxw = r.x + r.w - 5 - tx;
    char buf[48];
    if (sub && sub[0]) {
        g2d_text_fit(buf, sizeof(buf), &g2d_font_label, label, maxw);
        g2d_text(s, &g2d_font_label, tx, cy - 14, buf, ink);
        g2d_text_fit(buf, sizeof(buf), &g2d_font_small, sub, maxw);
        g2d_text(s, &g2d_font_small, tx, cy + 1, buf, subc);
    } else {
        g2d_text_fit(buf, sizeof(buf), &g2d_font_label, label, maxw);
        g2d_text(s, &g2d_font_label, tx, g2d_text_vc(&g2d_font_label, cy), buf, ink);
    }
}

/* ---- battery pill (companion paint_status, right card only) ---- */
static void bat_text(const power_state_t *p, char *out, size_t cap) {
    if (p->valid) snprintf(out, cap, "%d%%", p->percent);
    else snprintf(out, cap, "--");
}

#define BAT_BODY_W 17
#define BAT_BODY_H 11

static rect_t battery_rect(const power_state_t *p) {
    char t[16];
    bat_text(p, t, sizeof(t));
    int w = 7 + BAT_BODY_W + 3 + 4 + g2d_text_w(&g2d_font_label, t) + 7;
    rect_t r = {310 - w, PILL_Y, w, PILL_H};
    return r;
}

static void draw_battery_pill(const g2d_surf_t *s, bool interactive) {
    power_state_t p = power_get();
    rect_t r = battery_rect(&p);
    if (interactive && pressed(UI_ACT_MENU))
        card_fill(s, r, 8, C_ACCENT_LT, C_ACCENT_DP);
    else
        card(s, r, 8);
    bool low = p.valid && p.percent <= 15 && !p.charging;
    uint32_t fill = !p.valid ? C_MUTED : low ? C_LOW : p.charging ? C_GREEN : C_ACCENT;
    float bx = r.x + 7, cy = r.y + r.h / 2.0f;
    float by = cy - BAT_BODY_H / 2.0f;
    /* body outline + nub (gfx.battery_glyph) */
    g2d_rrect_aa(s, bx, by, bx + BAT_BODY_W, by + BAT_BODY_H, 3, 1.3f, C_SUB, C_SUB, 255);
    g2d_rrect_aa(s, bx + BAT_BODY_W + 0.8f, by + BAT_BODY_H * 0.3f, bx + BAT_BODY_W + 2.6f,
                 by + BAT_BODY_H * 0.7f, 0.8f, 0, C_SUB, C_SUB, 255);
    if (p.valid) {
        float inner = BAT_BODY_W - 2 * 2.4f;
        float fw = inner * p.percent / 100.0f;
        if (fw < 2.2f) fw = 2.2f;
        g2d_rrect_aa(s, bx + 2.4f, by + 2.4f, bx + 2.4f + fw, by + BAT_BODY_H - 2.4f, 1.2f, 0, fill, fill, 255);
    }
    if (p.valid && p.charging) {
        int cx = (int)(bx + BAT_BODY_W / 2.0f + 0.5f), icy = (int)(cy + 0.5f);
        g2d_icon_c(s, &g2d_icon_bolt, cx + 1, icy + 1, 0x000000, 70);
        g2d_icon_c(s, &g2d_icon_bolt, cx, icy, 0xFFFFFF, 255);
    }
    char t[16];
    bat_text(&p, t, sizeof(t));
    uint32_t ink = (interactive && pressed(UI_ACT_MENU)) ? 0xFFFFFF : low ? C_LOW : C_INK;
    g2d_text(s, &g2d_font_label, (int)bx + BAT_BODY_W + 3 + 4, g2d_text_vc(&g2d_font_label, r.y + r.h / 2), t, ink);
}

/* ---- Now Playing ---- */
/* One status line: coloured dot + text, centred. */
static void status_line(const g2d_surf_t *s, int cx, int y, uint32_t dot, const char *txt, uint32_t col,
                        int maxw) {
    char buf[96];
    g2d_text_fit(buf, sizeof(buf), &g2d_font_body, txt, maxw - 10);
    int w = g2d_text_w(&g2d_font_body, buf) + 10;
    int x = cx - w / 2;
    g2d_circle_aa(s, x + 3, y + 7, 3, dot, 255);
    g2d_text(s, &g2d_font_body, x + 10, y, buf, col);
}

/* Top-left "Menu" pill: hamburger (three lines) + "Menu", same height and
 * violet-night card styling as the battery pill. Opens the Menu page. */
static void draw_menu_pill(const g2d_surf_t *s) {
    rect_t r = R_MENU;
    bool p = pressed(UI_ACT_MENU);
    if (p) card_fill(s, r, 8, C_ACCENT_LT, C_ACCENT_DP);
    else card(s, r, 8);
    uint32_t ic = p ? 0xFFFFFF : C_ACCENT_LT;
    float lx = r.x + 9, cy = r.y + r.h / 2.0f;
    for (int i = -1; i <= 1; i++) {
        float y = cy + i * 4.0f;
        g2d_rrect_aa(s, lx, y - 0.8f, lx + 11, y + 0.8f, 0.8f, 0, ic, ic, 255);
    }
    g2d_text(s, &g2d_font_label, r.x + 26, g2d_text_vc(&g2d_font_label, r.y + r.h / 2), "Menu",
             p ? 0xFFFFFF : C_INK);
}

/* The plain touch pad: a quiet dark rounded surface with a hairline edge.
 * While live it only carries a tiny faint "Touchpad" label; otherwise it
 * shows the connection state (tap the pad to connect). */
static void draw_now_playing(const g2d_surf_t *s, const app_state_t *st) {
    draw_menu_pill(s);
    draw_battery_pill(s, false); /* plain battery readout */
    rect_t r = R_TOUCH;
    stream_state_t k = stream_state(st);
    bool tap = pressed(UI_ACT_RECONNECT);
    g2d_rrect_aa(s, r.x, r.y, r.x + r.w, r.y + r.h, 14, 0, C_EDGE, 0x2C2F3E, 230);
    g2d_rrect_aa(s, r.x + 1, r.y + 1, r.x + r.w - 1, r.y + r.h - 1, 13, 0, tap ? 0x1F2130 : 0x171923,
                 tap ? 0x181A26 : 0x11131B, 255);
    int cx = r.x + r.w / 2;
    if (k == ST_LIVE && st->update_progress < 0) {
        g2d_text_c(s, &g2d_font_small, cx, r.y + r.h - 17, "Touchpad", C_FAINT);
        return;
    }
    char buf[96];
    uint32_t dot = state_color(k), col = C_SUB;
    const char *hint = NULL;
    if (st->update_progress >= 0) {
        dot = C_ACCENT;
        col = C_ACCENT_LT;
        if (st->update_progress >= 100)
            snprintf(buf, sizeof(buf), "Update installed \xC2\xB7 restart the app");
        else
            snprintf(buf, sizeof(buf), "Downloading update \xC2\xB7 %d%%", st->update_progress);
    } else {
        switch (k) {
        case ST_WAIT: snprintf(buf, sizeof(buf), "Waiting for video\xE2\x80\xA6"); break;
        case ST_CONNECTING: snprintf(buf, sizeof(buf), "Connecting\xE2\x80\xA6"); break;
        default:
            snprintf(buf, sizeof(buf), "Not connected");
            hint = "Tap to connect";
            break;
        }
    }
    status_line(s, cx, r.y + r.h / 2 - 12, dot, buf, col, r.w - 24);
    if (hint)
        g2d_text_c(s, &g2d_font_small, cx, r.y + r.h / 2 + 5, hint, C_MUTED);
    if (st->offer_update && st->update_progress < 0) {
        snprintf(buf, sizeof(buf), "Update %s ready \xC2\xB7 tap Menu", st->update_tag);
        char fit[96];
        g2d_text_fit(fit, sizeof(fit), &g2d_font_small, buf, r.w - 24);
        g2d_text_c(s, &g2d_font_small, cx, r.y + r.h - 18, fit, C_ACCENT_LT);
    }
}

/* ---- Menu page (companion "Paused" sheet) ---- */
static void toggle_row(const g2d_surf_t *s, rect_t r, const g2d_icon_t *ic, const char *label,
                       const char *value, bool on, int act) {
    if (pressed(act))
        g2d_rrect_aa(s, r.x, r.y + 1, r.x + r.w, r.y + r.h - 1, 8, 0, C_TRACK, C_TRACK, 160);
    int cy = r.y + r.h / 2;
    g2d_icon_c(s, ic, r.x + 9, cy, C_SUB, 255);
    g2d_text(s, &g2d_font_label, r.x + 22, g2d_text_vc(&g2d_font_label, cy), label, C_INK);
    /* switch */
    int sw = 28, sh = 15, sx = r.x + r.w - sw - 2, sy = cy - sh / 2;
    if (on)
        g2d_rrect_aa(s, sx, sy, sx + sw, sy + sh, sh / 2.0f, 0, C_ACCENT_LT, C_ACCENT, 255);
    else
        g2d_rrect_aa(s, sx, sy, sx + sw, sy + sh, sh / 2.0f, 0, C_TRACK, C_TRACK, 255);
    float kx = on ? sx + sw - sh / 2.0f : sx + sh / 2.0f;
    g2d_circle_aa(s, kx, sy + sh / 2.0f, sh / 2.0f - 2, on ? 0xFFFFFF : 0xB8BCCA, 255);
    g2d_text_r(s, &g2d_font_body, sx - 8, g2d_text_vc(&g2d_font_body, cy), value, on ? C_ACCENT_LT : C_SUB);
}

static rect_t seg_rect(int i) {
    rect_t r = {SEG_X0 + i * SEG_W, R_M_MODE.y + (R_M_MODE.h - SEG_H) / 2, SEG_W, SEG_H};
    return r;
}

/* "Video mode" row: label left, a small Fit | Fill | Wide segmented control right. */
static void mode_row(const g2d_surf_t *s, const app_state_t *st) {
    rect_t r = R_M_MODE;
    int cy = r.y + r.h / 2;
    g2d_icon_c(s, &g2d_icon_sliders_sm, r.x + 9, cy, C_SUB, 255);
    g2d_text(s, &g2d_font_label, r.x + 22, g2d_text_vc(&g2d_font_label, cy), "Video mode", C_INK);
    static const ui_video_mode_t order[3] = {UI_MODE_FIT, UI_MODE_FILL, UI_MODE_WIDE};
    static const int acts[3] = {UI_ACT_MODE_FIT, UI_ACT_MODE_FILL, UI_ACT_MODE_WIDE};
    rect_t all = {SEG_X0, seg_rect(0).y, 3 * SEG_W, SEG_H};
    g2d_rrect_aa(s, all.x, all.y, all.x + all.w, all.y + all.h, SEG_H / 2.0f, 0, C_TRACK, C_TRACK, 255);
    for (int i = 0; i < 3; i++) {
        rect_t g = seg_rect(i);
        bool on = st->mode == order[i];
        if (on || pressed(acts[i]))
            g2d_rrect_aa(s, g.x + 1, g.y + 1, g.x + g.w - 1, g.y + g.h - 1, (SEG_H - 2) / 2.0f, 0, C_ACCENT_LT,
                         C_ACCENT, 255);
        g2d_text_c(s, &g2d_font_small, g.x + g.w / 2, g2d_text_vc(&g2d_font_small, g.y + g.h / 2),
                   mode_name(order[i]), on ? 0xFFFFFF : C_SUB);
    }
}

typedef struct {
    int n;
    rect_t r[3];
    int act[3];
} menu_bottom_t;

static void menu_bottom(const app_state_t *st, menu_bottom_t *m) {
    memset(m, 0, sizeof(*m));
    if (st->offer_update) {
        m->n = 3;
        m->act[0] = UI_ACT_INSTALL_UPDATE;
        m->act[1] = UI_ACT_DISMISS_UPDATE;
        m->act[2] = UI_ACT_EXIT;
        m->r[0] = (rect_t){12, M_BOT_Y, 112, M_BOT_H};
        m->r[1] = (rect_t){130, M_BOT_Y, 72, M_BOT_H};
        m->r[2] = (rect_t){208, M_BOT_Y, 100, M_BOT_H};
    } else {
        m->n = 2;
        m->act[0] = UI_ACT_UPDATE;
        m->act[1] = UI_ACT_EXIT;
        m->r[0] = (rect_t){12, M_BOT_Y, 145, M_BOT_H};
        m->r[1] = (rect_t){163, M_BOT_Y, 145, M_BOT_H};
    }
}

static void draw_menu(const g2d_surf_t *s, const app_state_t *st) {
    /* header: "Menu" left, stream status right */
    g2d_text(s, &g2d_font_head, 12, 9, "Menu", C_INK);
    stream_state_t k = stream_state(st);
    const char *hdr = k == ST_LIVE ? "Live" : k == ST_WAIT ? "Waiting" : k == ST_CONNECTING ? "Connecting" : "Offline";
    int hw = g2d_text_w(&g2d_font_body, hdr);
    g2d_circle_aa(s, 308 - hw - 7, 15 + 7, 3, state_color(k), 255);
    g2d_text_r(s, &g2d_font_body, 308, 15, hdr, C_SUB);

    button(s, R_M_RESUME, 11, &g2d_icon_pad_lg, C_ACCENT, "Resume", NULL, true, UI_ACT_MENU_CLOSE);
    button(s, R_M_RECON, 11, &g2d_icon_refresh, C_ACCENT, st->connected ? "Reconnect" : "Connect",
           "new session", false, UI_ACT_RECONNECT);
    button(s, R_M_DISC, 11, &g2d_icon_signout, C_SUB, "Disconnect", "stop stream", false, UI_ACT_DISCONNECT);

    mode_row(s, st);
    toggle_row(s, R_M_SOUND, &g2d_icon_sound, "Sound", st->sound_on ? "On" : "Off", st->sound_on, UI_ACT_SOUND);
    toggle_row(s, R_M_ABXY, &g2d_icon_joystick, "ABXY layout", st->abxy_xbox ? "Xbox" : "Nintendo", st->abxy_xbox,
               UI_ACT_ABXY);
    toggle_row(s, R_M_TRIG, &g2d_icon_sliders_sm, "L/R as triggers",
               st->swap_triggers ? "L/R \xE2\x86\x92 L2/R2" : "L/R \xE2\x86\x92 L1/R1", st->swap_triggers,
               UI_ACT_TRIGGERS);

    g2d_rect(s, 12, M_BOT_Y - 8, 296, 1, C_EDGE);

    menu_bottom_t m;
    menu_bottom(st, &m);
    char sub[48];
    for (int i = 0; i < m.n; i++) {
        switch (m.act[i]) {
        case UI_ACT_UPDATE:
            if (st->checking_update)
                button(s, m.r[i], 11, &g2d_icon_download, C_AMBER, "Checking\xE2\x80\xA6", "GitHub releases", false,
                       UI_ACT_NONE);
            else {
                snprintf(sub, sizeof(sub), "you have v%s", APP_VERSION);
                button(s, m.r[i], 11, &g2d_icon_download, C_ACCENT, "Check updates", sub, false, UI_ACT_UPDATE);
            }
            break;
        case UI_ACT_INSTALL_UPDATE: {
            char lab[40];
            snprintf(lab, sizeof(lab), "Install %s", st->update_tag);
            button(s, m.r[i], 11, &g2d_icon_download, C_ACCENT, lab, "from GitHub", true, UI_ACT_INSTALL_UPDATE);
            break;
        }
        case UI_ACT_DISMISS_UPDATE:
            button(s, m.r[i], 11, NULL, 0, "Later", NULL, false, UI_ACT_DISMISS_UPDATE);
            break;
        case UI_ACT_EXIT:
            button(s, m.r[i], 11, &g2d_icon_power, C_QUIT, "Quit app", "back to HOME", false, UI_ACT_EXIT);
            break;
        }
    }
    /* footer: status / version */
    char st_line[80];
    g2d_text_fit(st_line, sizeof(st_line), &g2d_font_small, st->status, 220);
    g2d_text(s, &g2d_font_small, 12, 225, st_line, C_MUTED);
    char ver[16];
    snprintf(ver, sizeof(ver), "v%s", APP_VERSION);
    g2d_text_r(s, &g2d_font_small, 308, 225, ver, C_FAINT);
}

/* ---- frame cache: re-render only when the content changes ---- */
typedef struct {
    int page, state, mode, fps, kbps, pct, chg, valid, press, dim;
    int sound, abxy, trig, offer, checking, progress, connected;
    char status[64], tag[32];
} bot_sig_t;

static u8 g_bot_frame[320 * 240 * 3];
static bot_sig_t g_bot_sig;
static int g_bot_valid = 0;

static bool dim_wanted(const app_state_t *st, u64 now) {
    return !g_menu && stream_state(st) == ST_LIVE && now - g_last_touch_ms >= IDLE_DIM_MS;
}

static void step_dim(const app_state_t *st, u64 now) {
    u64 dt = now - g_last_frame_ms;
    if (dt > 100)
        dt = 100;
    g_last_frame_ms = now;
    if (dim_wanted(st, now)) {
        g_dim += (float)DIM_ALPHA * (float)dt / DIM_DOWN_MS;
        if (g_dim > DIM_ALPHA) g_dim = DIM_ALPHA;
    } else {
        g_dim -= (float)DIM_ALPHA * (float)dt / DIM_UP_MS;
        if (g_dim < 0) g_dim = 0;
    }
}

static void draw_bottom(const app_state_t *st) {
    u64 now = osGetTime();
    step_dim(st, now);
    power_state_t p = power_get();
    bot_sig_t sig;
    memset(&sig, 0, sizeof(sig));
    sig.page = g_menu ? 1 : 0;
    sig.state = (int)stream_state(st);
    sig.mode = (int)st->mode;
    sig.pct = p.percent;
    sig.chg = p.charging;
    sig.valid = p.valid;
    sig.press = g_press_frames > 0 ? g_press_action : 0;
    sig.dim = (int)(g_dim + 0.5f);
    sig.sound = st->sound_on;
    sig.abxy = st->abxy_xbox;
    sig.trig = st->swap_triggers;
    sig.offer = st->offer_update;
    sig.checking = st->checking_update;
    sig.progress = st->update_progress;
    sig.connected = st->connected;
    strncpy(sig.status, st->status, sizeof(sig.status) - 1);
    strncpy(sig.tag, st->update_tag, sizeof(sig.tag) - 1);
    if (sig.page == 0) {
        sig.status[0] = 0; /* the main page doesn't show the status text */
        sig.checking = 0;
    }

    g2d_surf_t s;
    g2d_begin(&s, GFX_BOTTOM);
    bool fits = s.w == 320 && (size_t)s.w * s.h * 3 == sizeof(g_bot_frame);
    if (fits && g_bot_valid && memcmp(&sig, &g_bot_sig, sizeof(sig)) == 0) {
        memcpy(s.fb, g_bot_frame, sizeof(g_bot_frame));
    } else {
        paint_bg(&s, false);
        if (g_menu)
            draw_menu(&s, st);
        else
            draw_now_playing(&s, st);
        if (sig.dim > 0)
            g2d_dim(&s, 256 - (sig.dim * 256 + 127) / 255);
        if (fits) {
            memcpy(g_bot_frame, s.fb, sizeof(g_bot_frame));
            g_bot_sig = sig;
            g_bot_valid = 1;
        }
    }
    if (g_press_frames > 0)
        g_press_frames--;
}

/* ---- top screen when no video ---- */
typedef struct {
    int state, offer, logn, w;
    char status[64], tag[32], log0[LOG_LEN], log1[LOG_LEN];
} top_sig_t;
static top_sig_t g_top_sig;
static int g_top_valid = 0;
static u8 g_top_frame[400 * 240 * 3];

static void draw_top_idle(const app_state_t *st) {
    g2d_surf_t s;
    g2d_begin(&s, GFX_TOP);
    stream_state_t k = stream_state(st);
    top_sig_t sig;
    memset(&sig, 0, sizeof(sig));
    sig.state = (int)k;
    sig.offer = st->update_available;
    sig.logn = g_log_n;
    sig.w = s.w;
    strncpy(sig.status, st->status, sizeof(sig.status) - 1);
    strncpy(sig.tag, st->update_tag, sizeof(sig.tag) - 1);
    if (g_log_n > 0) memcpy(sig.log0, g_log[g_log_n - 1], LOG_LEN);
    if (g_log_n > 1) memcpy(sig.log1, g_log[g_log_n - 2], LOG_LEN);
    bool fits = (size_t)s.w * s.h * 3 == sizeof(g_top_frame);
    if (fits && g_top_valid && memcmp(&sig, &g_top_sig, sizeof(sig)) == 0) {
        memcpy(s.fb, g_top_frame, sizeof(g_top_frame));
        return;
    }
    paint_bg(&s, true);
    const int cx = s.w / 2;
    rect_t tile = {cx - 42, 30, 84, 84};
    g2d_shadow(&s, tile.x, tile.y, tile.x + tile.w, tile.y + tile.h, 12, 110, 4, 3);
    g2d_rrect_aa(&s, tile.x, tile.y, tile.x + tile.w, tile.y + tile.h, 12, 0, 0xB7ADFA, 0x6152DE, 255);
    g2d_rrect_aa(&s, tile.x, tile.y, tile.x + tile.w, tile.y + tile.h, 12, 1.5f, 0xFFFFFF, 0xFFFFFF, 60);
    g2d_icon_c(&s, &g2d_icon_tablet_lg, cx, tile.y + tile.h / 2, 0xFFFFFF, 255);

    g2d_text_c(&s, &g2d_font_big, cx, 128, "Lenovo Y700", C_INK);

    char buf[96];
    switch (k) {
    case ST_CONNECTING: snprintf(buf, sizeof(buf), "Connecting to %s\xE2\x80\xA6", st->host); break;
    case ST_WAIT: snprintf(buf, sizeof(buf), "Waiting for video\xE2\x80\xA6"); break;
    case ST_LIVE: snprintf(buf, sizeof(buf), "Starting video\xE2\x80\xA6"); break;
    default: snprintf(buf, sizeof(buf), "Not connected"); break;
    }
    status_line(&s, cx, 158, state_color(k), buf, C_INK, 360);
    char line[96];
    g2d_text_fit(line, sizeof(line), &g2d_font_body, st->status, 360);
    g2d_text_c(&s, &g2d_font_body, cx, 176, line, C_SUB);
    if (st->update_available) {
        snprintf(buf, sizeof(buf), "Update %s available \xC2\xB7 tap Menu on the bottom screen", st->update_tag);
        g2d_text_fit(line, sizeof(line), &g2d_font_body, buf, 360);
        g2d_text_c(&s, &g2d_font_body, cx, 192, line, C_ACCENT_LT);
    }
    for (int i = 0; i < g_log_n && i < 2; i++) {
        g2d_text_fit(line, sizeof(line), &g2d_font_small, g_log[g_log_n - 1 - i], 360);
        g2d_text_c(&s, &g2d_font_small, cx, 206 + i * 11, line, C_AMBER);
    }
    char ver[16];
    snprintf(ver, sizeof(ver), "v%s", APP_VERSION);
    g2d_text_r(&s, &g2d_font_small, s.w - 10, 226, ver, C_FAINT);
    if (fits) {
        memcpy(g_top_frame, s.fb, sizeof(g_top_frame));
        g_top_sig = sig;
        g_top_valid = 1;
    }
}

static bool g_top_video_fmt = false;

void ui_draw(app_state_t *st) {
    video_update_screen(); /* top screen is wide only while wide video is showing */
    bool vid = video_active();
    if (vid != g_top_video_fmt) {
        gfxSetScreenFormat(GFX_TOP, vid ? GSP_RGB565_OES : GSP_BGR8_OES);
        g_top_video_fmt = vid;
        g_top_valid = 0;
    }
    if (!vid)
        draw_top_idle(st);
    draw_bottom(st);
}

void ui_touch_activity(void) { g_last_touch_ms = osGetTime(); }

void ui_pad_map(touchPosition in, uint16_t *x, uint16_t *y) {
    int px = (int)in.px - R_TOUCH.x, py = (int)in.py - R_TOUCH.y;
    if (px < 0) px = 0;
    if (py < 0) py = 0;
    if (px > R_TOUCH.w - 1) px = R_TOUCH.w - 1;
    if (py > R_TOUCH.h - 1) py = R_TOUCH.h - 1;
    *x = (uint16_t)(px * 319 / (R_TOUCH.w - 1));
    *y = (uint16_t)(py * 239 / (R_TOUCH.h - 1));
}

int ui_handle_touch(app_state_t *st, touchPosition touch, bool is_pressed) {
    if (!is_pressed)
        return UI_ACT_NONE;
    u64 now = osGetTime();
    bool was_dim = g_dim > 0.5f || dim_wanted(st, now);
    g_last_touch_ms = now;
    if (was_dim && !g_menu)
        return UI_ACT_NONE; /* the wake tap only brightens the screen - nothing reaches the tablet */

    int x = touch.px, y = touch.py;
    int act = UI_ACT_NONE;

    if (g_menu) {
        if (in_rect(R_M_RESUME, x, y)) act = UI_ACT_MENU_CLOSE;
        else if (in_rect(R_M_RECON, x, y)) act = UI_ACT_RECONNECT;
        else if (in_rect(R_M_DISC, x, y)) act = UI_ACT_DISCONNECT;
        else if (in_rect(R_M_MODE, x, y)) {
            if (x >= SEG_X0 - 6) {
                int i = (x - SEG_X0) / SEG_W;
                if (i < 0) i = 0;
                if (i > 2) i = 2;
                act = i == 0 ? UI_ACT_MODE_FIT : i == 1 ? UI_ACT_MODE_FILL : UI_ACT_MODE_WIDE;
            } else {
                /* tapping the label cycles Fit -> Fill -> Wide */
                act = st->mode == UI_MODE_FIT ? UI_ACT_MODE_FILL
                      : st->mode == UI_MODE_FILL ? UI_ACT_MODE_WIDE : UI_ACT_MODE_FIT;
            }
        }
        else if (in_rect(R_M_SOUND, x, y)) act = UI_ACT_SOUND;
        else if (in_rect(R_M_ABXY, x, y)) act = UI_ACT_ABXY;
        else if (in_rect(R_M_TRIG, x, y)) act = UI_ACT_TRIGGERS;
        else {
            menu_bottom_t m;
            menu_bottom(st, &m);
            for (int i = 0; i < m.n; i++)
                if (in_rect(m.r[i], x, y))
                    act = m.act[i];
            if (act == UI_ACT_UPDATE && st->checking_update)
                act = UI_ACT_NONE;
        }
        if (act == UI_ACT_MENU_CLOSE || act == UI_ACT_RECONNECT || act == UI_ACT_DISCONNECT ||
            act == UI_ACT_INSTALL_UPDATE)
            g_menu = false;
    } else {
        /* Menu pill hit area: generous, but strictly above the touch pad */
        rect_t mhit = {0, 0, R_MENU.x + R_MENU.w + 12, R_TOUCH.y};
        stream_state_t k = stream_state(st);
        if (in_rect(mhit, x, y)) act = UI_ACT_MENU;
        else if (in_rect(R_TOUCH, x, y))
            act = k == ST_DOWN ? UI_ACT_RECONNECT : k == ST_CONNECTING ? UI_ACT_NONE : UI_ACT_PAD;
    }
    if (act != UI_ACT_NONE && act != UI_ACT_PAD) {
        g_press_action = act;
        g_press_frames = 8;
    }
    return act;
}

/* ---- LIVE pill over the top-screen video ----
 * Rendered once with gfx2d onto black and onto white; the difference gives
 * per-pixel coverage, the black render is the premultiplied colour. Each
 * video frame then gets it alpha-blended into the RGB565 framebuffer. */
#define BADGE_MAX_W 64
#define BADGE_H 16
#define BADGE_X 8
#define BADGE_Y 8
static u8 g_badge_a[BADGE_MAX_W * BADGE_H];    /* coverage 0..255 */
static u8 g_badge_c[BADGE_MAX_W * BADGE_H][3]; /* premultiplied r,g,b 0..255 */
static int g_badge_w = 0;

static void badge_render(u8 *buf, int w, uint32_t bg) {
    g2d_surf_t t = {buf, w, BADGE_H};
    g2d_rect(&t, 0, 0, w, BADGE_H, bg);
    g2d_rrect_aa(&t, 0, 0, w, BADGE_H, BADGE_H / 2.0f, 0, 0x0E1016, 0x0E1016, 165);
    g2d_rrect_aa(&t, 0, 0, w, BADGE_H, BADGE_H / 2.0f, 1.0f, 0xFFFFFF, 0xFFFFFF, 28);
    g2d_circle_aa(&t, 9.5f, BADGE_H / 2.0f, 3.0f, 0x5EEAB0, 255); /* mint dot */
    g2d_text(&t, &g2d_font_small, 17, g2d_text_vc(&g2d_font_small, BADGE_H / 2), "LIVE", 0xF2F3F7);
}

static void badge_build(void) {
    static u8 k[BADGE_MAX_W * BADGE_H * 3], wbuf[BADGE_MAX_W * BADGE_H * 3];
    int w = 17 + g2d_text_w(&g2d_font_small, "LIVE") + 8;
    if (w > BADGE_MAX_W) w = BADGE_MAX_W;
    badge_render(k, w, 0x000000);
    badge_render(wbuf, w, 0xFFFFFF);
    /* g2d surfaces are column-major, y flipped: idx = (x*h + (h-1-y))*3, bytes b,g,r */
    for (int x = 0; x < w; x++)
        for (int y = 0; y < BADGE_H; y++) {
            int i = (x * BADGE_H + (BADGE_H - 1 - y)) * 3;
            int d = ((wbuf[i] - k[i]) + (wbuf[i + 1] - k[i + 1]) + (wbuf[i + 2] - k[i + 2])) / 3;
            int a = 255 - d;
            if (a < 0) a = 0;
            if (a > 255) a = 255;
            g_badge_a[y * BADGE_MAX_W + x] = (u8)a;
            g_badge_c[y * BADGE_MAX_W + x][0] = k[i + 2];
            g_badge_c[y * BADGE_MAX_W + x][1] = k[i + 1];
            g_badge_c[y * BADGE_MAX_W + x][2] = k[i];
        }
    g_badge_w = w;
}

void ui_live_badge_rgb565(u16 *fb, int fbw, int fbh) {
    if (!fb || fbw != 240)
        return;
    if (!g_badge_w)
        badge_build();
    int sx = fbh >= 800 ? 2 : 1; /* wide mode: pixels are half as wide - double each column */
    for (int bx = 0; bx < g_badge_w; bx++)
        for (int k = 0; k < sx; k++) {
            int x = BADGE_X * sx + bx * sx + k;
            if (x >= fbh) continue;
            u16 *col = fb + (size_t)x * fbw;
            for (int by = 0; by < BADGE_H; by++) {
                int a = g_badge_a[by * BADGE_MAX_W + bx];
                if (!a) continue;
                u16 *p = col + (fbw - 1 - (BADGE_Y + by));
                u16 v = *p;
                int r = ((v >> 11) & 31) * 255 / 31, g = ((v >> 5) & 63) * 255 / 63, b = (v & 31) * 255 / 31;
                int ia = 255 - a;
                const u8 *c = g_badge_c[by * BADGE_MAX_W + bx];
                r = c[0] + r * ia / 255;
                g = c[1] + g * ia / 255;
                b = c[2] + b * ia / 255;
                if (r > 255) r = 255;
                if (g > 255) g = 255;
                if (b > 255) b = 255;
                *p = (u16)(((r * 31 / 255) << 11) | ((g * 63 / 255) << 5) | (b * 31 / 255));
            }
        }
}
