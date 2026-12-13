#ifndef A3DS_GFX2D_H
#define A3DS_GFX2D_H

#include <3ds.h>
#include <stddef.h>
#include <stdint.h>

#include "ui_assets.h"

/* Tiny software renderer for the 3DS BGR8 framebuffers (column-major, y flipped).
 * Colors are 0xRRGGBB, alpha is 0..255. Everything is clipped to the surface.
 * Shapes are anti-aliased (signed-distance rounded rects); text is Inter,
 * pre-rasterized to 8-bit alpha (see tools/gen_ui_assets.py). */
typedef struct {
    u8 *fb;
    int w; /* 320 (bottom) / 400 (top) / 800 (top, wide) */
    int h; /* always 240 */
} g2d_surf_t;

void g2d_begin(g2d_surf_t *s, gfxScreen_t screen);
void g2d_rect(const g2d_surf_t *s, int x, int y, int w, int h, uint32_t rgb);
void g2d_rect_a(const g2d_surf_t *s, int x, int y, int w, int h, uint32_t rgb, int alpha);
void g2d_vgrad(const g2d_surf_t *s, int x, int y, int w, int h, uint32_t top, uint32_t bottom);
void g2d_dim(const g2d_surf_t *s, int num256); /* scale every pixel by num256/256 */
uint32_t g2d_mix(uint32_t a, uint32_t b, int t255); /* t255 = 0 -> a, 255 -> b */

/* Anti-aliased rounded rect in float coords [x0,x1) x [y0,y1). stroke == 0 fills;
 * stroke > 0 draws a ring that wide just inside the edge. Vertical gradient top->bottom. */
void g2d_rrect_aa(const g2d_surf_t *s, float x0, float y0, float x1, float y1, float r, float stroke,
                  uint32_t top, uint32_t bottom, int alpha);
void g2d_circle_aa(const g2d_surf_t *s, float cx, float cy, float r, uint32_t rgb, int alpha);
/* Soft drop shadow under a rounded rect (layered AA rrects). */
void g2d_shadow(const g2d_surf_t *s, float x0, float y0, float x1, float y1, float r, int alpha, int blur,
                int dy);
/* Radial glow (alpha falls off linearly to 0 at radius). */
void g2d_glow(const g2d_surf_t *s, int cx, int cy, int radius, uint32_t rgb, int alpha);

/* Text (UTF-8; "·" "…" "→" supported). y is the top of the line box. Returns end x. */
int g2d_text(const g2d_surf_t *s, const g2d_font_t *f, int x, int y, const char *str, uint32_t rgb);
int g2d_text_w(const g2d_font_t *f, const char *str);
void g2d_text_c(const g2d_surf_t *s, const g2d_font_t *f, int cx, int y, const char *str, uint32_t rgb);
void g2d_text_r(const g2d_surf_t *s, const g2d_font_t *f, int rx, int y, const char *str, uint32_t rgb);
/* Line-box top that vertically centres the font's cap height on cy. */
int g2d_text_vc(const g2d_font_t *f, int cy);
/* Copy str into out, ending in "…" if needed so it fits max_px. */
void g2d_text_fit(char *out, size_t cap, const g2d_font_t *f, const char *str, int max_px);

void g2d_icon(const g2d_surf_t *s, const g2d_icon_t *ic, int x, int y, uint32_t rgb, int alpha);
void g2d_icon_c(const g2d_surf_t *s, const g2d_icon_t *ic, int cx, int cy, uint32_t rgb, int alpha);

#endif
