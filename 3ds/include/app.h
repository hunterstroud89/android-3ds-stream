#ifndef A3DS_APP_H
#define A3DS_APP_H

#include <3ds.h>
#include <stdbool.h>
#include <stdint.h>

#include "version.h"
#include "protocol.h"

typedef enum {
    UI_MODE_FIT = 0,
    UI_MODE_FILL = 1,
    UI_MODE_WIDE = 2
} ui_video_mode_t;

typedef struct {
    char host[64];
    uint16_t port;
    ui_video_mode_t mode;
    bool sound_on;
    bool touchpad;      /* a finger that started on the touch pad is driving the tablet (runtime only) */
    bool abxy_xbox;
    bool swap_triggers; /* L/R act as L2/R2 triggers, ZL/ZR as L1/R1 bumpers (default on) */
    bool connected;
    bool connecting; /* a net_connect() is in flight */
    float fps;
    uint32_t bitrate_bps;
    bool audio_active;
    char status[64];
    bool update_available;
    char update_tag[32];
    char update_url[256];
    int update_progress; /* 0-100, -1 idle */
    bool offer_update;
    bool checking_update; /* background update check in flight */
    bool quit;
} app_state_t;

extern bool g_irrst_ok; /* set by main when irrstInit succeeded */
extern bool g_mvd_failed_reported;

/* config.c */
void config_load(app_state_t *st);
void config_save(const app_state_t *st);

/* net.c */
Result net_init(void);
void net_exit(void);
Result net_connect(const char *host, uint16_t port);
void net_disconnect(void);
bool net_is_connected(void);
/* Sends a LOG packet (shown as [3DS] ... in journalctl -u a3ds-bridge). No-op when offline. */
void net_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
Result net_send_packet(uint16_t type, const void *payload, uint32_t length);
/* Non-blocking poll; returns 1 if a full packet was read into type/payload. */
/* Drain everything the socket has (bounded); call once per frame. */
int net_pump(void);
void net_rcvbuf_info(int *set_rc, int *value); /* SO_RCVBUF setsockopt rc + read-back */
/* receive-thread stats: peak ring fill (bytes), ring-full waits, New 3DS core 2 used */
void net_rx_info(u32 *peak, u32 *full_waits, int *core2);
int net_poll_packet(uint16_t *type, uint8_t *payload, uint32_t cap, uint32_t *out_len);

/* video.c */
Result video_init(void);
void video_exit(void);
void video_set_mode(ui_video_mode_t mode);
void video_feed_nal(const uint8_t *data, uint32_t length);
void video_present(void);
void video_update_screen(void); /* top screen wide on/off; call before drawing */
void video_reset(void);         /* forget the current picture (reconnect/disconnect) */
void video_log_state(void);
void video_stats_tick(void);

/* audio.c */
Result audio_init(void);
void audio_exit(void);
void audio_set_enabled(bool on);
void audio_feed_pcm(const int16_t *samples, uint32_t nbytes);
bool audio_is_ready(void);
Result audio_init_result(void);   /* exact ndspInit()/init rc from audio_init() */
bool audio_dspfirm_present(void); /* sdmc:/3ds/dspfirm.cdc exists */

/* input.c */
void input_poll_and_send(app_state_t *st);

/* ui.c — software-rendered, see gfx2d.h */
void ui_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
bool video_active(void);
bool video_parse_sps(const uint8_t *nal, size_t len, uint32_t *w, uint32_t *h);
void ui_init(void);
void ui_draw(app_state_t *st);
int ui_handle_touch(app_state_t *st, touchPosition touch, bool pressed);
/* Touch pad: map a bottom-screen touch inside the pad to 0..319 x 0..239 (clamped). */
void ui_pad_map(touchPosition in, uint16_t *x, uint16_t *y);
/* Call every frame a finger is down (keeps the idle dim away while dragging). */
void ui_touch_activity(void);
/* Small translucent "LIVE" pill in the top-left of the top screen, composited
 * onto the RGB565 video framebuffer (fbw = 240, fbh = 400 or 800 wide). */
void ui_live_badge_rgb565(u16 *fb, int fbw, int fbh);
/* Menu page state (opened only by tapping the top-left Menu pill - touch only) */
bool ui_menu_is_open(void);
void ui_menu_set(bool open);
/* Returns UI action codes */
enum {
    UI_ACT_NONE = 0,
    UI_ACT_MODE_FIT,      /* menu: Video mode segments */
    UI_ACT_MODE_FILL,
    UI_ACT_MODE_WIDE,
    UI_ACT_SOUND,
    UI_ACT_PAD,           /* finger went down on the touch pad: drive the tablet */
    UI_ACT_ABXY,
    UI_ACT_RECONNECT,
    UI_ACT_DISCONNECT,
    UI_ACT_MENU,          /* Menu pill tapped */
    UI_ACT_MENU_CLOSE,    /* Resume (menu) */
    UI_ACT_TRIGGERS,      /* L/R <-> ZL/ZR toggle (menu) */
    UI_ACT_EXIT,
    UI_ACT_INSTALL_UPDATE,
    UI_ACT_UPDATE,         /* "Check for Updates" (menu) */
    UI_ACT_DISMISS_UPDATE  /* "Later" (menu) */
};

/* updater.c — uses shared soc; libcurl + mbedTLS */
typedef struct {
    bool ok;
    bool newer;
    char tag[32];
    char cia_url[256];
    char error[96];
} update_info_t;

Result updater_check(update_info_t *out);
Result updater_download_and_install(const char *cia_url, int *progress_out);

#endif
