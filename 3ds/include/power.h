#ifndef A3DS_POWER_H
#define A3DS_POWER_H

#include <3ds.h>
#include <stdbool.h>

/* Real 3DS battery state from the PTM user service (ptmu). */
typedef struct {
    bool valid;     /* ptmu is up and the last poll succeeded */
    int level;      /* 0..5 bars: 0 empty, 1 ~5%, 2 ~20%, 3 ~50%, 4 ~75%, 5 ~100% */
    int percent;    /* nominal percent for the level */
    bool charging;
    bool adapter;   /* charger plugged in */
} power_state_t;

Result power_init(void);  /* failure is non-fatal: the UI shows "--" */
void power_exit(void);
void power_poll(void);    /* cheap: only talks to ptmu every ~2 s */
power_state_t power_get(void);

#endif
