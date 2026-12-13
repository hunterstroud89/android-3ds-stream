#include "app.h"

#include <string.h>

/* New 3DS MVD hardware H.264 decode → top screen BGR565 */

static bool g_inited = false;
static ui_video_mode_t g_mode = UI_MODE_FIT;
static u8 *g_inbuf = NULL;
static u8 *g_outbuf = NULL;
static size_t g_inbuf_size = 0x100000;
static size_t g_outbuf_size = 800 * 240 * 2;
static MVDSTD_Config g_mvdcfg;
static bool g_mvd_ok = false;
static bool g_wide = false;
static u64 g_last_frame_ms = 0;
void video_set_mode(ui_video_mode_t mode);

bool g_mvd_failed_reported = false;
static bool g_mvd_tried = false;

/* No-op at boot: buffers + mvd:STD are created lazily on the first video NAL,
 * so a missing/unsupported MVD service can never break startup. */
Result video_init(void) {
    return 0;
}

static bool ensure_mvd(void) {
    if (g_mvd_ok)
        return true;
    if (g_mvd_tried)
        return false;
    g_mvd_tried = true;

    g_inbuf = (u8 *)linearMemAlign(g_inbuf_size, 0x40);
    g_outbuf = (u8 *)linearMemAlign(g_outbuf_size, 0x40);
    if (!g_inbuf || !g_outbuf)
        return false;

    /* Prefer physical addresses in the 0x30* linear range (New 3DS). */
    Result ret = mvdstdInit(MVDMODE_VIDEOPROCESSING, MVD_INPUT_H264,
                            MVD_OUTPUT_BGR565, MVD_DEFAULT_WORKBUF_SIZE, NULL);
    g_mvd_ok = R_SUCCEEDED(ret);
    if (g_mvd_ok) {
        mvdstdGenerateDefaultConfig(&g_mvdcfg, 240, 400, 240, 400,
                                    NULL, (u32 *)g_outbuf, (u32 *)g_outbuf);
    }

    g_inited = true;
    if (!g_mvd_ok)
        g_mvd_failed_reported = true;
    if (g_mvd_ok)
        video_set_mode(g_mode);
    return g_mvd_ok;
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
    g_inited = false;
    g_mvd_tried = false;
}

void video_set_mode(ui_video_mode_t mode) {
    g_mode = mode;
    g_wide = (mode == UI_MODE_WIDE);
    gfxSetWide(g_wide);
    if (g_mvd_ok) {
        int w = g_wide ? 800 : 400;
        mvdstdGenerateDefaultConfig(&g_mvdcfg, 240, w, 240, w,
                                    NULL, (u32 *)g_outbuf, (u32 *)g_outbuf);
    }
}

static const u8 *find_start_code(const u8 *p, const u8 *end, int *sc_len) {
    while (p + 3 < end) {
        if (p[0] == 0 && p[1] == 0 && p[2] == 1) {
            *sc_len = 3;
            return p;
        }
        if (p + 4 <= end && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1) {
            *sc_len = 4;
            return p;
        }
        p++;
    }
    return NULL;
}

static void process_one_nal(const u8 *nal, size_t nal_size) {
    if (!ensure_mvd() || nal_size < 4 || nal_size > g_inbuf_size)
        return;

    /* mvdstd wants NAL starting with 00 00 01 */
    const u8 *src = nal;
    size_t sz = nal_size;
    if (sz >= 4 && nal[0] == 0 && nal[1] == 0 && nal[2] == 0 && nal[3] == 1) {
        src = nal + 1; /* convert 4-byte to 3-byte start code in place via copy */
        sz = nal_size - 1;
    }

    memcpy(g_inbuf, src, sz);
    GSPGPU_FlushDataCache(g_inbuf, sz);

    Result ret = mvdstdProcessVideoFrame(g_inbuf, sz, 0, NULL);
    if (!MVD_CHECKNALUPROC_SUCCESS(ret))
        return;
    if (ret == MVD_STATUS_PARAMSET || ret == MVD_STATUS_INCOMPLETEPROCESSING)
        return;

    u8 *fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);
    g_mvdcfg.physaddr_outdata0 = osConvertVirtToPhys(fb);
    mvdstdRenderVideoFrame(&g_mvdcfg, true);
    g_last_frame_ms = osGetTime();
}

void video_feed_nal(const uint8_t *data, uint32_t length) {
    if (!data || length < 4)
        return;
    if (!ensure_mvd())
        return;

    const u8 *end = data + length;
    int sc0 = 0;
    const u8 *start = find_start_code(data, end, &sc0);
    if (!start) {
        /* treat whole buffer as one NAL with forced start code */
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
        int sc1 = 0;
        const u8 *next = find_start_code(start + sc0, end, &sc1);
        const u8 *nal_end = next ? next : end;
        size_t nal_size = (size_t)(nal_end - start);
        process_one_nal(start, nal_size);
        if (!next)
            break;
        start = next;
        sc0 = sc1;
    }
}

void video_present(void) {
    /* MVD already wrote the framebuffer when a frame completed. */
    (void)g_mode;
}

/* True while decoded frames are arriving (top screen belongs to MVD). */
bool video_active(void) {
    return g_last_frame_ms != 0 && (osGetTime() - g_last_frame_ms) < 1500;
}
