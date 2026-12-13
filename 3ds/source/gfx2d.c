#include "gfx2d.h"

#include <math.h>
#include <string.h>

void g2d_begin(g2d_surf_t *s, gfxScreen_t screen) {
    u16 fbw = 0, fbh = 0;
    s->fb = gfxGetFramebuffer(screen, GFX_LEFT, &fbw, &fbh);
    s->h = fbw;  /* libctru reports the rotated panel: width = 240 */
    s->w = fbh;  /* height = 320 / 400 / 800 */
}

static inline u8 *px_at(const g2d_surf_t *s, int x, int y) {
    return s->fb + ((size_t)x * s->h + (s->h - 1 - y)) * 3;
}

static inline void blend_px(u8 *p, uint32_t rgb, int a) {
    if (a <= 0)
        return;
    if (a >= 255) {
        p[0] = rgb & 0xFF;
        p[1] = (rgb >> 8) & 0xFF;
        p[2] = (rgb >> 16) & 0xFF;
        return;
    }
    int ia = 255 - a;
    p[0] = (u8)((p[0] * ia + (int)(rgb & 0xFF) * a + 127) / 255);
    p[1] = (u8)((p[1] * ia + (int)((rgb >> 8) & 0xFF) * a + 127) / 255);
    p[2] = (u8)((p[2] * ia + (int)((rgb >> 16) & 0xFF) * a + 127) / 255);
}

uint32_t g2d_mix(uint32_t a, uint32_t b, int t) {
    if (t <= 0) return a;
    if (t >= 255) return b;
    int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
    int br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
    int r = ar + (br - ar) * t / 255;
    int g = ag + (bg - ag) * t / 255;
    int bl = ab + (bb - ab) * t / 255;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
}

void g2d_rect(const g2d_surf_t *s, int x, int y, int w, int h, uint32_t rgb) {
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > s->w ? s->w : x + w;
    int y1 = y + h > s->h ? s->h : y + h;
    if (x0 >= x1 || y0 >= y1)
        return;
    u8 b = rgb & 0xFF, g = (rgb >> 8) & 0xFF, r = (rgb >> 16) & 0xFF;
    for (int cx = x0; cx < x1; cx++) {
        u8 *p = s->fb + ((size_t)cx * s->h + (s->h - y1)) * 3;
        for (int cy = y0; cy < y1; cy++) {
            p[0] = b;
            p[1] = g;
            p[2] = r;
            p += 3;
        }
    }
}

void g2d_rect_a(const g2d_surf_t *s, int x, int y, int w, int h, uint32_t rgb, int alpha) {
    if (alpha >= 255) {
        g2d_rect(s, x, y, w, h, rgb);
        return;
    }
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > s->w ? s->w : x + w, y1 = y + h > s->h ? s->h : y + h;
    for (int cx = x0; cx < x1; cx++) {
        u8 *p = s->fb + ((size_t)cx * s->h + (s->h - y1)) * 3;
        for (int cy = y0; cy < y1; cy++, p += 3)
            blend_px(p, rgb, alpha);
    }
}

void g2d_vgrad(const g2d_surf_t *s, int x, int y, int w, int h, uint32_t top, uint32_t bottom) {
    int x0 = x < 0 ? 0 : x;
    int x1 = x + w > s->w ? s->w : x + w;
    int y0 = y < 0 ? 0 : y;
    int y1 = y + h > s->h ? s->h : y + h;
    if (x0 >= x1 || y0 >= y1)
        return;
    uint8_t lut[240][3];
    for (int cy = y0; cy < y1; cy++) {
        uint32_t c = g2d_mix(top, bottom, h > 1 ? (cy - y) * 255 / (h - 1) : 0);
        lut[cy][0] = c & 0xFF;
        lut[cy][1] = (c >> 8) & 0xFF;
        lut[cy][2] = (c >> 16) & 0xFF;
    }
    for (int cx = x0; cx < x1; cx++) {
        u8 *p = s->fb + ((size_t)cx * s->h + (s->h - y1)) * 3;
        for (int cy = y1 - 1; cy >= y0; cy--) {
            p[0] = lut[cy][0];
            p[1] = lut[cy][1];
            p[2] = lut[cy][2];
            p += 3;
        }
    }
}

void g2d_dim(const g2d_surf_t *s, int num256) {
    if (num256 >= 256)
        return;
    size_t n = (size_t)s->w * s->h * 3;
    for (size_t i = 0; i < n; i++)
        s->fb[i] = (u8)((s->fb[i] * num256) >> 8);
}

/* signed distance from (px,py) to a rounded box centred at (cx,cy) with half size hx,hy */
static inline float rbox_sdf(float px, float py, float cx, float cy, float hx, float hy, float r) {
    float qx = fabsf(px - cx) - (hx - r);
    float qy = fabsf(py - cy) - (hy - r);
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float outside = sqrtf(ox * ox + oy * oy);
    float m = qx > qy ? qx : qy;
    float inside = m < 0 ? m : 0;
    return outside + inside - r;
}

void g2d_rrect_aa(const g2d_surf_t *s, float x0, float y0, float x1, float y1, float r, float stroke,
                  uint32_t top, uint32_t bottom, int alpha) {
    if (x1 <= x0 || y1 <= y0 || alpha <= 0)
        return;
    float hx = (x1 - x0) * 0.5f, hy = (y1 - y0) * 0.5f;
    if (r > hx) r = hx;
    if (r > hy) r = hy;
    if (r < 0) r = 0;
    float cx = x0 + hx, cy = y0 + hy;
    int ix0 = (int)floorf(x0), iy0 = (int)floorf(y0), ix1 = (int)ceilf(x1), iy1 = (int)ceilf(y1);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > s->w) ix1 = s->w;
    if (iy1 > s->h) iy1 = s->h;
    float hgt = y1 - y0;
    for (int y = iy0; y < iy1; y++) {
        float fy = y + 0.5f;
        float t = (fy - y0) / hgt;
        if (t < 0) t = 0;
        if (t > 1) t = 1;
        uint32_t col = g2d_mix(top, bottom, (int)(t * 255.0f + 0.5f));
        for (int x = ix0; x < ix1; x++) {
            float d = rbox_sdf(x + 0.5f, fy, cx, cy, hx, hy, r);
            float cov = 0.5f - d;
            if (cov <= 0)
                continue;
            if (cov > 1) cov = 1;
            if (stroke > 0) {
                float inner = 0.5f - (d + stroke); /* coverage of the hole */
                if (inner > 0)
                    cov -= inner > 1 ? 1 : inner;
                if (cov <= 0)
                    continue;
            }
            blend_px(px_at(s, x, y), col, (int)(cov * alpha + 0.5f));
        }
    }
}

void g2d_circle_aa(const g2d_surf_t *s, float cx, float cy, float r, uint32_t rgb, int alpha) {
    g2d_rrect_aa(s, cx - r, cy - r, cx + r, cy + r, r, 0, rgb, rgb, alpha);
}

void g2d_shadow(const g2d_surf_t *s, float x0, float y0, float x1, float y1, float r, int alpha, int blur,
                int dy) {
    if (blur < 1)
        blur = 1;
    int a = alpha / (blur + 1);
    if (a < 1)
        a = 1;
    for (int i = blur; i >= 0; i--)
        g2d_rrect_aa(s, x0 - i, y0 - i + dy, x1 + i, y1 + i + dy, r + i, 0, 0, 0, a);
}

void g2d_glow(const g2d_surf_t *s, int cx, int cy, int radius, uint32_t rgb, int alpha) {
    int x0 = cx - radius < 0 ? 0 : cx - radius, x1 = cx + radius > s->w ? s->w : cx + radius;
    int y0 = cy - radius < 0 ? 0 : cy - radius, y1 = cy + radius > s->h ? s->h : cy + radius;
    float inv = 1.0f / (float)radius;
    for (int x = x0; x < x1; x++)
        for (int y = y0; y < y1; y++) {
            float dx = (x - cx) * inv, dy = (y - cy) * inv;
            float d = sqrtf(dx * dx + dy * dy);
            if (d >= 1)
                continue;
            float k = 1 - d;
            blend_px(px_at(s, x, y), rgb, (int)(alpha * k * k + 0.5f));
        }
}

/* ---- text ---- */

/* Next glyph index from UTF-8 (advances *p); -1 at end. */
static int next_glyph(const char **p) {
    const unsigned char *u = (const unsigned char *)*p;
    if (!*u)
        return -1;
    if (u[0] < 0x80) {
        *p += 1;
        return (u[0] >= 32 && u[0] < 127) ? u[0] - 32 : ('?' - 32);
    }
    if (u[0] == 0xC2 && u[1] == 0xB7) {
        *p += 2;
        return G2D_GLYPH_MIDDOT;
    }
    if (u[0] == 0xE2 && u[1] == 0x80 && u[2] == 0xA6) {
        *p += 3;
        return G2D_GLYPH_ELLIPSIS;
    }
    if (u[0] == 0xE2 && u[1] == 0x86 && u[2] == 0x92) {
        *p += 3;
        return G2D_GLYPH_ARROW;
    }
    /* skip any other multibyte sequence */
    int n = 1;
    while (u[n] && (u[n] & 0xC0) == 0x80)
        n++;
    *p += n;
    return '?' - 32;
}

static int kern_adj(const g2d_font_t *f, int a, int b) {
    if (a < 0 || a > 94 || b < 0 || b > 94 || !f->nkern)
        return 0;
    int lo = 0, hi = f->nkern - 1;
    int key = (a << 8) | b;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        int k = (f->kern[mid].a << 8) | f->kern[mid].b;
        if (k == key)
            return f->kern[mid].adj;
        if (k < key)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return 0;
}

static void draw_glyph(const g2d_surf_t *s, const g2d_font_t *f, int gi, int x, int y, uint32_t rgb) {
    const g2d_glyph_t *g = &f->g[gi];
    const uint8_t *a = f->bits + g->off;
    int gx = x + g->ox, gy = y + g->oy;
    for (int row = 0; row < g->h; row++) {
        int yy = gy + row;
        if (yy < 0 || yy >= s->h)
            continue;
        for (int col = 0; col < g->w; col++) {
            int v = a[row * g->w + col];
            int xx = gx + col;
            if (!v || xx < 0 || xx >= s->w)
                continue;
            blend_px(px_at(s, xx, yy), rgb, v);
        }
    }
}

int g2d_text(const g2d_surf_t *s, const g2d_font_t *f, int x, int y, const char *str, uint32_t rgb) {
    int pen = x * 64, prev = -1, gi;
    while ((gi = next_glyph(&str)) >= 0) {
        pen += kern_adj(f, prev, gi);
        if (s)
            draw_glyph(s, f, gi, (pen + 32) >> 6, y, rgb);
        pen += f->g[gi].adv;
        prev = gi;
    }
    return (pen + 32) >> 6;
}

int g2d_text_w(const g2d_font_t *f, const char *str) {
    return g2d_text(NULL, f, 0, 0, str, 0);
}

void g2d_text_c(const g2d_surf_t *s, const g2d_font_t *f, int cx, int y, const char *str, uint32_t rgb) {
    g2d_text(s, f, cx - g2d_text_w(f, str) / 2, y, str, rgb);
}

void g2d_text_r(const g2d_surf_t *s, const g2d_font_t *f, int rx, int y, const char *str, uint32_t rgb) {
    g2d_text(s, f, rx - g2d_text_w(f, str), y, str, rgb);
}

int g2d_text_vc(const g2d_font_t *f, int cy) {
    int cap = (f->px * 727 + 500) / 1000; /* Inter cap height = 0.727 em */
    return cy - (cap + 1) / 2 - (f->ascent - cap);
}

void g2d_text_fit(char *out, size_t cap, const g2d_font_t *f, const char *str, int max_px) {
    size_t n = strlen(str);
    if (n + 1 > cap)
        n = cap - 1;
    memcpy(out, str, n);
    out[n] = 0;
    if (g2d_text_w(f, out) <= max_px)
        return;
    while (n > 0) {
        n--;
        while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80)
            n--; /* don't cut a UTF-8 sequence */
        while (n > 0 && out[n - 1] == ' ')
            n--;
        if (n + 4 > cap)
            continue;
        memcpy(out + n, "\xE2\x80\xA6", 4);
        if (g2d_text_w(f, out) <= max_px)
            return;
    }
    out[0] = 0;
}

void g2d_icon(const g2d_surf_t *s, const g2d_icon_t *ic, int x, int y, uint32_t rgb, int alpha) {
    for (int row = 0; row < ic->h; row++) {
        int yy = y + row;
        if (yy < 0 || yy >= s->h)
            continue;
        for (int col = 0; col < ic->w; col++) {
            int v = ic->a[row * ic->w + col];
            int xx = x + col;
            if (!v || xx < 0 || xx >= s->w)
                continue;
            blend_px(px_at(s, xx, yy), rgb, v * alpha / 255);
        }
    }
}

void g2d_icon_c(const g2d_surf_t *s, const g2d_icon_t *ic, int cx, int cy, uint32_t rgb, int alpha) {
    g2d_icon(s, ic, cx - ic->w / 2, cy - ic->h / 2, rgb, alpha);
}
