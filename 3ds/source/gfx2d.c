#include "gfx2d.h"

#include <math.h>
#include <string.h>

#include "font8x8.h"

void g2d_begin(g2d_surf_t *s, gfxScreen_t screen) {
    u16 fbw = 0, fbh = 0;
    s->fb = gfxGetFramebuffer(screen, GFX_LEFT, &fbw, &fbh);
    s->h = fbw;  /* libctru reports the rotated panel: width = 240 */
    s->w = fbh;  /* height = 320 / 400 / 800 */
}

static inline void put_px(const g2d_surf_t *s, int x, int y, uint32_t rgb) {
    if (x < 0 || y < 0 || x >= s->w || y >= s->h)
        return;
    u8 *p = s->fb + ((size_t)x * s->h + (s->h - 1 - y)) * 3;
    p[0] = rgb & 0xFF;
    p[1] = (rgb >> 8) & 0xFF;
    p[2] = (rgb >> 16) & 0xFF;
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
        /* a column is contiguous in memory, with y running backwards */
        u8 *p = s->fb + ((size_t)cx * s->h + (s->h - y1)) * 3;
        for (int cy = y0; cy < y1; cy++) {
            p[0] = b;
            p[1] = g;
            p[2] = r;
            p += 3;
        }
    }
}

static int corner_inset(int row, int h, int r) {
    if (r <= 0)
        return 0;
    int d = row < h - 1 - row ? row : h - 1 - row;
    if (d >= r)
        return 0;
    float dy = (float)r - (float)d - 0.5f;
    float dx = sqrtf((float)(r * r) - dy * dy);
    int inset = r - (int)(dx + 0.5f);
    return inset < 0 ? 0 : inset;
}

static uint32_t lerp_rgb(uint32_t a, uint32_t b, int num, int den) {
    if (den <= 0)
        return a;
    int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
    int br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
    int r = ar + (br - ar) * num / den;
    int g = ag + (bg - ag) * num / den;
    int bl = ab + (bb - ab) * num / den;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
}

void g2d_rrect_grad(const g2d_surf_t *s, int x, int y, int w, int h, int r,
                    uint32_t top, uint32_t bottom) {
    for (int row = 0; row < h; row++) {
        int in = corner_inset(row, h, r);
        g2d_rect(s, x + in, y + row, w - 2 * in, 1, lerp_rgb(top, bottom, row, h - 1));
    }
}

void g2d_rrect(const g2d_surf_t *s, int x, int y, int w, int h, int r, uint32_t rgb) {
    g2d_rrect_grad(s, x, y, w, h, r, rgb, rgb);
}

void g2d_rrect_outline(const g2d_surf_t *s, int x, int y, int w, int h, int r, uint32_t rgb) {
    for (int row = 0; row < h; row++) {
        int in = corner_inset(row, h, r);
        if (row == 0 || row == h - 1) {
            g2d_rect(s, x + in, y + row, w - 2 * in, 1, rgb);
        } else {
            g2d_rect(s, x + in, y + row, 1, 1, rgb);
            g2d_rect(s, x + w - 1 - in, y + row, 1, 1, rgb);
        }
    }
}

int g2d_text_width(const char *str, int scale) {
    return (int)strlen(str) * 8 * scale;
}

void g2d_text(const g2d_surf_t *s, int x, int y, const char *str, int scale, uint32_t rgb) {
    for (; *str; str++, x += 8 * scale) {
        unsigned c = (unsigned char)*str;
        if (c > 127)
            c = '?';
        const unsigned char *gl = font8x8_basic[c];
        for (int row = 0; row < 8; row++) {
            unsigned bits = gl[row];
            int col = 0;
            while (col < 8) {
                if (!(bits & (1u << col))) {
                    col++;
                    continue;
                }
                int run = 0; /* merge horizontal runs into one rect */
                while (col + run < 8 && (bits & (1u << (col + run))))
                    run++;
                g2d_rect(s, x + col * scale, y + row * scale, run * scale, scale, rgb);
                col += run;
            }
        }
    }
}

void g2d_text_bold(const g2d_surf_t *s, int x, int y, const char *str, int scale, uint32_t rgb) {
    g2d_text(s, x, y, str, scale, rgb);
    g2d_text(s, x + 1, y, str, scale, rgb);
}

void g2d_text_center(const g2d_surf_t *s, int cx, int y, const char *str, int scale, uint32_t rgb) {
    g2d_text(s, cx - g2d_text_width(str, scale) / 2, y, str, scale, rgb);
}

void g2d_fit_text(char *out, size_t cap, const char *str, int max_px, int scale) {
    size_t max_chars = (size_t)(max_px / (8 * scale));
    if (max_chars + 1 > cap)
        max_chars = cap - 1;
    size_t n = strlen(str);
    if (n <= max_chars) {
        memcpy(out, str, n + 1);
        return;
    }
    if (max_chars < 3) {
        out[0] = 0;
        return;
    }
    memcpy(out, str, max_chars - 2);
    out[max_chars - 2] = '.';
    out[max_chars - 1] = '.';
    out[max_chars] = 0;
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
        uint32_t c = lerp_rgb(top, bottom, cy - y, h - 1);
        lut[cy][0] = c & 0xFF;
        lut[cy][1] = (c >> 8) & 0xFF;
        lut[cy][2] = (c >> 16) & 0xFF;
    }
    for (int cx = x0; cx < x1; cx++) {
        u8 *p = s->fb + ((size_t)cx * s->h + (s->h - y1)) * 3;
        for (int cy = y1 - 1; cy >= y0; cy--) { /* memory runs bottom-up */
            p[0] = lut[cy][0];
            p[1] = lut[cy][1];
            p[2] = lut[cy][2];
            p += 3;
        }
    }
}

void g2d_circle(const g2d_surf_t *s, int cx, int cy, int r, uint32_t rgb) {
    for (int dy = -r; dy <= r; dy++) {
        float f = (float)(r * r) - (float)(dy * dy) + (float)r * 0.5f;
        if (f < 0)
            continue;
        int dx = (int)sqrtf(f);
        g2d_rect(s, cx - dx, cy + dy, 2 * dx + 1, 1, rgb);
    }
}

void g2d_dim(const g2d_surf_t *s, int num256) {
    size_t n = (size_t)s->w * s->h * 3;
    for (size_t i = 0; i < n; i++)
        s->fb[i] = (u8)((s->fb[i] * num256) >> 8);
}
