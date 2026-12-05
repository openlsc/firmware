#pragma once
/* OSLINK: the link to the AIC8800 supervisor of the LSC 3225730 (AK3918AV100 battery camera), see
 * docs/av100/oslink.md. Netlink protocol 30 (aic8800_netdrv); frame 0x68 | u16 LE (len + 5) | cmd | 0 | data.
 *
 * The AIC resets the SoC about 5 s after the last 0xb0 heartbeat, so osl_start() starts a heartbeat thread (one 0xb0
 * per second) before anything else may block, and it runs until the process ends. Network events (0x51 EVENT_NET,
 * 0x54 EVENT_NET_EX) are kept for osl_wait_net(). Nothing here logs a frame that can carry a credential: the Wi-Fi
 * connect request is never printed, received frames are only counted. AV100 build only. */
#include <stddef.h>
#include <stdint.h>

#define OSL_WAKE_POWER_OFF  0x01
#define OSL_WAKE_POWER_ON   0x02
#define OSL_WAKE_RESET      0x06
#define OSL_WAKE_WIFI       0x21
#define OSL_WAKE_TIMER      0x92  /* deep-sleep timer (300 s after a non-timer wake, then 900 s) */
#define OSL_WAKE_PIR        0x93  /* deep-sleep PIR */
#define OSL_WAKE_LINK_LOST  0x11  /* the AIC lost Wi-Fi while in MQTT standby (AIC 0x0800ff2c -> event 5) */
#define OSL_WAKE_PIR_STBY   0x81  /* PIR while in MQTT standby (the AIC kept running) */

/* Someone in front of the camera: the deep-sleep PIR wake and stock's work wakes (0x81 PIR, 0x82, 0x85 ring, 0x86),
 * which stock handles on the PIR branch (docs/av100/oslink.md). Only 0x93 counted until 2026-12-04, so
 * a standby PIR wake opened no motion window and the night light stayed dark in a pitch-black scene. */
static inline int osl_wake_pir(int w)
{
    return w == OSL_WAKE_PIR || w == OSL_WAKE_PIR_STBY || w == 0x82 || w == 0x85 || w == 0x86;
}

typedef struct {
    int state;       /* bat_state as the AIC reports it (3 and 5 seen; meaning not mapped yet) */
    int percent_x100;/* 8878 = 88.78 % */
    int mv;          /* battery voltage */
    int ma;          /* battery current as reported (unsigned; meaning not mapped yet) */
    int rssi;        /* dBm */
} osl_data_t;

typedef struct { uint8_t ip[4], mask[4], gw[4], dns[4]; } osl_net_t;

/* Opens the link and starts the heartbeat and receive threads. 0, or -1 (one log line). */
int  osl_start(void);
/* One request/reply exchange: sends cmd with data, waits up to timeout_ms for a frame with command reply_cmd (or, with
 * reply_cmd 0x80, the ACK of cmd) and copies its data (after the 5-byte header) to out. Returns the data length, or
 * -1 on a timeout or send error. Serialised: one request at a time. */
int  osl_request(uint8_t cmd, const void *data, size_t len, uint8_t reply_cmd, uint8_t *out, size_t cap,
                 int timeout_ms);
/* Sends cmd with data and waits for nothing (the stock mo_oslink_cmd_send for "set event" 0x30). 0, or -1 when the
 * link is not open or the send failed. */
int  osl_send(uint8_t cmd, const void *data, size_t len);
/* Wake reason (OSL_WAKE_*; 0 after a SoC reboot or a power loss), -1 when the AIC did not answer. */
int  osl_wake_reason(void);
int  osl_get_data(osl_data_t *d);
/* Sends the Wi-Fi connect (0x60). The address comes later as a network event (osl_wait_net). */
int  osl_wifi_connect(const char *ssid, const char *pass);
/* 1 and *res when the AIC answered the last osl_wifi_connect() (ACK [0x60, i32]: 0 = associated; the AIC's connect
 * routine scans, then wlan_start_sta with a 25 s limit), else 0. */
int  osl_wifi_connect_result(int *res);
/* 0x10 CMD_ACTION_REBOOT, no payload: the AIC reboots at once (no ACK) and takes the host's power with it; the next
 * boot reads wake 0x0000. Static RE of the AIC image (2026-12-04): no flash write, settings kept. The cure for a Wi-Fi
 * that stays dead after a wake 0x11 ("link lost in standby"), which only a power cycle fixed before. */
int  osl_aic_reboot(void);
/* Waits up to timeout_ms for a network event newer than the last osl_wifi_connect(). 0 and *n, or -1. */
int  osl_wait_net(osl_net_t *n, int timeout_ms);
/* Deep sleep (0x18, the stock 300 s + state string; the AIC ignores the seconds). The SoC is off within ~3 s. */
int  osl_deep_sleep(void);
#ifdef AK_BOARD_AV100
int osl_aic_mqtt_connect(const char *host, uint16_t port, const char *client_id,
                         const char *username, const char *password, uint16_t keepalive);
int osl_aic_mqtt_subscribe(const char *topic);
int osl_aic_mqtt_disconnect(void);   /* 0x71: ends the AIC's own MQTT session */
int osl_mqtt_standby(void);
#endif
/* The AIC's clock (it survives deep sleep and SoC reboots, not a power loss). GET_TIME 0x23: Unix seconds, 0 or a
 * small number while unset. SET_TIME 0x33: seconds and the stock "time offset" (time zone, seconds); acknowledged.
 * 0, or -1 when the AIC did not answer. */
int  osl_get_time(uint32_t *epoch);
int  osl_set_time(uint32_t epoch, uint32_t offset_s);
/* Counters for the control port: "tx=N rx=N hb=N hbfail=N net=N". */
void osl_stats(char *out, size_t cap);
