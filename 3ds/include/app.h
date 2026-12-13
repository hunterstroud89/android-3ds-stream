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
    bool touchpad;
    bool abxy_xbox;
    bool connected;
    float fps;
    uint32_t bitrate_bps;
    bool audio_active;
    char status[64];
    /* Boot / subsystem diagnostics (shown on bottom screen; never crash). */
    char boot_log[192];
    bool soc_ok;
    bool audio_ok;
    bool mvd_ok;
    Result soc_rc;
    Result audio_rc;
    Result mvd_rc;
    bool update_available;
    char update_tag[32];
    char update_url[256];
    int update_progress; /* 0-100, -1 idle */
    bool offer_update;
    bool quit;
} app_state_t;

/* config.c */
void config_load(app_state_t *st);
void config_save(const app_state_t *st);

/* net.c */
Result net_init(void);
void net_exit(void);
Result net_connect(const char *host, uint16_t port);
void net_disconnect(void);
bool net_is_connected(void);
Result net_send_packet(uint16_t type, const void *payload, uint32_t length);
/* Non-blocking poll; returns 1 if a full packet was read into type/payload. */
int net_poll_packet(uint16_t *type, uint8_t *payload, uint32_t cap, uint32_t *out_len);

/* video.c — MVD is lazy-inited on first NAL; never fatal at boot. */
Result video_init(void);
void video_exit(void);
void video_set_mode(ui_video_mode_t mode);
bool video_mvd_ready(void);
Result video_mvd_result(void);
void video_feed_nal(const uint8_t *data, uint32_t length);
void video_present(void);

/* audio.c — ndspInit failure (missing dspfirm.cdc) is non-fatal. */
Result audio_init(void);
void audio_exit(void);
bool audio_ready(void);
void audio_set_enabled(bool on);
void audio_feed_pcm(const int16_t *samples, uint32_t nbytes);

/* input.c */
void input_poll_and_send(app_state_t *st);

/* ui.c */
void ui_init(void);
void ui_draw(app_state_t *st);
int ui_handle_touch(app_state_t *st, touchPosition touch, bool pressed);
/* Returns UI action codes */
enum {
    UI_ACT_NONE = 0,
    UI_ACT_MODE,
    UI_ACT_SOUND,
    UI_ACT_TOUCHPAD,
    UI_ACT_ABXY,
    UI_ACT_RECONNECT,
    UI_ACT_UPDATE,
    UI_ACT_EXIT,
    UI_ACT_INSTALL_UPDATE,
    UI_ACT_DISMISS_UPDATE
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
