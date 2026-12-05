#pragma once
#include <stdint.h>

#ifdef AK_BOARD_AV100
typedef struct {
    char host[64], client_id[128], username[64], password[64], topic[160];
    uint16_t port, keepalive;
} aic_mqtt_cfg_t;

/* Returns -1 with ENOENT only when the file is absent. */
int aic_mqtt_load(const char *path, aic_mqtt_cfg_t *cfg);
int aic_mqtt_start(const aic_mqtt_cfg_t *cfg); /* -1 connect, -2 subscribe */
void aic_mqtt_wipe(aic_mqtt_cfg_t *cfg);
#endif
