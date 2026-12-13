#include "app.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "gfx2d.h"
#include "power.h"

/*
 * Minimal dark "Cocoon" UI. Software-rendered, no libctru console, no GPU:
 * every frame is fully repainted into the back buffer (so nothing flickers),
 * starting from a cached gradient background (one memcpy).
 *
 * Bottom screen (320x240) = "Now Playing": clock pill, tappable battery pill,
 * a hero card for the tablet stream, and two pill buttons. The battery pill
 * (or START) opens a floating quick-actions card. Touchpad mode swaps the
 * whole bottom screen for a dark touch surface with a small Back pill.
 *
 * Top screen (400x240): live video when video_active(), otherwise a quiet
 * splash/status screen. All hitboxes are the exact rectangles that are drawn.
 */

#define C_BG_A      0x0E1016
#define C_BG_B      0x141822
#define C_CARD      0x1B1F2B
#define C_CARD_HI   0x252B3B
#define C_BORDER    0x282E3F
#define C_TEXT      0xF2F4F8
#define C_MUTED     0x8B93A7
#define C_MINT      0x3AD4A1
#define C_MINT_DK   0x00BFB4
#define C_AMBER     0xF5B841
#define C_CORAL     0xF06464

typedef struct { int x, y, w, h; } rect_t;

static inline bool in_rect(rect_t r, int x, int y) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

/* ---- layout (bottom screen) ---- */
#define TOP_Y        10
#define TOP_H        24
static const rect_t R_CLOCK = {10, TOP_Y, 92, TOP_H};
static const rect_t R_HERO  = {16, 48, 288, 124};
static const rect_t R_MODE  = {16, 188, 140, 36};
static const rect_t R_PAD   = {164, 188, 140, 36};
static const rect_t R_BACK  = {10, TOP_Y, 70, TOP_H};

static bool g_menu = false;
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
    g_menu = false;
    g_press_action = UI_ACT_NONE;
    g_press_frames = 0;
}

bool ui_menu_is_open(void) { return g_menu; }
void ui_menu_set(bool open) { g_menu = open; }

static const char *mode_name(ui_video_mode_t m) {
    switch (m) {
    case UI_MODE_FILL: return "Zoom";
    case UI_MODE_WIDE: return "Wide";
    default: return "Fit";
    }
}

/* ---- cached backgrounds ---- */
static u8 g_bg_bot[320 * 240 * 3];
static bool g_bg_ready = false;

static void paint_bottom_bg(const g2d_surf_t *s) {
    size_t n = (size_t)s->w * s->h * 3;
    if (!g_bg_ready) {
        g2d_surf_t tmp = *s;
        tmp.fb = g_bg_bot;
        g2d_vgrad(&tmp, 0, 0, 320, 240, C_BG_A, C_BG_B);
        g_bg_ready = true;
    }
    if (s->w == 320 && n == sizeof(g_bg_bot))
        memcpy(s->fb, g_bg_bot, n);
    else
        g2d_vgrad(s, 0, 0, s->w, s->h, C_BG_A, C_BG_B);
}

/* ---- primitives ---- */
static void card(const g2d_surf_t *s, rect_t r, int rad, uint32_t fill, uint32_t border) {
    g2d_rrect(s, r.x, r.y, r.w, r.h, rad, border);
    g2d_rrect(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, rad > 1 ? rad - 1 : 0, fill);
}

static void pill(const g2d_surf_t *s, rect_t r, bool pressed) {
    card(s, r, r.h / 2, pressed ? C_CARD_HI : C_CARD, pressed ? C_MINT : C_BORDER);
}

static bool pressed(int act) {
    return g_press_frames > 0 && g_press_action == act;
}

/* Two-colour centred label: "Mode: " + "Wide". */
static void label2(const g2d_surf_t *s, int cx, int y, const char *a, uint32_t ca, const char *b,
                   uint32_t cb) {
    int wa = g2d_text_width(a, 1), wb = g2d_text_width(b, 1);
    int x = cx - (wa + wb) / 2;
    g2d_text_bold(s, x, y, a, 1, ca);
    g2d_text_bold(s, x + wa, y, b, 1, cb);
}

/* 7x11 lightning bolt */
static void draw_bolt(const g2d_surf_t *s, int x, int y, uint32_t rgb) {
    static const char *bolt[11] = {
        "....##.", "...###.", "..###..", ".###...", "#######",
        ".#####.", "...###.", "..###..", "..##...", ".##....", ".#.....",
    };
    for (int r = 0; r < 11; r++)
        for (int c = 0; c < 7; c++)
            if (bolt[r][c] == '#')
                g2d_rect(s, x + c, y + r, 1, 1, rgb);
}

/* ---- clock / battery pills ---- */
static void clock_str(char *out, size_t cap) {
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    int hr = tm ? tm->tm_hour : 0, mn = tm ? tm->tm_min : 0;
    const char *ap = hr >= 12 ? "PM" : "AM";
    hr %= 12;
    if (hr == 0)
        hr = 12;
    snprintf(out, cap, "%d:%02d %s", hr, mn, ap);
}

static void draw_clock_pill(const g2d_surf_t *s) {
    char t[16];
    clock_str(t, sizeof(t));
    pill(s, R_CLOCK, false);
    g2d_text_bold(s, R_CLOCK.x + R_CLOCK.w / 2 - g2d_text_width(t, 1) / 2, R_CLOCK.y + 8, t, 1, C_TEXT);
}

static uint32_t bat_color(const power_state_t *p) {
    if (!p->valid) return C_MUTED;
    if (p->charging) return C_MINT;
    if (p->level <= 1) return C_CORAL;
    if (p->level == 2) return C_AMBER;
    return C_TEXT;
}

static void bat_text(const power_state_t *p, char *out, size_t cap) {
    if (p->valid) snprintf(out, cap, "%d%%", p->percent);
    else snprintf(out, cap, "--");
}

static rect_t battery_rect(const power_state_t *p) {
    char t[16];
    bat_text(p, t, sizeof(t));
    int w = 10 + 24 + 6 + (p->valid && p->charging ? 7 + 5 : 0) + g2d_text_width(t, 1) + 12;
    rect_t r = {320 - 10 - w, TOP_Y, w, TOP_H};
    return r;
}

static void draw_battery_pill(const g2d_surf_t *s, bool interactive) {
    power_state_t p = power_get();
    rect_t r = battery_rect(&p);
    pill(s, r, interactive && pressed(UI_ACT_MENU));
    uint32_t col = bat_color(&p);
    int ix = r.x + 10, iy = r.y + 6; /* 22x12 body + 2px nub */
    g2d_rrect_outline(s, ix, iy, 22, 12, 3, p.valid ? 0x5A637A : 0x3B4254);
    g2d_rect(s, ix + 22, iy + 3, 2, 6, p.valid ? 0x5A637A : 0x3B4254);
    if (p.valid) {
        int fw = 18 * p.percent / 100;
        if (fw < 2) fw = 2;
        g2d_rrect(s, ix + 2, iy + 2, fw, 8, 1, col);
    }
    int tx = ix + 24 + 6;
    if (p.valid && p.charging) {
        draw_bolt(s, tx, r.y + 6, C_MINT);
        tx += 7 + 5;
    }
    char t[16];
    bat_text(&p, t, sizeof(t));
    g2d_text(s, tx, r.y + 8, t, 1, col); /* regular weight: bold smears the slashed 0 */
}

/* ---- status helpers ---- */
typedef enum { ST_LIVE, ST_WAIT, ST_CONNECTING, ST_DOWN } stream_state_t;

static stream_state_t stream_state(const app_state_t *st) {
    if (st->connecting) return ST_CONNECTING;
    if (!st->connected) return ST_DOWN;
    return video_active() ? ST_LIVE : ST_WAIT;
}

static uint32_t state_color(stream_state_t k) {
    switch (k) {
    case ST_LIVE: return C_MINT;
    case ST_DOWN: return C_CORAL;
    default: return C_AMBER;
    }
}

static const char *state_label(stream_state_t k) {
    switch (k) {
    case ST_LIVE: return "LIVE";
    case ST_WAIT: return "WAITING FOR VIDEO";
    case ST_CONNECTING: return "CONNECTING...";
    default: return "DISCONNECTED";
    }
}

static void draw_tablet_glyph(const g2d_surf_t *s, int cx, int cy, uint32_t accent) {
    g2d_rrect(s, cx - 24, cy - 17, 48, 34, 6, 0x3A4156);
    g2d_rrect(s, cx - 22, cy - 15, 44, 30, 5, C_BG_A);
    g2d_circle(s, cx, cy, 4, accent);
    g2d_rect(s, cx + 26, cy - 2, 1, 4, 0x3A4156); /* camera/edge detail */
}

static void format_bitrate(char *out, size_t cap, uint32_t bps) {
    if (bps >= 1000000u) {
        unsigned t = (bps + 50000u) / 100000u; /* tenths of Mbps */
        snprintf(out, cap, "%u.%u Mbps", t / 10, t % 10);
    } else {
        snprintf(out, cap, "%u kbps", (unsigned)(bps / 1000u));
    }
}

/* Segments joined by small dots, centred on cx or left-aligned at x. */
static void draw_segments(const g2d_surf_t *s, int x, int y, const char **seg, int n, uint32_t col) {
    for (int i = 0; i < n; i++) {
        g2d_text(s, x, y, seg[i], 1, col);
        x += g2d_text_width(seg[i], 1);
        if (i + 1 < n) {
            g2d_rect(s, x + 5, y + 3, 2, 2, col);
            x += 12;
        }
    }
}

static void draw_hero(const g2d_surf_t *s, const app_state_t *st) {
    card(s, R_HERO, 14, C_CARD, C_BORDER);
    stream_state_t k = stream_state(st);
    uint32_t sc = state_color(k);

    /* glyph tile */
    g2d_rrect(s, 32, 78, 64, 64, 12, C_BORDER);
    g2d_rrect(s, 33, 79, 62, 62, 11, C_BG_B);
    draw_tablet_glyph(s, 64, 110, sc);

    /* title */
    g2d_text_bold(s, 112, 72, "Lenovo Y700", 2, C_TEXT);

    /* status pill */
    const char *lab = state_label(k);
    int tw = g2d_text_width(lab, 1);
    rect_t pr = {112, 98, 12 + 7 + 6 + tw + 12, 20};
    card(s, pr, 10, C_BG_B, C_BORDER);
    g2d_circle(s, pr.x + 15, pr.y + 10, 3, sc);
    g2d_text_bold(s, pr.x + 25, pr.y + 6, lab, 1, sc);

    /* telemetry / host line */
    if (k == ST_LIVE) {
        char a[16], b[24];
        snprintf(a, sizeof(a), "%.0f fps", st->fps);
        format_bitrate(b, sizeof(b), st->bitrate_bps);
        const char *seg[3] = {a, b, mode_name(st->mode)};
        draw_segments(s, 112, 128, seg, 3, C_MUTED);
    } else {
        char hostl[96], fit[40];
        snprintf(hostl, sizeof(hostl), "%s:%u", st->host, (unsigned)st->port);
        g2d_fit_text(fit, sizeof(fit), hostl, 184, 1);
        g2d_text(s, 112, 128, fit, 1, C_MUTED);
    }

    /* footer */
    g2d_rect(s, 32, 146, 256, 1, C_BORDER);
    char line[48];
    if (st->update_progress >= 0) {
        if (st->update_progress >= 100)
            snprintf(line, sizeof(line), "Installed - restart the app");
        else
            snprintf(line, sizeof(line), "Downloading update %d%%", st->update_progress);
        g2d_text(s, 32, 156, line, 1, C_MINT);
    } else if (st->offer_update) {
        char buf[64];
        snprintf(buf, sizeof(buf), "Update %s ready - open the menu", st->update_tag);
        g2d_fit_text(line, sizeof(line), buf, 256, 1);
        g2d_text(s, 32, 156, line, 1, C_MINT);
    } else {
        g2d_fit_text(line, sizeof(line), st->status, 256, 1);
        g2d_text(s, 32, 156, line, 1, C_MUTED);
    }
}

static void draw_actions(const g2d_surf_t *s, const app_state_t *st) {
    pill(s, R_MODE, pressed(UI_ACT_MODE));
    label2(s, R_MODE.x + R_MODE.w / 2, R_MODE.y + 14, "Mode: ", C_MUTED, mode_name(st->mode), C_MINT);
    pill(s, R_PAD, pressed(UI_ACT_TOUCHPAD));
    g2d_text_bold(s, R_PAD.x + R_PAD.w / 2 - g2d_text_width("Touchpad", 1) / 2, R_PAD.y + 14,
                  "Touchpad", 1, C_TEXT);
}

/* ---- quick menu (floating card) ---- */
typedef struct {
    int act;
    char label[32];
    uint32_t col;
} menu_item_t;

typedef struct {
    rect_t card;
    int n;
    menu_item_t item[8];
    rect_t row[8];
    rect_t chip_sound, chip_abxy;
} menu_layout_t;

static void menu_layout(const app_state_t *st, menu_layout_t *m) {
    memset(m, 0, sizeof(*m));
    int n = 0;
    m->item[n].act = UI_ACT_RECONNECT;
    snprintf(m->item[n].label, 32, "%s", st->connected ? "Reconnect" : "Connect");
    m->item[n++].col = C_TEXT;
    m->item[n].act = UI_ACT_WAKE;
    snprintf(m->item[n].label, 32, "Wake Tablet");
    m->item[n++].col = C_TEXT;
    m->item[n].act = UI_ACT_DISCONNECT;
    snprintf(m->item[n].label, 32, "Disconnect");
    m->item[n++].col = C_TEXT;
    if (st->offer_update) {
        m->item[n].act = UI_ACT_INSTALL_UPDATE;
        snprintf(m->item[n].label, 32, "Install %.20s", st->update_tag);
        m->item[n++].col = C_MINT;
        m->item[n].act = UI_ACT_DISMISS_UPDATE;
        snprintf(m->item[n].label, 32, "Later");
        m->item[n++].col = C_MUTED;
    } else {
        m->item[n].act = UI_ACT_UPDATE;
        snprintf(m->item[n].label, 32, "%s", st->checking_update ? "Checking for updates..." : "Check for Updates");
        m->item[n++].col = st->checking_update ? C_AMBER : C_TEXT;
    }
    m->item[n].act = UI_ACT_EXIT;
    snprintf(m->item[n].label, 32, "Quit App");
    m->item[n++].col = C_CORAL;
    m->n = n;

    const int rowh = 24, gap = 4, padx = 14, pady = 10, w = 252;
    int h = pady + n * rowh + (n - 1) * gap + 8 + 24 + pady;
    m->card = (rect_t){(320 - w) / 2, (240 - h) / 2, w, h};
    int y = m->card.y + pady;
    for (int i = 0; i < n; i++, y += rowh + gap)
        m->row[i] = (rect_t){m->card.x + padx, y, w - 2 * padx, rowh};
    y = y - gap + 8;
    int cw = (w - 2 * padx - 8) / 2;
    m->chip_sound = (rect_t){m->card.x + padx, y, cw, 24};
    m->chip_abxy = (rect_t){m->card.x + padx + cw + 8, y, cw, 24};
}

static void draw_menu(const g2d_surf_t *s, const app_state_t *st) {
    g2d_dim(s, 90);
    menu_layout_t m;
    menu_layout(st, &m);
    card(s, m.card, 14, C_CARD, C_BORDER);
    for (int i = 0; i < m.n; i++) {
        rect_t r = m.row[i];
        bool p = pressed(m.item[i].act);
        card(s, r, r.h / 2, p ? C_CARD_HI : 0x222838, p ? C_MINT : 0x222838);
        g2d_text_bold(s, r.x + r.w / 2 - g2d_text_width(m.item[i].label, 1) / 2, r.y + 8,
                      m.item[i].label, 1, m.item[i].col);
    }
    char t[24];
    snprintf(t, sizeof(t), "Sound: %s", st->sound_on ? "On" : "Off");
    card(s, m.chip_sound, 12, C_BG_B, pressed(UI_ACT_SOUND) ? C_MINT : C_BORDER);
    g2d_text(s, m.chip_sound.x + m.chip_sound.w / 2 - g2d_text_width(t, 1) / 2, m.chip_sound.y + 8, t, 1,
             st->sound_on ? C_MINT : C_MUTED);
    snprintf(t, sizeof(t), "ABXY: %s", st->abxy_xbox ? "Xbox" : "Nint");
    card(s, m.chip_abxy, 12, C_BG_B, pressed(UI_ACT_ABXY) ? C_MINT : C_BORDER);
    g2d_text(s, m.chip_abxy.x + m.chip_abxy.w / 2 - g2d_text_width(t, 1) / 2, m.chip_abxy.y + 8, t, 1,
             st->abxy_xbox ? C_MINT : C_MUTED);
}

/* ---- touchpad mode ---- */
static void draw_touchpad(const g2d_surf_t *s, const app_state_t *st) {
    (void)st;
    rect_t surf = {10, 44, 300, 186};
    card(s, surf, 14, 0x10131B, C_BORDER);
    g2d_text_center(s, 160, 124, "TOUCHPAD", 2, 0x3B4254);
    g2d_text_center(s, 160, 150, "Drag to move  -  tap to click", 1, 0x4A526A);
    pill(s, R_BACK, pressed(UI_ACT_TOUCHPAD_EXIT));
    g2d_text_bold(s, R_BACK.x + R_BACK.w / 2 - g2d_text_width("< Back", 1) / 2, R_BACK.y + 8, "< Back", 1,
                  C_MUTED);
    draw_battery_pill(s, false);
}

static void draw_bottom(const app_state_t *st) {
    g2d_surf_t s;
    g2d_begin(&s, GFX_BOTTOM);
    paint_bottom_bg(&s);
    if (st->touchpad) {
        draw_touchpad(&s, st);
    } else {
        draw_clock_pill(&s);
        draw_battery_pill(&s, true);
        draw_hero(&s, st);
        draw_actions(&s, st);
    }
    if (g_menu)
        draw_menu(&s, st);
    if (g_press_frames > 0)
        g_press_frames--;
}

/* ---- top screen when no video ---- */
static void draw_top_idle(const app_state_t *st) {
    g2d_surf_t s;
    g2d_begin(&s, GFX_TOP);
    g2d_rect(&s, 0, 0, s.w, 240, C_BG_A);
    const int cx = s.w / 2;

    stream_state_t k = stream_state(st);
    uint32_t sc = state_color(k);

    draw_tablet_glyph(&s, cx, 70, sc);
    g2d_text_center(&s, cx, 108, "android-3ds-stream", 2, C_TEXT);
    g2d_text_center(&s, cx + 1, 108, "android-3ds-stream", 2, C_TEXT);

    char buf[96], line[64];
    switch (k) {
    case ST_CONNECTING: snprintf(buf, sizeof(buf), "Connecting to %s...", st->host); break;
    case ST_WAIT: snprintf(buf, sizeof(buf), "Waiting for video..."); break;
    case ST_LIVE: snprintf(buf, sizeof(buf), "Starting video..."); break;
    default: snprintf(buf, sizeof(buf), "Disconnected"); break;
    }
    g2d_fit_text(line, sizeof(line), buf, 360, 1);
    int tw = g2d_text_width(line, 1);
    int x0 = cx - (tw + 14) / 2;
    g2d_circle(&s, x0 + 3, 146, 3, sc);
    g2d_text_bold(&s, x0 + 14, 142, line, 1, C_TEXT);

    g2d_fit_text(line, sizeof(line), st->status, 360, 1);
    g2d_text_center(&s, cx, 162, line, 1, C_MUTED);

    if (st->update_available) {
        snprintf(buf, sizeof(buf), "Update %s available", st->update_tag);
        g2d_fit_text(line, sizeof(line), buf, 360, 1);
        g2d_text_center(&s, cx, 180, line, 1, C_MINT);
    }
    for (int i = 0; i < g_log_n && i < 2; i++) {
        g2d_fit_text(line, sizeof(line), g_log[g_log_n - 1 - i], 360, 1);
        g2d_text_center(&s, cx, 198 + i * 10, line, 1, C_AMBER);
    }

    g2d_text(&s, 10, 226, "START menu  SELECT mode  L+R+START quit", 1, 0x4A526A);
    char ver[16];
    snprintf(ver, sizeof(ver), "v%s", APP_VERSION);
    g2d_text(&s, 400 - 10 - g2d_text_width(ver, 1), 226, ver, 1, 0x4A526A);
}

static bool g_top_video_fmt = false;

void ui_draw(app_state_t *st) {
    video_update_screen(); /* top screen is wide only while wide video is showing */
    bool vid = video_active();
    if (vid != g_top_video_fmt) {
        gfxSetScreenFormat(GFX_TOP, vid ? GSP_RGB565_OES : GSP_BGR8_OES);
        g_top_video_fmt = vid;
    }
    if (!vid)
        draw_top_idle(st);
    draw_bottom(st);
}

int ui_handle_touch(app_state_t *st, touchPosition touch, bool is_pressed) {
    if (!is_pressed)
        return UI_ACT_NONE;
    int x = touch.px, y = touch.py;
    int act = UI_ACT_NONE;

    if (g_menu) {
        menu_layout_t m;
        menu_layout(st, &m);
        for (int i = 0; i < m.n; i++)
            if (in_rect(m.row[i], x, y))
                act = m.item[i].act;
        if (in_rect(m.chip_sound, x, y)) act = UI_ACT_SOUND;
        if (in_rect(m.chip_abxy, x, y)) act = UI_ACT_ABXY;
        if (act == UI_ACT_NONE) {
            if (!in_rect(m.card, x, y))
                g_menu = false; /* tap outside closes without touching the stream */
            return UI_ACT_NONE;
        }
        if (act != UI_ACT_SOUND && act != UI_ACT_ABXY)
            g_menu = false;
    } else if (st->touchpad) {
        rect_t back = {0, 0, R_BACK.x + R_BACK.w + 10, R_BACK.y + R_BACK.h + 10};
        if (in_rect(back, x, y))
            act = UI_ACT_TOUCHPAD_EXIT;
    } else {
        power_state_t p = power_get();
        rect_t br = battery_rect(&p);
        rect_t bhit = {br.x - 8, 0, br.w + 18, br.y + br.h + 8};
        if (in_rect(bhit, x, y)) act = UI_ACT_MENU;
        else if (in_rect(R_MODE, x, y)) act = UI_ACT_MODE;
        else if (in_rect(R_PAD, x, y)) act = UI_ACT_TOUCHPAD;
    }
    if (act != UI_ACT_NONE) {
        g_press_action = act;
        g_press_frames = 8;
    }
    return act;
}
