#include "power.h"

#define POWER_POLL_MS 2000

static bool g_ptmu_ok = false;
static power_state_t g_state;
static u64 g_last_poll_ms = 0;
static bool g_polled = false;

static const int k_level_pct[6] = {0, 5, 20, 50, 75, 100};

Result power_init(void) {
    Result r = ptmuInit();
    g_ptmu_ok = R_SUCCEEDED(r);
    g_state.valid = false;
    g_polled = false;
    return r;
}

void power_exit(void) {
    if (g_ptmu_ok)
        ptmuExit();
    g_ptmu_ok = false;
    g_state.valid = false;
}

void power_poll(void) {
    if (!g_ptmu_ok)
        return;
    u64 now = osGetTime();
    if (g_polled && now - g_last_poll_ms < POWER_POLL_MS)
        return;
    g_polled = true;
    g_last_poll_ms = now;

    u8 level = 0, charge = 0;
    bool adapter = false;
    Result r1 = PTMU_GetBatteryLevel(&level);
    Result r2 = PTMU_GetBatteryChargeState(&charge);
    if (R_FAILED(r1) || R_FAILED(r2)) {
        g_state.valid = false;
        return;
    }
    if (R_FAILED(PTMU_GetAdapterState(&adapter)))
        adapter = charge != 0;
    if (level > 5)
        level = 5;
    g_state.valid = true;
    g_state.level = level;
    g_state.percent = k_level_pct[level];
    g_state.charging = charge != 0;
    g_state.adapter = adapter;
}

power_state_t power_get(void) {
    return g_state;
}
