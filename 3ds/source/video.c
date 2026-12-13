#include "app.h"

#include <string.h>

/*
 * New 3DS MVD hardware H.264 decode -> top screen.
 *
 * How this works (and why v0.1.3 showed "random flashing"):
 *
 *  - mvd:STD writes a plain row-major BGR565 image of the size given to
 *    mvdstdGenerateDefaultConfig().  The size MUST match the stream's SPS.
 *    v0.1.3 hard-coded 240x400 while the bridge sends 400x240, so the decoder
 *    wrote garbage.  We now read width/height from every SPS.
 *  - The 3DS top framebuffer is NOT row-major: it is stored column by column
 *    (240 px per column, bottom-to-top), so a 400x240 image must be rotated.
 *    The devkitPro mvd example only decodes straight into the framebuffer
 *    because its video is pre-rotated (240 wide x 400 tall).  We support both:
 *    a 240-wide (pre-rotated) stream is copied as-is, a landscape stream is
 *    rotated on the ARM11 while copying.
 *  - v0.1.3 decoded into whichever framebuffer happened to be the back buffer
 *    and then swapped every vblank, so the two buffers alternated between the
 *    newest frame and stale/uninitialised data at 60 Hz.  We now decode into
 *    our own linear buffer and copy the latest frame into the current back
 *    buffer on every present().
 *  - The CPU reads the MVD output, so its data cache is invalidated after each
 *    render.
 */

static ui_video_mode_t g_mode = UI_MODE_FIT;
static u8 *g_inbuf = NULL;   /* NAL input, linear + aligned (MVD DMA) */
static u16 *g_outbuf = NULL; /* MVD output, linear, row-major BGR565 */
static const size_t g_inbuf_size = 0x100000;
#define OUT_MAX_W 800
#define OUT_MAX_H 480
static const size_t g_outbuf_size = OUT_MAX_W * OUT_MAX_H * 2;
static MVDSTD_Config g_mvdcfg;
static bool g_mvd_ok = false;
static bool g_mvd_tried = false;
static u64 g_last_frame_ms = 0;
static bool g_have_frame = false;   /* g_outbuf holds a valid picture of g_vw x g_vh */
static bool g_ever_frame = false;   /* a picture has been shown since (re)connect */
static bool g_wide_applied = false;
static u32 g_rx_nals = 0, g_dec_ok = 0, g_rendered = 0, g_proc_calls = 0, g_err_logs = 0;
static u32 g_last_rx = 0;
static u64 g_last_stats_ms = 0;
static u32 g_vw = 400, g_vh = 240; /* current stream size (from SPS) */
/* v0.1.9: copy/rotate a decoded picture into each of the two top back
 * buffers only once (800x240 rotation is ~2x the work of 400x240; at 60 Hz
 * vblanks and ~30 fps video half the copies were of an unchanged frame). */
static u32 g_frame_serial = 0;
static u16 *g_slot_fb[2] = {NULL, NULL};
static u32 g_slot_ser[2] = {0, 0};
static u16 g_slot_h[2] = {0, 0};
static int g_slot_next = 0;
static void slots_invalidate(void) {
    g_slot_fb[0] = g_slot_fb[1] = NULL;
    g_slot_ser[0] = g_slot_ser[1] = 0;
}

bool g_mvd_failed_reported = false;

Result video_init(void) {
    return 0; /* buffers + mvd:STD are created lazily on the first NAL */
}

static void configure_mvd(void) {
    mvdstdGenerateDefaultConfig(&g_mvdcfg, g_vw, g_vh, g_vw, g_vh,
                                NULL, (u32 *)g_outbuf, (u32 *)g_outbuf);
}

static bool ensure_mvd(void) {
    if (g_mvd_ok)
        return true;
    if (g_mvd_tried)
        return false;
    g_mvd_tried = true;

    g_inbuf = (u8 *)linearMemAlign(g_inbuf_size, 0x40);
    g_outbuf = (u16 *)linearMemAlign(g_outbuf_size, 0x40);
    if (!g_inbuf || !g_outbuf) {
        g_mvd_failed_reported = true;
        return false;
    }
    memset(g_outbuf, 0, g_outbuf_size);
    GSPGPU_FlushDataCache(g_outbuf, g_outbuf_size);

    Result ret = mvdstdInit(MVDMODE_VIDEOPROCESSING, MVD_INPUT_H264,
                            MVD_OUTPUT_BGR565, MVD_DEFAULT_WORKBUF_SIZE, NULL);
    g_mvd_ok = R_SUCCEEDED(ret);
    net_log("mvdstdInit ret=0x%08lX ok=%d in=%p out=%p", (unsigned long)ret, g_mvd_ok, (void *)g_inbuf, (void *)g_outbuf);
    if (!g_mvd_ok) {
        g_mvd_failed_reported = true;
        return false;
    }
    configure_mvd();
    return true;
}

void video_exit(void) {
    if (g_mvd_ok) {
        mvdstdExit();
        g_mvd_ok = false;
    }
    if (g_inbuf) {
        linearFree(g_inbuf);
        g_inbuf = NULL;
    }
    if (g_outbuf) {
        linearFree(g_outbuf);
        g_outbuf = NULL;
    }
    g_mvd_tried = false;
    g_have_frame = false;
    g_ever_frame = false;
}

void video_set_mode(ui_video_mode_t mode) {
    g_mode = mode;
    /* The top screen only goes 800 px wide while wide video is actually showing
     * (see video_update_screen); the status UI is drawn at 400 px. */
    /* stream size follows from the next SPS the bridge sends */
}

/* v0.1.9: the bridge streams 800x240 in EVERY mode (Fit is aspect-correct
 * 766x240 on the panel's half-width pixels, padded to 800), so the top screen
 * goes 800 px wide whenever an 800-wide picture is live - full horizontal
 * resolution for small in-game text. A 400-wide stream (older bridge) keeps
 * the normal 400 px mode. Idle/disconnected: back to 400 for the status UI. */
void video_update_screen(void) {
    bool want = video_active() && g_vw > 400;
    if (want != g_wide_applied) {
        slots_invalidate();
        gfxSetWide(want);
        g_wide_applied = want;
        net_log("gfxSetWide(%d)", want);
    }
}

void video_reset(void) {
    slots_invalidate();
    g_have_frame = false;
    g_ever_frame = false;
    g_last_frame_ms = 0;
    g_vw = 400;
    g_vh = 240;
    if (g_mvd_ok)
        configure_mvd();
}

void video_log_state(void) {
    net_log("video: mode=%d wide_applied=%d mvd_ok=%d tried=%d stream=%ux%u", (int)g_mode,
            g_wide_applied, g_mvd_ok, g_mvd_tried, (unsigned)g_vw, (unsigned)g_vh);
}

void video_stats_tick(void) {
    u64 now = osGetTime();
    if (now - g_last_stats_ms < 2000)
        return;
    g_last_stats_ms = now;
    if (g_rx_nals == g_last_rx && (now / 2000) % 5 != 0)
        return; /* idle: only every ~10 s */
    g_last_rx = g_rx_nals;
    net_log("stats rx=%u dec=%u ren=%u out=%ux%u act=%d", (unsigned)g_rx_nals, (unsigned)g_dec_ok,
            (unsigned)g_rendered, (unsigned)g_vw, (unsigned)g_vh, (int)video_active());
}

/* ---- SPS width/height (H.264 7.3.2.1) ---------------------------------- */

typedef struct {
    const u8 *p;
    size_t n;
    size_t bit;
} bits_t;

static u32 rd_bit(bits_t *b) {
    if (b->bit >= b->n * 8)
        return 0;
    u32 v = (b->p[b->bit >> 3] >> (7 - (b->bit & 7))) & 1;
    b->bit++;
    return v;
}
static u32 rd_bits(bits_t *b, int k) {
    u32 v = 0;
    while (k--)
        v = (v << 1) | rd_bit(b);
    return v;
}
static u32 rd_ue(bits_t *b) {
    int z = 0;
    while (rd_bit(b) == 0 && z < 32)
        z++;
    return ((1u << z) - 1) + rd_bits(b, z);
}
static int32_t rd_se(bits_t *b) {
    u32 k = rd_ue(b);
    return (k & 1) ? (int32_t)((k + 1) / 2) : -(int32_t)(k / 2);
}

/* nal: bytes after the start code, starting with the NAL header byte */
bool video_parse_sps(const u8 *nal, size_t len, u32 *w, u32 *h) {
    u8 rbsp[128];
    size_t n = 0;
    int zeros = 0;
    for (size_t i = 1; i < len && n < sizeof(rbsp); i++) { /* skip header */
        if (zeros >= 2 && nal[i] == 3) {
            zeros = 0;
            continue; /* emulation prevention byte */
        }
        zeros = nal[i] == 0 ? zeros + 1 : 0;
        rbsp[n++] = nal[i];
    }
    bits_t b = {rbsp, n, 0};
    u32 profile = rd_bits(&b, 8);
    rd_bits(&b, 16); /* constraint flags + level */
    rd_ue(&b);       /* sps id */
    u32 chroma = 1;
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 ||
        profile == 44 || profile == 83 || profile == 86 || profile == 118 ||
        profile == 128 || profile == 138 || profile == 139 || profile == 134) {
        chroma = rd_ue(&b);
        if (chroma == 3)
            rd_bit(&b);
        rd_ue(&b); /* bit depth luma */
        rd_ue(&b); /* bit depth chroma */
        rd_bit(&b);
        if (rd_bit(&b)) { /* scaling matrices */
            for (int i = 0; i < (chroma != 3 ? 8 : 12); i++) {
                if (rd_bit(&b)) {
                    int size = i < 6 ? 16 : 64, last = 8, next = 8;
                    for (int j = 0; j < size; j++) {
                        if (next)
                            next = (last + rd_se(&b) + 256) % 256;
                        last = next ? next : last;
                    }
                }
            }
        }
    }
    rd_ue(&b); /* log2_max_frame_num */
    u32 poc = rd_ue(&b);
    if (poc == 0) {
        rd_ue(&b);
    } else if (poc == 1) {
        rd_bit(&b);
        rd_se(&b);
        rd_se(&b);
        u32 cyc = rd_ue(&b);
        for (u32 i = 0; i < cyc && i < 256; i++)
            rd_se(&b);
    }
    rd_ue(&b); /* max_num_ref_frames */
    rd_bit(&b);
    u32 mbw = rd_ue(&b) + 1;
    u32 mbh = rd_ue(&b) + 1;
    u32 frame_mbs_only = rd_bit(&b);
    if (!frame_mbs_only)
        rd_bit(&b);
    rd_bit(&b); /* direct_8x8 */
    u32 ww = mbw * 16;
    u32 hh = mbh * 16 * (2 - frame_mbs_only);
    if (rd_bit(&b)) { /* cropping */
        u32 l = rd_ue(&b), r = rd_ue(&b), t = rd_ue(&b), bo = rd_ue(&b);
        u32 cx = chroma == 0 ? 1 : 2;
        u32 cy = (chroma == 1 ? 2 : 1) * (2 - frame_mbs_only);
        ww -= (l + r) * cx;
        hh -= (t + bo) * cy;
    }
    if (ww == 0 || hh == 0 || ww > 4096 || hh > 4096)
        return false;
    *w = ww;
    *h = hh;
    return true;
}

/* ---- decode ------------------------------------------------------------ */

static void process_one_nal(const u8 *nal, size_t nal_size) {
    /* nal includes its start code; mvdstd wants a 3-byte 00 00 01 prefix */
    if (nal_size >= 4 && nal[0] == 0 && nal[1] == 0 && nal[2] == 0 && nal[3] == 1) {
        nal++;
        nal_size--;
    }
    if (nal_size < 4 || nal_size > g_inbuf_size)
        return;

    u8 nal_type = nal[3] & 0x1F;
    g_rx_nals++;
    if (nal_type == 7) {
        u32 w = 0, h = 0;
        if (!video_parse_sps(nal + 3, nal_size - 3, &w, &h)) {
            net_log("sps parse failed (%u bytes)", (unsigned)nal_size);
        } else if (w > OUT_MAX_W || h > OUT_MAX_H || (w % 16) != 0 || (h % 16) != 0) {
            net_log("sps %ux%u rejected", (unsigned)w, (unsigned)h);
        } else if (w != g_vw || h != g_vh) {
            net_log("sps %ux%u -> reconfig (was %ux%u)", (unsigned)w, (unsigned)h, (unsigned)g_vw,
                    (unsigned)g_vh);
            g_vw = w;
            g_vh = h;
            configure_mvd();
            g_have_frame = false;
        } else if (g_proc_calls < 5) {
            net_log("sps %ux%u (same)", (unsigned)w, (unsigned)h);
        }
    }

    memmove(g_inbuf, nal, nal_size);
    GSPGPU_FlushDataCache(g_inbuf, nal_size);

    MVDSTD_ProcessNALUnitOut pout;
    memset(&pout, 0, sizeof(pout));
    Result ret = mvdstdProcessVideoFrame(g_inbuf, nal_size, 0, &pout);
    bool okres = MVD_CHECKNALUPROC_SUCCESS(ret);
    if (g_proc_calls < 5 || (!okres && g_err_logs < 20)) {
        if (!okres)
            g_err_logs++;
        net_log("proc#%u nal=%u size=%u ret=0x%08lX rem=%u", (unsigned)g_proc_calls, (unsigned)nal_type,
                (unsigned)nal_size, (unsigned long)ret, (unsigned)pout.remaining_size);
    }
    g_proc_calls++;
    if (!okres)
        return;
    g_dec_ok++;
    /* same rule as devkitPro's 3ds-examples/mvd (one NAL per call) */
    if (ret == MVD_STATUS_PARAMSET || ret == MVD_STATUS_INCOMPLETEPROCESSING)
        return;

    Result rr = mvdstdRenderVideoFrame(&g_mvdcfg, true);
    if (rr != MVD_STATUS_OK) {
        if (g_err_logs < 20) {
            g_err_logs++;
            net_log("render ret=0x%08lX (proc ret=0x%08lX nal=%u)", (unsigned long)rr, (unsigned long)ret,
                    (unsigned)nal_type);
        }
        return;
    }
    GSPGPU_InvalidateDataCache(g_outbuf, g_vw * g_vh * 2);
    g_have_frame = true;
    g_ever_frame = true;
    g_rendered++;
    if (++g_frame_serial == 0)
        g_frame_serial = 1;
    if (g_rendered <= 3)
        net_log("rendered #%u %ux%u", (unsigned)g_rendered, (unsigned)g_vw, (unsigned)g_vh);
    g_last_frame_ms = osGetTime();
}

static const u8 *find_start_code(const u8 *p, const u8 *end) {
    while (p + 3 <= end) {
        if (p[0] == 0 && p[1] == 0 && p[2] == 1)
            return p;
        if (p + 4 <= end && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1)
            return p;
        p++;
    }
    return NULL;
}

void video_feed_nal(const uint8_t *data, uint32_t length) {
    if (!data || length < 4)
        return;
    if (!ensure_mvd())
        return;

    const u8 *end = data + length;
    const u8 *start = find_start_code(data, end);
    if (!start) {
        if (length + 3 > g_inbuf_size)
            return;
        g_inbuf[0] = 0;
        g_inbuf[1] = 0;
        g_inbuf[2] = 1;
        memcpy(g_inbuf + 3, data, length);
        process_one_nal(g_inbuf, length + 3);
        return;
    }
    while (start) {
        int sc = (start[2] == 1) ? 3 : 4;
        const u8 *next = find_start_code(start + sc, end);
        process_one_nal(start, (size_t)((next ? next : end) - start));
        start = next;
    }
}

/* Copy the newest decoded frame into the current top back buffer.
 * Call once per loop iteration, before gfxFlushBuffers/gfxSwapBuffers. */
void video_present(void) {
    if (!g_have_frame || !video_active())
        return;
    if (gfxGetScreenFormat(GFX_TOP) != GSP_RGB565_OES) {
        slots_invalidate();
        return; /* ui_draw switches the format; next frame will copy */
    }

    u16 fbw = 0, fbh = 0; /* libctru: fbw = 240 (panel height), fbh = 400/800 */
    u16 *fb = (u16 *)gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &fbw, &fbh);
    if (!fb || fbw == 0 || fbh == 0)
        return;
    for (int i = 0; i < 2; i++)
        if (g_slot_fb[i] == fb && g_slot_h[i] == fbh && g_slot_ser[i] == g_frame_serial)
            return; /* this back buffer already shows the newest frame (+ LIVE pill) */
    {
        int i = g_slot_fb[0] == fb ? 0 : g_slot_fb[1] == fb ? 1 : g_slot_next;
        g_slot_next = (i + 1) & 1;
        g_slot_fb[i] = fb;
        g_slot_h[i] = fbh;
        g_slot_ser[i] = g_frame_serial;
    }
    const u16 *src = g_outbuf;

    if (g_vw == fbw) {
        /* pre-rotated stream (240 wide): already in framebuffer order */
        u32 cols = g_vh < fbh ? g_vh : fbh;
        u32 off = (fbh - cols) / 2;
        memset(fb, 0, (size_t)fbw * fbh * 2);
        memcpy(fb + (size_t)off * fbw, src, (size_t)cols * fbw * 2);
        ui_live_badge_rgb565(fb, fbw, fbh);
        return;
    }

    /* landscape stream: rotate. screen (x,y) lives at fb[x*fbw + (fbw-1-y)] */
    u32 vw = g_vw < fbh ? g_vw : fbh;
    u32 vh = g_vh < fbw ? g_vh : fbw;
    u32 xoff = (fbh - vw) / 2;
    u32 yoff = (fbw - vh) / 2;
    if (vw != fbh || vh != fbw)
        memset(fb, 0, (size_t)fbw * fbh * 2);
    for (u32 x = 0; x < vw; x++) {
        u16 *col = fb + (size_t)(x + xoff) * fbw + (fbw - 1 - yoff);
        const u16 *s = src + x;
        for (u32 y = 0; y < vh; y++) {
            *col-- = *s;
            s += g_vw;
        }
    }
    /* small translucent LIVE pill, top-left (drawn every frame: the back
     * buffer is rewritten each present). Doubles its columns at 800 wide. */
    ui_live_badge_rgb565(fb, fbw, fbh);
}

/* True while decoded frames are arriving (top screen belongs to MVD). */
bool video_active(void) {
    /* Stay on the picture while connected: a static tablet screen sends no frames. */
    return g_ever_frame && net_is_connected();
}
