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
 *  - Now Playing: soft violet-tinted background, battery pill top-right
 *    (no clock), a large centred tile, the title, one status line and two
 *    card buttons (Mode, Touchpad / Connect) along the bottom.
 *  - Idle dim: like companion.py (IDLE_DIM_S 4.0, DIM_MS 600, DIM_ALPHA 230)
 *    the screen fades to ~10% after 4 s without a touch while video plays.
 *    The first tap only wakes it (it never presses a button).
 *  - Tapping the battery pill opens the Menu page (companion "Paused" sheet).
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
static const rect_t R_TILE   = {100, 30, 120, 120};
static const rect_t R_MODE   = {24, 194, 128, 37};
static const rect_t R_PAD    = {168, 194, 128, 37};
static const rect_t R_BACK   = {10, PILL_Y, 68, PILL_H};

/* menu page */
static const rect_t R_M_RESUME = {12, 38, 84, 42};
static const rect_t R_M_RECON  = {101, 38, 101, 42};
static const rect_t R_M_DISC   = {207, 38, 101, 42};
#define M_ROW_Y0 90
#define M_ROW_H  24
static const rect_t R_M_SOUND  = {12, M_ROW_Y0, 296, M_ROW_H};
static const rect_t R_M_ABXY   = {12, M_ROW_Y0 + M_ROW_H, 296, M_ROW_H};
static const rect_t R_M_TRIG   = {12, M_ROW_Y0 + 2 * M_ROW_H, 296, M_ROW_H};
#define M_BOT_Y 176
#define M_BOT_H 40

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
    case UI_MODE_FILL: return "Zoom";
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
static void format_bitrate(char *out, size_t cap, uint32_t bps) {
    if (bps >= 1000000u) {
        unsigned t = (bps + 50000u) / 100000u;
        snprintf(out, cap, "%u.%u Mbps", t / 10, t % 10);
    } else {
        snprintf(out, cap, "%u kbps", (unsigned)(bps / 1000u));
    }
}

static void draw_tile(const g2d_surf_t *s, rect_t b, const g2d_icon_t *ic) {
    /* companion _cover / gfx.tile: shadowed rounded tile, gradient, big white glyph */
    g2d_shadow(s, b.x, b.y, b.x + b.w, b.y + b.h, 14, 110, 4, 3);
    g2d_rrect_aa(s, b.x, b.y, b.x + b.w, b.y + b.h, 14, 0, 0xB7ADFA, 0x6152DE, 255);
    /* soft lighter quarters like the rgds tile pattern */
    int q = b.w / 4;
    g2d_rrect_aa(s, b.x + 6, b.y + 6, b.x + 6 + q, b.y + 6 + q, 6, 0, 0xFFFFFF, 0xFFFFFF, 26);
    g2d_rrect_aa(s, b.x + b.w - 6 - q, b.y + 6, b.x + b.w - 6, b.y + 6 + q, 6, 0, 0xFFFFFF, 0xFFFFFF, 26);
    g2d_rrect_aa(s, b.x + 6, b.y + b.h - 6 - q, b.x + 6 + q, b.y + b.h - 6, 6, 0, 0xFFFFFF, 0xFFFFFF, 18);
    g2d_rrect_aa(s, b.x + b.w - 6 - q, b.y + b.h - 6 - q, b.x + b.w - 6, b.y + b.h - 6, 6, 0, 0xFFFFFF,
                 0xFFFFFF, 18);
    g2d_rrect_aa(s, b.x, b.y, b.x + b.w, b.y + b.h, 14, 1.5f, 0xFFFFFF, 0xFFFFFF, 60);
    g2d_icon_c(s, ic, b.x + b.w / 2 + 1, b.y + b.h / 2 + 2, 0x000000, 50);
    g2d_icon_c(s, ic, b.x + b.w / 2, b.y + b.h / 2, 0xFFFFFF, 255);
}

/* One status line: coloured dot + text, centred. */
static void status_line(const g2d_surf_t *s, int cx, int y, uint32_t dot, const char *txt, uint32_t col,
                        int maxw) {
    char buf[96];
    g2d_text_fit(buf, sizeof(buf), &g2d_font_body, txt, maxw - 10);
    int w = g2d_text_w(&g2d_font_body, buf) + 10;
    int x = cx - w / 2;
    g2d_circle_aa(s, x + 3, g2d_text_vc(&g2d_font_body, 0) * 0 + y + 7, 3, dot, 255);
    g2d_text(s, &g2d_font_body, x + 10, y, buf, col);
}

static void now_line(const app_state_t *st, char *out, size_t cap, uint32_t *dot, uint32_t *col) {
    stream_state_t k = stream_state(st);
    *dot = state_color(k);
    *col = C_SUB;
    if (st->update_progress >= 0) {
        *dot = C_ACCENT;
        *col = C_ACCENT_LT;
        if (st->update_progress >= 100)
            snprintf(out, cap, "Update installed \xC2\xB7 restart the app");
        else
            snprintf(out, cap, "Downloading update \xC2\xB7 %d%%", st->update_progress);
        return;
    }
    if (st->offer_update && k != ST_LIVE) {
        *dot = C_ACCENT;
        *col = C_ACCENT_LT;
        snprintf(out, cap, "Update %s ready \xC2\xB7 tap the battery", st->update_tag);
        return;
    }
    switch (k) {
    case ST_LIVE: {
        char b[24];
        format_bitrate(b, sizeof(b), st->bitrate_bps);
        snprintf(out, cap, "Live \xC2\xB7 %.0f fps \xC2\xB7 %s", st->fps, b);
        break;
    }
    case ST_WAIT: snprintf(out, cap, "Waiting for video\xE2\x80\xA6"); break;
    case ST_CONNECTING: snprintf(out, cap, "Connecting to %s\xE2\x80\xA6", st->host); break;
    default: snprintf(out, cap, "Not connected \xC2\xB7 %s", st->status); break;
    }
}

static void draw_now_playing(const g2d_surf_t *s, const app_state_t *st) {
    draw_battery_pill(s, true);
    draw_tile(s, R_TILE, &g2d_icon_tablet_lg);
    g2d_text_c(s, &g2d_font_title, 160, 158, "Lenovo Y700", C_INK);
    char line[96];
    uint32_t dot, col;
    now_line(st, line, sizeof(line), &dot, &col);
    status_line(s, 160, 176, dot, line, col, 290);

    char lab[24];
    snprintf(lab, sizeof(lab), "Mode \xC2\xB7 %s", mode_name(st->mode));
    button(s, R_MODE, 11, &g2d_icon_sliders, C_ACCENT, lab, NULL, false, UI_ACT_MODE);
    stream_state_t k = stream_state(st);
    if (k == ST_DOWN)
        button(s, R_PAD, 11, &g2d_icon_refresh, C_ACCENT, "Connect", NULL, true, UI_ACT_RECONNECT);
    else if (k == ST_CONNECTING)
        button(s, R_PAD, 11, &g2d_icon_refresh, C_MUTED, "Connecting\xE2\x80\xA6", NULL, false, UI_ACT_NONE);
    else
        button(s, R_PAD, 11, &g2d_icon_touchpad, C_ACCENT, "Touchpad", NULL, false, UI_ACT_TOUCHPAD);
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
    char hdr[80], fit[80];
    stream_state_t k = stream_state(st);
    snprintf(hdr, sizeof(hdr), "Lenovo Y700 \xC2\xB7 %s",
             k == ST_LIVE ? "Live" : k == ST_WAIT ? "Waiting" : k == ST_CONNECTING ? "Connecting" : "Offline");
    g2d_text_fit(fit, sizeof(fit), &g2d_font_body, hdr, 150);
    g2d_text_r(s, &g2d_font_body, 308, 15, fit, C_SUB);

    button(s, R_M_RESUME, 11, &g2d_icon_pad_lg, C_ACCENT, "Resume", NULL, true, UI_ACT_MENU_CLOSE);
    button(s, R_M_RECON, 11, &g2d_icon_refresh, C_ACCENT, st->connected ? "Reconnect" : "Connect",
           "new session", false, UI_ACT_RECONNECT);
    button(s, R_M_DISC, 11, &g2d_icon_signout, C_SUB, "Disconnect", "stop stream", false, UI_ACT_DISCONNECT);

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

/* ---- touchpad page ---- */
static void draw_touchpad(const g2d_surf_t *s) {
    rect_t surf = {10, 38, 300, 192};
    g2d_rrect_aa(s, surf.x, surf.y, surf.x + surf.w, surf.y + surf.h, 14, 0, C_EDGE, C_EDGE, 255);
    g2d_rrect_aa(s, surf.x + 1, surf.y + 1, surf.x + surf.w - 1, surf.y + surf.h - 1, 13, 0, 0x181A25, 0x12141C,
                 255);
    g2d_icon_c(s, &g2d_icon_touchpad_lg, 160, 112, C_FAINT, 200);
    g2d_text_c(s, &g2d_font_title, 160, 140, "Touchpad", C_MUTED);
    g2d_text_c(s, &g2d_font_body, 160, 160, "Drag to move \xC2\xB7 tap to click", C_FAINT);
    bool p = pressed(UI_ACT_TOUCHPAD_EXIT);
    if (p) card_fill(s, R_BACK, 8, C_ACCENT_LT, C_ACCENT_DP);
    else card(s, R_BACK, 8);
    g2d_icon_c(s, &g2d_icon_back, R_BACK.x + 13, R_BACK.y + R_BACK.h / 2, p ? 0xFFFFFF : C_ACCENT, 255);
    g2d_text(s, &g2d_font_label, R_BACK.x + 23, g2d_text_vc(&g2d_font_label, R_BACK.y + R_BACK.h / 2), "Back",
             p ? 0xFFFFFF : C_INK);
    draw_battery_pill(s, false);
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
    return !g_menu && !st->touchpad && stream_state(st) == ST_LIVE && now - g_last_touch_ms >= IDLE_DIM_MS;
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
    sig.page = st->touchpad ? 2 : g_menu ? 1 : 0;
    sig.state = (int)stream_state(st);
    sig.mode = (int)st->mode;
    sig.fps = (int)(st->fps + 0.5f);
    sig.kbps = (int)(st->bitrate_bps / 100000u);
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
    if (sig.dim >= DIM_ALPHA && sig.page == 0) {
        sig.fps = sig.kbps = 0; /* fully dimmed: don't re-render for telemetry */
    }

    g2d_surf_t s;
    g2d_begin(&s, GFX_BOTTOM);
    bool fits = s.w == 320 && (size_t)s.w * s.h * 3 == sizeof(g_bot_frame);
    if (fits && g_bot_valid && memcmp(&sig, &g_bot_sig, sizeof(sig)) == 0) {
        memcpy(s.fb, g_bot_frame, sizeof(g_bot_frame));
    } else {
        paint_bg(&s, false);
        if (st->touchpad)
            draw_touchpad(&s);
        else if (g_menu)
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
        snprintf(buf, sizeof(buf), "Update %s available \xC2\xB7 tap the battery on the bottom screen", st->update_tag);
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

int ui_handle_touch(app_state_t *st, touchPosition touch, bool is_pressed) {
    if (!is_pressed)
        return UI_ACT_NONE;
    u64 now = osGetTime();
    bool was_dim = g_dim > 0.5f || dim_wanted(st, now);
    g_last_touch_ms = now;
    if (was_dim && !st->touchpad && !g_menu)
        return UI_ACT_NONE; /* the wake tap only brightens the screen */

    int x = touch.px, y = touch.py;
    int act = UI_ACT_NONE;

    if (st->touchpad) {
        rect_t back = {0, 0, R_BACK.x + R_BACK.w + 10, R_BACK.y + R_BACK.h + 10};
        if (in_rect(back, x, y))
            act = UI_ACT_TOUCHPAD_EXIT;
    } else if (g_menu) {
        if (in_rect(R_M_RESUME, x, y)) act = UI_ACT_MENU_CLOSE;
        else if (in_rect(R_M_RECON, x, y)) act = UI_ACT_RECONNECT;
        else if (in_rect(R_M_DISC, x, y)) act = UI_ACT_DISCONNECT;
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
        power_state_t p = power_get();
        rect_t br = battery_rect(&p);
        rect_t bhit = {br.x - 10, 0, 320 - (br.x - 10), br.y + br.h + 10};
        stream_state_t k = stream_state(st);
        if (in_rect(bhit, x, y)) act = UI_ACT_MENU;
        else if (in_rect(R_MODE, x, y)) act = UI_ACT_MODE;
        else if (in_rect(R_PAD, x, y))
            act = k == ST_DOWN ? UI_ACT_RECONNECT : k == ST_CONNECTING ? UI_ACT_NONE : UI_ACT_TOUCHPAD;
    }
    if (act != UI_ACT_NONE) {
        g_press_action = act;
        g_press_frames = 8;
    }
    return act;
}
