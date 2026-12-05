/* Host test of firmware/core/power_logic.c. */
#include <stdio.h>
#include <stdlib.h>

#include "power_logic.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void sleep_plan(void)
{
    int r;
    /* Not ready yet: no decision. */
    CHECK(power_sleep_plan(NULL, 1, 1, &r) == 0 && r == 0);
    /* A normal boot: sleep, no AIC reboot. */
    CHECK(power_sleep_plan("ready", 0, 1, &r) == 1 && r == 0);
    CHECK(power_sleep_plan("off", 0, 1, &r) == 1 && r == 0);
    /* No network: AIC reboot while allowed, then a plain (deep) sleep. */
    CHECK(power_sleep_plan("error:connect", 0, 1, &r) == 1 && r == 1);
    CHECK(power_sleep_plan("error:connect", 0, 0, &r) == 1 && r == 0);
    /* Other errors keep the camera awake to be fixed... */
    CHECK(power_sleep_plan("error:subscribe", 0, 1, &r) == 0 && r == 0);
    CHECK(power_sleep_plan("error:config", 0, 1, &r) == 0 && r == 0);
    /* ...except after a link-lost wake (2026-12-05: error:subscribe skipped the reboot, 7 hours awake). */
    CHECK(power_sleep_plan("error:subscribe", 1, 1, &r) == 1 && r == 1);
    CHECK(power_sleep_plan("ready", 1, 1, &r) == 1 && r == 1);
    CHECK(power_sleep_plan("error:subscribe", 1, 0, &r) == 0 && r == 0); /* limit reached: as before */
}

static void netwatch(void)
{
    netwatch_t w;
    const int64_t L = 180000;
    netwatch_init(&w, 0);
    /* Connecting at boot for a while is fine. */
    CHECK(netwatch_tick(&w, 1000, "connecting", 0, L) == 0);
    CHECK(netwatch_tick(&w, 20000, "connected", 0, L) == 0);
    /* Lost at 30 s: fires once, limit_ms after the last evidence. */
    CHECK(netwatch_tick(&w, 30000, "error:timeout", 0, L) == 0);
    CHECK(netwatch_tick(&w, 199000, "error:dns", 0, L) == 0);
    CHECK(netwatch_tick(&w, 200000, "error:dns", 0, L) == 1);
    CHECK(netwatch_tick(&w, 400000, "error:dns", 0, L) == 0);
    /* Back, then lost again: fires again. */
    CHECK(netwatch_tick(&w, 500000, "connected", 0, L) == 0);
    CHECK(netwatch_tick(&w, 680000, "error:dns", 0, L) == 1);
    /* A viewer is evidence of a network even with MQTT down. */
    netwatch_init(&w, 0);
    CHECK(netwatch_tick(&w, 170000, "error:dns", 1, L) == 0);
    CHECK(netwatch_tick(&w, 300000, "error:dns", 0, L) == 0);
    CHECK(netwatch_tick(&w, 350000, "error:dns", 0, L) == 1);
    /* MQTT not configured: never fires. */
    netwatch_init(&w, 0);
    CHECK(netwatch_tick(&w, 10000000, "off", 0, L) == 0);
}

int main(void)
{
    sleep_plan();
    netwatch();
    if (fails) return 1;
    printf("power_logic: all tests passed\n");
    return 0;
}
