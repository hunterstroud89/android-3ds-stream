#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static void ensure_dir(void) {
    mkdir("/3ds", 0777);
    mkdir("/3ds/android-3ds-stream", 0777);
}

void config_load(app_state_t *st) {
    memset(st, 0, sizeof(*st));
    strncpy(st->host, DEFAULT_HOST, sizeof(st->host) - 1);
    st->port = DEFAULT_PORT;
    st->mode = UI_MODE_FIT;
    st->sound_on = true;
    st->touchpad = false;
    st->abxy_xbox = false;
    st->swap_triggers = true;
    st->update_progress = -1;
    strncpy(st->status, "offline", sizeof(st->status) - 1);

    FILE *f = fopen(CONFIG_PATH, "r");
    if (!f)
        return;

    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char key[64], val[64];
        if (sscanf(line, "%63[^=]=%63s", key, val) != 2)
            continue;
        if (strcmp(key, "host") == 0)
            strncpy(st->host, val, sizeof(st->host) - 1);
        else if (strcmp(key, "port") == 0)
            st->port = (uint16_t)atoi(val);
        else if (strcmp(key, "mode") == 0)
            st->mode = (ui_video_mode_t)atoi(val);
        else if (strcmp(key, "sound") == 0)
            st->sound_on = atoi(val) != 0;
        else if (strcmp(key, "touchpad") == 0)
            st->touchpad = atoi(val) != 0;
        else if (strcmp(key, "abxy_xbox") == 0)
            st->abxy_xbox = atoi(val) != 0;
        else if (strcmp(key, "swap_triggers") == 0)
            st->swap_triggers = atoi(val) != 0;
    }
    fclose(f);
}

void config_save(const app_state_t *st) {
    ensure_dir();
    FILE *f = fopen(CONFIG_PATH, "w");
    if (!f)
        return;
    fprintf(f, "host=%s\n", st->host);
    fprintf(f, "port=%u\n", (unsigned)st->port);
    fprintf(f, "mode=%d\n", (int)st->mode);
    fprintf(f, "sound=%d\n", st->sound_on ? 1 : 0);
    fprintf(f, "touchpad=%d\n", st->touchpad ? 1 : 0);
    fprintf(f, "abxy_xbox=%d\n", st->abxy_xbox ? 1 : 0);
    fprintf(f, "swap_triggers=%d\n", st->swap_triggers ? 1 : 0);
    fclose(f);
}
