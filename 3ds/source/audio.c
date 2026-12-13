#include "app.h"

#include <stdio.h>
#include <string.h>

/* v0.1.9: the tablet's audio is mono, so the bridge now sends 32728 Hz s16le
 * MONO (2048 frames = 4096 bytes per packet, 16 packets/s) instead of a
 * duplicated stereo stream - half the audio bandwidth (~523 kbps saved).
 * The mono channel is mixed equally into both 3DS speakers. */
#define AUDIO_CHANNELS   1
#define AUDIO_BUF_SAMPLES 2048
#define AUDIO_BUF_BYTES  (AUDIO_BUF_SAMPLES * AUDIO_CHANNELS * sizeof(s16))
#define AUDIO_NUM_BUFS   3

static bool g_inited = false;
static bool g_enabled = true;
static ndspWaveBuf g_wavebufs[AUDIO_NUM_BUFS];
static s16 *g_audio_data[AUDIO_NUM_BUFS];
static int g_next = 0;
static Result g_init_rc = -99; /* -99 = audio_init() never ran */

bool audio_is_ready(void) { return g_inited; }
Result audio_init_result(void) { return g_init_rc; }

bool audio_dspfirm_present(void) {
    FILE *f = fopen("sdmc:/3ds/dspfirm.cdc", "rb");
    if (!f)
        return false;
    fclose(f);
    return true;
}

static Result audio_init_inner(void);

Result audio_init(void) {
    if (g_inited)
        return 0;
    g_init_rc = audio_init_inner();
    return g_init_rc;
}

static Result audio_init_inner(void) {
    Result ret = ndspInit();
    if (R_FAILED(ret))
        return ret; /* typically missing /3ds/dspfirm.cdc */

    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspChnReset(0);
    ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
    ndspChnSetRate(0, (float)A3DS_DSP_RATE);
    ndspChnSetFormat(0, NDSP_FORMAT_MONO_PCM16);

    float mix[12];
    memset(mix, 0, sizeof(mix));
    mix[0] = 1.0f; /* front left  */
    mix[1] = 1.0f; /* front right: mono plays equally out of both speakers */
    ndspChnSetMix(0, mix);

    for (int i = 0; i < AUDIO_NUM_BUFS; i++) {
        g_audio_data[i] = (s16 *)linearAlloc(AUDIO_BUF_BYTES);
        if (!g_audio_data[i]) {
            for (int j = 0; j < i; j++) {
                linearFree(g_audio_data[j]);
                g_audio_data[j] = NULL;
            }
            ndspExit();
            return -1;
        }
        memset(g_audio_data[i], 0, AUDIO_BUF_BYTES);
        memset(&g_wavebufs[i], 0, sizeof(ndspWaveBuf));
        g_wavebufs[i].data_vaddr = g_audio_data[i];
        g_wavebufs[i].nsamples = AUDIO_BUF_SAMPLES;
        g_wavebufs[i].status = NDSP_WBUF_DONE;
        GSPGPU_FlushDataCache(g_audio_data[i], AUDIO_BUF_BYTES);
    }

    g_inited = true;
    return 0;
}

void audio_exit(void) {
    if (!g_inited)
        return;
    ndspChnWaveBufClear(0);
    for (int i = 0; i < AUDIO_NUM_BUFS; i++) {
        if (g_audio_data[i]) {
            linearFree(g_audio_data[i]);
            g_audio_data[i] = NULL;
        }
    }
    ndspExit();
    g_inited = false;
}

void audio_set_enabled(bool on) {
    g_enabled = on;
    if (!on && g_inited)
        ndspChnWaveBufClear(0);
}

void audio_feed_pcm(const int16_t *samples, uint32_t nbytes) {
    if (!g_inited || !g_enabled || !samples || nbytes == 0)
        return;

    ndspWaveBuf *wb = &g_wavebufs[g_next];
    if (wb->status != NDSP_WBUF_DONE)
        return;

    uint32_t copy = nbytes;
    if (copy > AUDIO_BUF_BYTES)
        copy = AUDIO_BUF_BYTES;
    memset(g_audio_data[g_next], 0, AUDIO_BUF_BYTES);
    memcpy(g_audio_data[g_next], samples, copy);
    wb->nsamples = copy / (AUDIO_CHANNELS * sizeof(s16));
    GSPGPU_FlushDataCache(g_audio_data[g_next], AUDIO_BUF_BYTES);
    ndspChnWaveBufAdd(0, wb);
    g_next = (g_next + 1) % AUDIO_NUM_BUFS;
}
