/* See power.h. */
#include "power.h"
#include "rec.h"
#include "ptz.h"

#ifdef AK_BOARD_AV100
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <net/route.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "control.h"
#include "md.h"
#include "mqtt_svc.h"
#include "mqtt_ops.h"
#include "oslink.h"
#include "leds.h"
#include "aic_mqtt.h"
#include "audio_out.h"
#include "ota.h"
#include "timesync.h"
#include "cfg_file.h"
#include "power_logic.h"

#define POWER_CFG  "/etc/config/openlsc/power"
#define WIFI_CFG   "/etc/config/openlsc/wifi"
#define AIC_MQTT_CFG "/etc/config/openlsc/aic_mqtt"
#define AIC_RESET_CFG "/etc/config/openlsc/aic_reset"   /* n=<recovery reboots in a row> t=<epoch of the last> */

/* AIC recovery: a wake without a network ends in an AIC reboot (osl_aic_reboot) instead of a deep sleep, because the
 * AIC's Wi-Fi can stay dead across deep sleeps until its power goes (2026-12-03 and 12-04, after a wake 0x11). Two in
 * a row, then at most one an hour, so that a missing access point does not cost a boot every few minutes. A boot with
 * a network clears the count. */
#define AIC_RESET_IN_A_ROW 2
#define AIC_RESET_EVERY_S  3600
static int read_kv(const char *path, int private_only, void (*fn)(const char *k, const char *v, void *arg), void *arg);
static void aic_reset_kv(const char *k, const char *v, void *arg)
{
    long *nt = arg;
    if (!strcmp(k, "n")) nt[0] = atol(v);
    else if (!strcmp(k, "t")) nt[1] = atol(v);
}
static int aic_reset_allowed(long *n_out)
{
    long nt[2] = { 0, 0 };
    read_kv(AIC_RESET_CFG, 0, aic_reset_kv, nt);
    *n_out = nt[0];
    long now = (long)time(NULL);
    return nt[0] < AIC_RESET_IN_A_ROW || now - nt[1] >= AIC_RESET_EVERY_S || now < nt[1];
}
static void aic_reset_note(long n)
{
    char b[48];
    int len = snprintf(b, sizeof(b), "n=%ld\nt=%ld\n", n, (long)time(NULL));
    if (cfg_write_atomic(AIC_RESET_CFG, b, (size_t)len) < 0) printf("[power] %s not saved\n", AIC_RESET_CFG);
}
#define NET_IF     "iot0"
#define NET_WAIT_MS 40000
#define DATA_EVERY_S 30

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int  g_ok;             /* the AIC link is up */
static int  g_wake = -1;
static const char *g_state = "starting";
static const char *g_standby; /* NULL until network setup and config selection finish */
static osl_data_t g_data;
static int  g_have_data;
static int  g_autosleep = 1, g_awake_s = 600, g_event_s = 60;
static int64_t g_hold_until_ms;  /* the camera may sleep from then on */
static int  g_sleep_now;
static int  g_policy_started;

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void set_state(const char *s)
{
    pthread_mutex_lock(&g_lock);
    g_state = s;
    pthread_mutex_unlock(&g_lock);
    printf("[power] state %s\n", s);
}

static void hold_for_ms(int64_t ms)
{
    pthread_mutex_lock(&g_lock);
    int64_t t = now_ms() + ms;
    if (t > g_hold_until_ms) g_hold_until_ms = t;
    pthread_mutex_unlock(&g_lock);
}

static const char *wake_name(int w, char *buf, size_t cap)
{
    switch (w) {
    case OSL_WAKE_TIMER:    return "timer";
    case OSL_WAKE_PIR:      return "pir";
    case OSL_WAKE_PIR_STBY: return "pir_standby";
    case OSL_WAKE_LINK_LOST: return "link_lost";
    case OSL_WAKE_POWER_ON: return "power_on";
    case OSL_WAKE_WIFI:     return "wifi";
    case 0:                 return "reboot";   /* SoC reboot or power loss (the RTC tells them apart) */
    case -1:                return "unknown";
    default: snprintf(buf, cap, "0x%02x", w); return buf;
    }
}

/* key=value file, at most 1 KB. Calls fn for every line. 0, or -1 when absent/unreadable. */
static int read_kv(const char *path, int private_only, void (*fn)(const char *k, const char *v, void *arg), void *arg)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    struct stat st;
    if (private_only && (fstat(fd, &st) != 0 || (st.st_mode & 077))) {
        printf("[power] %s is readable by others: ignored\n", path);
        close(fd);
        return -1;
    }
    char buf[1024];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = 0;
    char *save = NULL;
    for (char *l = strtok_r(buf, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        size_t ln = strlen(l);
        if (ln && l[ln - 1] == '\r') l[--ln] = 0;
        char *eq = strchr(l, '=');
        if (!eq) continue;
        *eq = 0;
        fn(l, eq + 1, arg);
    }
    memset(buf, 0, sizeof(buf));
    return 0;
}

static void cfg_kv(const char *k, const char *v, void *arg)
{
    (void)arg;
    int x = atoi(v);
    if (!strcmp(k, "autosleep")) g_autosleep = x ? 1 : 0;
    else if (!strcmp(k, "awake_s") && x >= 30 && x <= 86400) g_awake_s = x;
    else if (!strcmp(k, "event_s") && x >= 10 && x <= 3600) g_event_s = x;
}

typedef struct { char ssid[64], pass[64]; } wifi_t;
static void wifi_kv(const char *k, const char *v, void *arg)
{
    wifi_t *w = arg;
    if (!strcmp(k, "ssid")) snprintf(w->ssid, sizeof(w->ssid), "%s", v);
    else if (!strcmp(k, "pass")) snprintf(w->pass, sizeof(w->pass), "%s", v);
}

static int if_ioctl(int s, unsigned long req, const char *ifn, const uint8_t *addr4)
{
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    snprintf(r.ifr_name, sizeof(r.ifr_name), "%s", ifn);
    struct sockaddr_in *sa = (struct sockaddr_in *)&r.ifr_addr;
    sa->sin_family = AF_INET;
    memcpy(&sa->sin_addr, addr4, 4);
    return ioctl(s, req, &r);
}

/* iot0 address, netmask, up, MTU 1480 (stock), default route, resolv.conf: what stock app_boot does with ifconfig. */
static int net_apply(const osl_net_t *n)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    int rc = 0;
    if (if_ioctl(s, SIOCSIFADDR, NET_IF, n->ip) < 0) rc = -1;
    if (if_ioctl(s, SIOCSIFNETMASK, NET_IF, n->mask) < 0) rc = -1;
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    snprintf(r.ifr_name, sizeof(r.ifr_name), NET_IF);
    if (ioctl(s, SIOCGIFFLAGS, &r) == 0) {
        r.ifr_flags |= IFF_UP | IFF_RUNNING;
        if (ioctl(s, SIOCSIFFLAGS, &r) < 0) rc = -1;
    }
    memset(&r, 0, sizeof(r));
    snprintf(r.ifr_name, sizeof(r.ifr_name), NET_IF);
    r.ifr_mtu = 1480;
    (void)ioctl(s, SIOCSIFMTU, &r);
    struct rtentry rt;
    memset(&rt, 0, sizeof(rt));
    ((struct sockaddr_in *)&rt.rt_dst)->sin_family = AF_INET;
    ((struct sockaddr_in *)&rt.rt_genmask)->sin_family = AF_INET;
    struct sockaddr_in *gw = (struct sockaddr_in *)&rt.rt_gateway;
    gw->sin_family = AF_INET;
    memcpy(&gw->sin_addr, n->gw, 4);
    rt.rt_flags = RTF_UP | RTF_GATEWAY;
    rt.rt_dev = (char *)NET_IF;
    if (ioctl(s, SIOCADDRT, &rt) < 0 && errno != EEXIST) rc = -1;
    close(s);
    FILE *f = fopen("/etc/resolv.conf", "w");
    if (f) {
        fprintf(f, "nameserver %u.%u.%u.%u\n", n->dns[0], n->dns[1], n->dns[2], n->dns[3]);
        fclose(f);
    }
    printf("[power] %s %u.%u.%u.%u/%u.%u.%u.%u gw %u.%u.%u.%u%s\n", NET_IF, n->ip[0], n->ip[1], n->ip[2], n->ip[3],
           n->mask[0], n->mask[1], n->mask[2], n->mask[3], n->gw[0], n->gw[1], n->gw[2], n->gw[3], rc ? " (some steps failed)" : "");
    return rc;
}

static void refresh_data(void)
{
    osl_data_t d;
    if (osl_get_data(&d) == 0) {
        pthread_mutex_lock(&g_lock);
        g_data = d;
        g_have_data = 1;
        pthread_mutex_unlock(&g_lock);
    }
}

static void setup_standby(int network_ok)
{
    aic_mqtt_cfg_t cfg;
    const char *status;
    if (aic_mqtt_load(AIC_MQTT_CFG, &cfg) != 0)
        status = errno == ENOENT ? "off" : "error:config";
    else {
        int rc = network_ok ? aic_mqtt_start(&cfg) : -1;
        status = rc == 0 ? "ready" : rc == -1 ? "error:connect" : "error:subscribe";
    }
    aic_mqtt_wipe(&cfg);
    pthread_mutex_lock(&g_lock);
    g_state = network_ok ? "online" : "no_network";
    g_standby = status;
    pthread_mutex_unlock(&g_lock);
    printf("[power] standby %s\n", status);
    if (network_ok && access(AIC_RESET_CFG, F_OK) == 0) {
        printf("[power] network back after an AIC recovery reboot\n");
        unlink(AIC_RESET_CFG);
    }
}

/* Wi-Fi: connect, wait for the address event, retry once. */
static void *net_thread(void *arg)
{
    (void)arg;
    wifi_t w;
    memset(&w, 0, sizeof(w));
    if (read_kv(WIFI_CFG, 1, wifi_kv, &w) != 0 || !w.ssid[0]) {
        printf("[power] no Wi-Fi settings in %s\n", WIFI_CFG);
        setup_standby(0);
        return NULL;
    }
    set_state("connecting");
    int64_t t0 = now_ms();
    for (int attempt = 0; attempt < 2; attempt++) {
        if (osl_wifi_connect(w.ssid, w.pass) != 0) { printf("[power] Wi-Fi connect request failed\n"); continue; }
        osl_net_t n;
        int got = osl_wait_net(&n, NET_WAIT_MS) == 0, res = 0;
        /* A good connect brings the address before its ACK, so only a failed attempt is reported (-11: no AP). */
        if (osl_wifi_connect_result(&res)) printf("[power] Wi-Fi connect answered %d (attempt %d)\n", res, attempt + 1);
        else if (!got) printf("[power] Wi-Fi connect not answered (attempt %d)\n", attempt + 1);
        if (got) {
            memset(&w, 0, sizeof(w));
            int network_ok = net_apply(&n) == 0;
            setup_standby(network_ok);
            printf("[power] network up %.1f s after the connect\n", (now_ms() - t0) / 1000.0);
            if (network_ok) timesync_network();
            return NULL;
        }
        printf("[power] no address within %d s (attempt %d)\n", NET_WAIT_MS / 1000, attempt + 1);
    }
    memset(&w, 0, sizeof(w));
    setup_standby(0);
    return NULL;
}

int power_init(void)
{
    read_kv(POWER_CFG, 0, cfg_kv, NULL);
    if (osl_start() != 0) return -1;
    g_ok = 1;
    timesync_ops.aic_get = osl_get_time;
    timesync_ops.aic_set = osl_set_time;
    timesync_boot();              /* the AIC kept the time through the sleep: no network needed */
    int w = osl_wake_reason();
    refresh_data();
    char b[8];
    pthread_mutex_lock(&g_lock);
    g_wake = w;
    pthread_mutex_unlock(&g_lock);
    printf("[power] wake %s, battery %d.%02d %% %d mV state %d, autosleep %d, awake %d s, event %d s\n",
           wake_name(w, b, sizeof(b)), g_data.percent_x100 / 100, g_data.percent_x100 % 100, g_data.mv, g_data.state,
           g_autosleep, g_awake_s, g_event_s);
    hold_for_ms((int64_t)(osl_wake_pir(w) ? g_event_s : w == OSL_WAKE_TIMER ? 0 : g_awake_s) * 1000);
    pthread_t t;
    if (pthread_create(&t, NULL, net_thread, NULL) == 0) pthread_detach(t);
    else setup_standby(0);
    return 0;
}

int power_wake(void)
{
    pthread_mutex_lock(&g_lock);
    int w = g_wake;
    pthread_mutex_unlock(&g_lock);
    return w;
}

static int online(void)
{
    pthread_mutex_lock(&g_lock);
    int on = !strcmp(g_state, "online");
    pthread_mutex_unlock(&g_lock);
    return on;
}

static int network_settled(void)
{
    pthread_mutex_lock(&g_lock);
    int done = !strcmp(g_state, "online") || !strcmp(g_state, "no_network");
    pthread_mutex_unlock(&g_lock);
    return done;
}

/* True when the AIC itself has booted for this wake: deep-sleep wakes, power-on, and a restart. A wake from MQTT
 * standby (Wi-Fi, or anything else) leaves the AIC running. */
static int aic_fresh(int wake)
{
    return wake == OSL_WAKE_TIMER || wake == OSL_WAKE_PIR || wake == OSL_WAKE_POWER_ON || wake == 0;
}

/* True when stock app_boot is on this system (a run from the SD card on stock). It asks the AIC to start BLE at
 * every host boot, which spoils the next standby after a wake from standby (see go_to_sleep). The flashed image
 * has no app_boot: nothing starts BLE, and the AIC takes standby again after any wake. There the AIC reboot below
 * did harm: the AIC accepted the deep-sleep request and slept on its timer (300 or 900 s), unreachable over MQTT,
 * instead of rebooting 15 s later (seen 2026-12-03). */
#ifndef APP_BOOT_PATH
#define APP_BOOT_PATH "/bin/app_boot" /* the host test points it at a file of its own */
#endif
static int stock_app_boot(void) { return access(APP_BOOT_PATH, F_OK) == 0; }

#ifndef AIC_SETTLE_MS
#define AIC_SETTLE_MS 1500
#endif
static void aic_settle(void) { usleep(AIC_SETTLE_MS * 1000); }

/* sync() with a time limit: a damaged or hung SD card can block sync() for ever, and that must not keep the camera
 * awake until the battery is flat. The settings on flash were written with fsync already (cfg_write_atomic). */
static volatile int g_sync_done, g_sync_busy;
static void *sync_thread(void *arg) { (void)arg; sync(); g_sync_done = 1; g_sync_busy = 0; return NULL; }
static void bounded_sync(int ms)
{
    if (g_sync_busy) return; /* an earlier one still hangs */
    g_sync_busy = 1;
    g_sync_done = 0;
    pthread_t t;
    if (pthread_create(&t, NULL, sync_thread, NULL) != 0) { g_sync_busy = 0; sync(); return; }
    pthread_detach(t);
    for (int waited = 0; waited < ms && !g_sync_done; waited += 50) usleep(50000);
    if (!g_sync_done) printf("[power] sync did not finish in %d ms (SD card?), sleeping anyway\n", ms);
}

static void go_to_sleep(const char *why, int drain_ptz)
{
    if (ota_busy()) { printf("[power] not sleeping (%s): a firmware update is running\n", why); return; }
    pthread_mutex_lock(&g_lock);
    const char *standby = g_standby;
    pthread_mutex_unlock(&g_lock);
    /* power_sleep_plan (power_logic.c): no network (error:connect) never keeps the host awake; other errors do, so
     * that they can be fixed over the network. After a wake 0x11 (the AIC lost Wi-Fi in standby) the AIC's Wi-Fi died
     * for good some minutes later, three times; a fresh AIC is the state known to work, so such a wake ends in an AIC
     * reboot whatever the standby status, like a wake without a network (same limit; see AIC_RESET_CFG). */
    if (!standby) return;
    long resets = 0;
    int link_lost = power_wake() == OSL_WAKE_LINK_LOST;
    int allowed = (!strcmp(standby, "error:connect") || link_lost) && aic_reset_allowed(&resets);
    int aic_reset;
    if (!power_sleep_plan(standby, link_lost, allowed, &aic_reset)) return;
    /* Reserve before any shutdown side effects. An explicit request or
     * the one-shot network watchdog must survive a busy motor worker. */
    if (!ptz_prepare_sleep(drain_ptz)) return;
    if (ota_busy()) { ptz_cancel_sleep(); return; }
    int connected = !strcmp(standby, "ready");
    if (aic_reset) {
        printf("[power] %s: AIC reboot to bring Wi-Fi back (%ld before in a row)\n",
               link_lost ? "after a link-lost wake" : "no network", resets);
        aic_reset_note(resets + 1);
        connected = 0;
    }
    /* The AIC keeps blinking the status LED on its own while the host is off: darken it first. */
    ledsys_before_sleep();
    /* The SD clip is closed and synced before the power cut (rec.h); a new one starts only after 30 s. */
    rec_close_sync(3000);
    /* Both requests below end in a power cut: a crash guard armed now would survive it on flash. */
    audio_out_clear_guard();
    bounded_sync(2000);
    if (connected && !aic_fresh(power_wake()) && stock_app_boot()) {
        /* Standby only holds on an AIC that has booted since the last standby. Stock app_boot asks the AIC to start
         * BLE at every host boot, before this program runs. The AIC can set BLE up once per boot: after a wake from
         * standby its 19 KB allocation fails, BLE stays powered and half started, the AIC is refused low power
         * (sd:-7) and asserts in app_ble_queue.c about 160 s into the next standby. A BLE stop (0x91), and an MQTT
         * disconnect followed by a second BLE start (0x90), do not clear it. Only an AIC reboot does. The deep-sleep
         * request below gets one: the AIC powers the host off but cannot sleep either, misses the heartbeat and
         * reboots itself 15 s later ("SOC REBOOT ... time_diff=15"). The host then boots with wake reason 0 and that
         * boot can use standby. The camera cannot be woken over MQTT for those 15 s plus the boot. */
        printf("[power] AIC not fresh since standby: AIC reboot, standby on the next boot\n");
        if (osl_aic_mqtt_disconnect() != 0) printf("[power] AIC MQTT disconnect not acknowledged\n");
        /* The AIC releases its MQTT client about 35 ms after the ACK. A deep-sleep request inside that window ends
         * in a HardFault on the AIC (seen 30 ms after the disconnect), so let the release finish first. */
        aic_settle();
        connected = 0;
    }
    if (connected) {
        /* The AIC cuts the host's power about 3 s after it accepts standby, and nothing sent after the request is
         * sure to leave. So the last values and "sleeping" go out first, on the session that stays up if it fails. */
        set_state("sleeping");
        mqtt_svc_flush(500);
        if (osl_mqtt_standby() != 0) {
            pthread_mutex_lock(&g_lock);
            g_standby = "error:sleep";
            pthread_mutex_unlock(&g_lock);
            printf("[power] standby request failed; host MQTT left running\n");
            ptz_cancel_sleep();
            set_state("online");
            return;
        }
    }
    printf("[power] %s: %s\n", connected ? "MQTT standby" : "deep sleep", why);
    set_state("sleeping");
    mqtt_svc_stop();
    bounded_sync(2000);
    if (aic_reset) {
        if (osl_aic_reboot() != 0) printf("[power] AIC reboot request failed\n");
        sleep(5);
        printf("[power] still running 5 s after the AIC reboot request: deep sleep instead\n");
    }
    if (!connected && osl_deep_sleep() != 0) printf("[power] deep-sleep request failed\n");
    sleep(15);
    printf("[power] still running 15 s after the sleep request\n");
    if (connected) {
        pthread_mutex_lock(&g_lock);
        g_standby = "error:sleep";
        pthread_mutex_unlock(&g_lock);
    }
    ptz_cancel_sleep();
    set_state("online");
}

void power_timer_wake(void)
{
    if (!g_ok) return;
    int64_t t0 = now_ms();
    while (!network_settled() && now_ms() - t0 < 2 * NET_WAIT_MS + 27000) usleep(100000);
    if (online()) {
        char st[MQTT_STATE_MAX];
        mqtt_svc_set_ops(&mqtt_ops_camera);
        mqtt_svc_reload(st, sizeof(st));
        int64_t t1 = now_ms();
        for (;;) {
            mqtt_svc_state(st, sizeof(st));
            if (!strcmp(st, "connected") || !strcmp(st, "off") || now_ms() - t1 > 15000) break;
            usleep(100000);
        }
        printf("[power] timer wake: mqtt %s\n", st);
        if (!strcmp(st, "connected")) sleep(3); /* states go out at once; a retained stay request arrives after SUBACK */
    }
    pthread_mutex_lock(&g_lock);
    int stay = now_ms() < g_hold_until_ms;
    int autos = g_autosleep;
    pthread_mutex_unlock(&g_lock);
    if (stay || !autos) {
        printf("[power] timer wake: staying awake (%s)\n", stay ? "stay request" : "autosleep off");
        return;
    }
    go_to_sleep("timer wake done", 0);
}

static int key_int(const char *key)
{
    char v[32];
    if (control_get_value(key, v, sizeof(v)) != 0) return 0;
    return atoi(v);
}

/* Awake with no network for this long (no MQTT session, no viewer) counts as a lost network: 2026-12-05 the AIC's
 * Wi-Fi died 2.5 min into a boot and the host stayed awake for 7 hours, unreachable, on battery. */
#define NET_LOST_MS 180000

/* The network went away while awake: treat this boot as one without a network, so that go_to_sleep reboots the AIC
 * (within the limit) or deep-sleeps, whatever holds the camera awake. Nobody can view or fetch anything now. */
static void network_lost(void)
{
    pthread_mutex_lock(&g_lock);
    int ready = g_standby != NULL;
    if (ready) { g_standby = "error:connect"; g_state = "no_network"; }
    pthread_mutex_unlock(&g_lock);
    if (!ready) return;
    printf("[power] no network for %d s while awake: Wi-Fi lost\n", NET_LOST_MS / 1000);
    go_to_sleep("network lost while awake", 1);
}

static void *policy_thread(void *arg)
{
    (void)arg;
    int64_t next_data = now_ms() + DATA_EVERY_S * 1000;
    netwatch_t net;
    netwatch_init(&net, now_ms());
    for (;;) {
        sleep(1);
        int64_t t = now_ms();
        if (t >= next_data) { refresh_data(); next_data = t + DATA_EVERY_S * 1000; }
        int viewers = key_int("rtsp.clients");
        if (viewers > 0) hold_for_ms(10000);   /* a viewer (a recorder, live view) */
        {
            char st[MQTT_STATE_MAX];
            mqtt_svc_state(st, sizeof(st));
            if (!ota_busy() && netwatch_tick(&net, t, st, viewers, NET_LOST_MS)) { network_lost(); continue; }
        }
        if (ota_busy()) hold_for_ms(10000);                    /* a firmware update: a power cut mid-write bricks APP2 */
        if (rec_busy()) hold_for_ms(3000);                     /* an SD clip being written or fetched by the server */
        {
            /* Back online with clips the server has not got: stay a minute so it can start fetching them. */
            static int offered;
            if (!offered && online() && rec_pending() > 0) {
                offered = 1;
                printf("[power] %d SD clips not uploaded: staying 60 s for the server\n", rec_pending());
                hold_for_ms(60000);
            }
        }
        {
            char l[48];
            if (md_ctl_get("md.state", l, sizeof(l)) == 0 && !strcmp(l, "md.state=1")) hold_for_ms(10000); /* motion */
        }
        pthread_mutex_lock(&g_lock);
        int now_req = g_standby && g_sleep_now;
        if (now_req) g_sleep_now = 0;
        int may = g_standby && g_autosleep && t >= g_hold_until_ms;
        pthread_mutex_unlock(&g_lock);
        if (now_req) go_to_sleep("requested", 1);
        else if (may) go_to_sleep("nothing keeps the camera awake", 0);
    }
    return NULL;
}

void power_start_policy(void)
{
    if (!g_ok || g_policy_started) return;
    g_policy_started = 1;
    pthread_t t;
    if (pthread_create(&t, NULL, policy_thread, NULL) == 0) pthread_detach(t);
}

int power_ctl_get(const char *key, char *out, size_t cap)
{
    if (strncmp(key, "power.", 6) != 0) return -1;
    const char *k = key + 6;
    char b[8];
    pthread_mutex_lock(&g_lock);
    int64_t left = g_hold_until_ms - now_ms();
    osl_data_t d = g_data;
    int have = g_have_data, w = g_wake;
    const char *st = g_state;
    const char *standby = g_standby;
    pthread_mutex_unlock(&g_lock);
    if (!strcmp(k, "wake"))               snprintf(out, cap, "%s=%s", key, wake_name(w, b, sizeof(b)));
    else if (!strcmp(k, "state"))         snprintf(out, cap, "%s=%s", key, st);
    else if (!strcmp(k, "standby"))       snprintf(out, cap, "%s=%s", key, standby ? standby : "off");
    else if (!strcmp(k, "battery"))       { if (!have) return -1; snprintf(out, cap, "%s=%d", key, (d.percent_x100 + 50) / 100); }
    else if (!strcmp(k, "battery_mv"))    { if (!have) return -1; snprintf(out, cap, "%s=%d", key, d.mv); }
    else if (!strcmp(k, "battery_state")) { if (!have) return -1; snprintf(out, cap, "%s=%d", key, d.state); }
    else if (!strcmp(k, "rssi"))          { if (!have) return -1; snprintf(out, cap, "%s=%d", key, d.rssi); }
    else if (!strcmp(k, "awake_left"))    snprintf(out, cap, "%s=%lld", key, (long long)(left > 0 ? left / 1000 : 0));
    else if (!strcmp(k, "stay_min"))      snprintf(out, cap, "%s=%lld", key, (long long)(left > 0 ? (left + 59999) / 60000 : 0));
    else if (!strcmp(k, "sleep"))         snprintf(out, cap, "%s=0", key);
    else if (!strcmp(k, "link"))          { char s[96]; osl_stats(s, sizeof(s)); snprintf(out, cap, "%s=%s", key, s); }
    else if (!strcmp(k, "clock"))         snprintf(out, cap, "%s=%s", key, timesync_source());
    else if (!strcmp(k, "ntp")) {
        char names[TIMESYNC_SERVERS][TIMESYNC_NAME_MAX];
        int n = timesync_servers(TIMESYNC_NTP_FILE, names), o = snprintf(out, cap, "%s=%s", key, n ? "" : "off");
        for (int i = 0; i < n && o > 0 && (size_t)o < cap; i++) o += snprintf(out + o, cap - o, "%s%s", i ? "," : "", names[i]);
    }
    else return -1;
    return 0;
}

static void *ntp_now_thread(void *arg)
{
    (void)arg;
    timesync_network();
    return NULL;
}

int power_ctl_set(const char *key, const char *val, char *msg, size_t cap)
{
    if (strncmp(key, "power.", 6) != 0) return -1;
    const char *k = key + 6;
    char *end;
    long x = strtol(val, &end, 10);
    int num = *val && !*end;
    if (!strcmp(k, "stay_min")) {
        if (!num || x < 0 || x > 120) { snprintf(msg, cap, "ERR power.stay_min want 0..120"); return 1; }
        hold_for_ms((int64_t)x * 60000);
        snprintf(msg, cap, "OK power.stay_min=%ld", x);
        return 0;
    }
    if (!strcmp(k, "ntp")) {
        /* "a,b,c" or "off": kept in TIMESYNC_NTP_FILE, and asked at once so that the answer shows in power.clock */
        int n = timesync_write_servers(TIMESYNC_NTP_FILE, val);
        if (n < 0) { snprintf(msg, cap, "ERR power.ntp want up to %d names separated by commas, or off", TIMESYNC_SERVERS); return 1; }
        pthread_t t;
        if (n > 0 && online() && pthread_create(&t, NULL, ntp_now_thread, NULL) == 0) pthread_detach(t);
        snprintf(msg, cap, "OK power.ntp=%s", n ? val : "off");
        return 0;
    }
    if (!strcmp(k, "sleep")) {
        if (!num || x != 1) { snprintf(msg, cap, "ERR power.sleep want 1"); return 1; }
        pthread_mutex_lock(&g_lock);
        g_sleep_now = 1;
        pthread_mutex_unlock(&g_lock);
        snprintf(msg, cap, "OK power.sleep=1");
        return 0;
    }
    snprintf(msg, cap, "ERR %s is read-only or unknown", key);
    return 1;
}

void power_ctl_list(void (*emit)(void *arg, const char *line), void *arg)
{
    static const char *const keys[] = { "power.wake", "power.state", "power.battery", "power.battery_mv",
                                        "power.battery_state", "power.rssi", "power.awake_left", "power.link", "power.standby", "power.clock", "power.ntp" };
    char line[160];
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (power_ctl_get(keys[i], line, sizeof(line)) == 0) emit(arg, line);
}

#else
#include <string.h>
int  power_init(void) { return -1; }
int  power_wake(void) { return -1; }
void power_timer_wake(void) {}
void power_start_policy(void) {}
int  power_ctl_get(const char *key, char *out, size_t cap) { (void)key; (void)out; (void)cap; return -1; }
int  power_ctl_set(const char *key, const char *val, char *msg, size_t cap) { (void)key; (void)val; (void)msg; (void)cap; return -1; }
void power_ctl_list(void (*emit)(void *arg, const char *line), void *arg) { (void)emit; (void)arg; }
#endif
