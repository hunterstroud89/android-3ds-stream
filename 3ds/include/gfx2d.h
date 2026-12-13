#ifndef A3DS_GFX2D_H
#define A3DS_GFX2D_H

#include <3ds.h>
#include <stdint.h>

/* Tiny software renderer for the 3DS BGR8 framebuffers (column-major, y flipped).
 * Colors are 0xRRGGBB. Everything is clipped to the surface. */
typedef struct {
    u8 *fb;
    int w; /* 320 (bottom) / 400 (top) / 800 (top, wide) */
    int h; /* always 240 */
} g2d_surf_t;

void g2d_begin(g2d_surf_t *s, gfxScreen_t screen);
void g2d_rect(const g2d_surf_t *s, int x, int y, int w, int h, uint32_t rgb);
void g2d_rrect(const g2d_surf_t *s, int x, int y, int w, int h, int r, uint32_t rgb);
void g2d_rrect_grad(const g2d_surf_t *s, int x, int y, int w, int h, int r,
                    uint32_t top, uint32_t bottom);
void g2d_vgrad(const g2d_surf_t *s, int x, int y, int w, int h, uint32_t top, uint32_t bottom);
void g2d_circle(const g2d_surf_t *s, int cx, int cy, int r, uint32_t rgb);
void g2d_dim(const g2d_surf_t *s, int num256); /* scale every pixel by num256/256 */
void g2d_rrect_outline(const g2d_surf_t *s, int x, int y, int w, int h, int r, uint32_t rgb);
void g2d_text(const g2d_surf_t *s, int x, int y, const char *str, int scale, uint32_t rgb);
void g2d_text_bold(const g2d_surf_t *s, int x, int y, const char *str, int scale, uint32_t rgb);
void g2d_text_center(const g2d_surf_t *s, int cx, int y, const char *str, int scale, uint32_t rgb);
int g2d_text_width(const char *str, int scale);
/* Copy str into out (cap bytes), shortening with ".." so it fits max_px at scale. */
void g2d_fit_text(char *out, size_t cap, const char *str, int max_px, int scale);

#endif
