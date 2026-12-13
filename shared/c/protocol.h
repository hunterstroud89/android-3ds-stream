/* Android 3DS Stream wire protocol (shared by 3DS client + host tests). */
#ifndef A3DS_PROTOCOL_H
#define A3DS_PROTOCOL_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define A3DS_MAGIC          0x53443341u /* 'A3DS' LE */
#define A3DS_HEADER_SIZE    12
#define A3DS_MAX_PAYLOAD    (1024u * 1024u)
#define A3DS_INPUT_SIZE     32
#define A3DS_TOUCH_SIZE     16
#define A3DS_CONTROL_SIZE   8
#define A3DS_TELEMETRY_SIZE 32
#define A3DS_DSP_RATE       32728
#define A3DS_APP_VERSION    "0.1.9"
#define A3DS_GH_OWNER       "hunterstroud89"
#define A3DS_GH_REPO        "android-3ds-stream"
#define A3DS_CIA_ASSET      "android-3ds-stream.cia"

enum a3ds_packet_type {
    A3DS_PKT_VIDEO     = 1,
    A3DS_PKT_AUDIO     = 2,
    A3DS_PKT_INPUT     = 3,
    A3DS_PKT_TOUCH     = 4,
    A3DS_PKT_CONTROL   = 5,
    A3DS_PKT_TELEMETRY = 6,
    A3DS_PKT_HELLO     = 7,
    A3DS_PKT_LOG       = 8
};

enum a3ds_video_mode {
    A3DS_MODE_FIT  = 0,
    A3DS_MODE_FILL = 1,
    A3DS_MODE_WIDE = 2
};

enum a3ds_ctrl_op {
    A3DS_CTRL_SET_MODE     = 0,
    A3DS_CTRL_MUTE         = 1,
    A3DS_CTRL_REQ_TELEMETRY = 2,
    A3DS_CTRL_SET_BITRATE  = 3
};

enum a3ds_touch_action {
    A3DS_TOUCH_UP   = 0,
    A3DS_TOUCH_DOWN = 1,
    A3DS_TOUCH_MOVE = 2
};

#pragma pack(push, 1)
typedef struct {
    uint32_t magic;
    uint16_t type;
    uint16_t flags;
    uint32_t length;
} a3ds_header_t;

typedef struct {
    uint32_t keys;
    int16_t  circle_x;
    int16_t  circle_y;
    int16_t  cstick_x;
    int16_t  cstick_y;
    uint16_t touch_x;
    uint16_t touch_y;
    uint8_t  touch_active;
    uint8_t  abxy_xbox;   /* 0=Nintendo, 1=Xbox swap */
    uint8_t  touchpad;
    uint8_t  reserved0;
    uint32_t seq;
    uint64_t reserved1;
} a3ds_input_t;

typedef struct {
    uint8_t  action;
    uint8_t  reserved;
    uint16_t x;
    uint16_t y;
    uint16_t pressure;
    uint16_t screen_w;
    uint16_t screen_h;
    uint32_t reserved2;
} a3ds_touch_t;

typedef struct {
    uint8_t  opcode;
    uint8_t  arg0;
    uint16_t arg1;
    uint32_t arg2;
} a3ds_control_t;

typedef struct {
    uint32_t fps_x100;
    uint32_t bitrate_bps;
    uint32_t audio_hz;
    uint16_t width;
    uint16_t height;
    uint8_t  connected;
    uint8_t  audio_active;
    uint8_t  reserved[14];
} a3ds_telemetry_t;
#pragma pack(pop)

static inline void a3ds_write_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
}

static inline void a3ds_write_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}

static inline uint16_t a3ds_read_u16_le(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static inline uint32_t a3ds_read_u32_le(const uint8_t *p) {
    return (uint32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}

/* Pack header into 12 bytes. Returns A3DS_HEADER_SIZE or 0 on error. */
static inline size_t a3ds_pack_header(uint8_t *out, uint16_t type,
                                      uint16_t flags, uint32_t length) {
    if (!out || length > A3DS_MAX_PAYLOAD)
        return 0;
    a3ds_write_u32_le(out + 0, A3DS_MAGIC);
    a3ds_write_u16_le(out + 4, type);
    a3ds_write_u16_le(out + 6, flags);
    a3ds_write_u32_le(out + 8, length);
    return A3DS_HEADER_SIZE;
}

/* Unpack header. Returns 1 on success, 0 on bad magic/length. */
static inline int a3ds_unpack_header(const uint8_t *in, a3ds_header_t *out) {
    uint32_t magic;
    if (!in || !out)
        return 0;
    magic = a3ds_read_u32_le(in + 0);
    if (magic != A3DS_MAGIC)
        return 0;
    out->magic  = magic;
    out->type   = a3ds_read_u16_le(in + 4);
    out->flags  = a3ds_read_u16_le(in + 6);
    out->length = a3ds_read_u32_le(in + 8);
    if (out->length > A3DS_MAX_PAYLOAD)
        return 0;
    return 1;
}

/* Pack full frame (header + payload) into out. out_cap must be large enough. */
static inline size_t a3ds_pack_frame(uint8_t *out, size_t out_cap,
                                     uint16_t type, uint16_t flags,
                                     const void *payload, uint32_t length) {
    size_t total = A3DS_HEADER_SIZE + (size_t)length;
    if (!out || total > out_cap)
        return 0;
    if (!a3ds_pack_header(out, type, flags, length))
        return 0;
    if (length && payload)
        memcpy(out + A3DS_HEADER_SIZE, payload, length);
    return total;
}

/*
 * Compare dotted semver strings (major.minor.patch), ignoring optional leading 'v'.
 * Returns <0 if a<b, 0 if equal, >0 if a>b. Non-numeric tails are ignored.
 */
static inline int a3ds_semver_cmp(const char *a, const char *b) {
    int ai[3] = {0, 0, 0};
    int bi[3] = {0, 0, 0};
    int i, n, v;
    const char *p;

    if (!a) a = "0";
    if (!b) b = "0";
    if (a[0] == 'v' || a[0] == 'V') a++;
    if (b[0] == 'v' || b[0] == 'V') b++;

    p = a;
    for (i = 0; i < 3; i++) {
        n = 0; v = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10 + (*p - '0');
            p++;
            n = 1;
        }
        if (n) ai[i] = v;
        if (*p == '.') p++;
        else break;
    }
    p = b;
    for (i = 0; i < 3; i++) {
        n = 0; v = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10 + (*p - '0');
            p++;
            n = 1;
        }
        if (n) bi[i] = v;
        if (*p == '.') p++;
        else break;
    }
    for (i = 0; i < 3; i++) {
        if (ai[i] < bi[i]) return -1;
        if (ai[i] > bi[i]) return 1;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* A3DS_PROTOCOL_H */
