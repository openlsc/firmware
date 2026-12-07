/* Host tests for form parsing, field validation and the DHCP reply builder. */
#include <arpa/inet.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../dhcp.h"
#include "../fields.h"
#include "../form.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static const char *try(const char *dir, const char *body, const char *features)
{
    form_t fm;
    if (form_parse(&fm, body, strlen(body))) return "PARSE";
    const char *e = answers_write(dir, &fm, features);
    form_free(&fm);
    return e;
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    static char buf[8192];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

static void test_form(void)
{
    form_t fm;
    CHECK(form_parse(&fm, "a=1&b=x+y%21&c=", 15) == 0);
    CHECK(fm.n == 3);
    CHECK(!strcmp(form_get(&fm, "b"), "x y!"));
    CHECK(!strcmp(form_get(&fm, "c"), ""));
    form_free(&fm);
    CHECK(form_parse(&fm, "a=%zz", 5) == -1);
    CHECK(form_parse(&fm, "a=%00", 5) == -1);
    CHECK(form_parse(&fm, "a=1&a=2", 7) == -1);
    CHECK(form_parse(&fm, "=1", 2) == -1);
    CHECK(form_parse(&fm, "&&a=1&", 6) == 0 && fm.n == 1);
    form_free(&fm);
}

static void test_fields(const char *dir)
{
    const char *indoor = "wifi,hostname,mqtt,ntp,rtsp,md";
    const char *solar = "wifi,mqtt,ntp,aic_mqtt,md,person,power,rec";
    const char *rl = "&rtsp_user=viewer&rtsp_pass=longpassword";   /* the mandatory stream login */
    char ok_body[160];
    snprintf(ok_body, sizeof ok_body, "wifi_ssid=Home%s&confirm=1", rl);
    CHECK(try(dir, ok_body, indoor) == NULL);
    CHECK(try(dir, "wifi_ssid=Home&confirm=1", indoor) != NULL);                /* no stream login */
    CHECK(try(dir, "wifi_ssid=Home&rtsp_user=viewer&confirm=1", indoor) != NULL);  /* user without password */
    CHECK(try(dir, "wifi_ssid=Home&rtsp_pass=longpassword&confirm=1", indoor) != NULL);
    CHECK(try(dir, "wifi_ssid=Home&rtsp_user=viewer&rtsp_pass=short&confirm=1", indoor) != NULL);
    CHECK(try(dir, "wifi_ssid=Home", indoor) != NULL);                         /* no confirm */
    CHECK(try(dir, "confirm=1", indoor) != NULL);                              /* no ssid */
    CHECK(try(dir, "wifi_ssid=Home&wifi_pass=short&confirm=1", indoor) != NULL);
    CHECK(try(dir, "wifi_ssid=Home&bogus=1&confirm=1", indoor) != NULL);
    CHECK(try(dir, "wifi_ssid=Home&aic_host=192.0.2.1&aic_port=1&aic_client=a&aic_user=u&aic_pass=p&confirm=1", indoor) != NULL); /* solar only */
    /* Removed settings are unknown fields: SSH (no SSH in the firmware), relay identity, AIC flash. */
    CHECK(try(dir, "wifi_ssid=Home&ssh_key=ssh-ed25519+AAAAC3NzaC1lZDI1NTE5AAAAIExample&confirm=1", indoor) != NULL);
    CHECK(try(dir, "wifi_ssid=Home&relay_address=relay.example.org:443&confirm=1", solar) != NULL);
    CHECK(try(dir, "wifi_ssid=Home&aic_flash=1&confirm=1", solar) != NULL);
    CHECK(try(dir, "wifi_ssid=Ho%0Ame&confirm=1", indoor) != NULL);            /* newline */
    CHECK(try(dir, "wifi_ssid=Home&mqtt_host=b.lan&confirm=1", indoor) != NULL); /* group incomplete */
    CHECK(try(dir, "wifi_ssid=Home&mqtt_host=b.lan&mqtt_user=cam&mqtt_port=70000&confirm=1", indoor) != NULL);
    CHECK(try(dir, "wifi_ssid=Home&hostname=-x&confirm=1", indoor) != NULL);
    CHECK(try(dir, "wifi_ssid=Home&hostname=x-&confirm=1", indoor) != NULL);            /* ends with '-' */
    CHECK(try(dir, "wifi_ssid=Home&hostname=1234&confirm=1", indoor) != NULL);          /* only digits */
    CHECK(try(dir, "wifi_ssid=Home&hostname=Garage-1&rtsp_user=viewer&rtsp_pass=longpassword&confirm=1", indoor) == NULL);
    CHECK(try(dir, "wifi_ssid=Home&aic_host=192.0.2.256&aic_port=1&aic_client=a&aic_user=u&aic_pass=p&confirm=1", solar) != NULL);
    CHECK(try(dir, "wifi_ssid=Home&aic_host=192.0.2.01&aic_port=1&aic_client=a&aic_user=u&aic_pass=p&confirm=1", solar) != NULL);
    /* MQTT is optional (the indoor camera needs it only for Home Assistant); the solar form has no stream login. */
    CHECK(try(dir, "wifi_ssid=Home&rtsp_user=v&rtsp_pass=longpassword&confirm=1", indoor) == NULL);
    CHECK(try(dir, "wifi_ssid=Home&confirm=1", solar) == NULL);
    const char *e = try(dir, "wifi_ssid=My+Net&wifi_pass=secret123&mqtt_host=b.lan&mqtt_user=cam-1&mqtt_pass=p%3Dq"
        "&ntp1=pool.ntp.org&aic_host=192.0.2.1&aic_port=42719&aic_client=aic-1&aic_user=cam-1&aic_pass=x"
        "&autosleep=0&awake_s=600&md_enabled=1&confirm=1", solar);
    CHECK(e == NULL);
    if (e) fprintf(stderr, "  -> %s\n", e);
    char path[512];
    snprintf(path, sizeof path, "%s/answers", dir);
    char *a = slurp(path);
    CHECK(a && strstr(a, "wifi_ssid=My Net\n") && strstr(a, "mqtt_pass=p=q\n") && strstr(a, "autosleep=0\n"));
    CHECK(a && strstr(a, "aic_host=192.0.2.1\n") && strstr(a, "aic_client=aic-1\n"));
    struct stat st;
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(feature_on("a,bb,c", "bb") && !feature_on("a,bb,c", "b") && !feature_on("", "a"));
}

static size_t discover(uint8_t *p, int type, const uint8_t mac[6], uint32_t req)
{
    memset(p, 0, 548);
    p[0] = 1; p[1] = 1; p[2] = 6;
    p[4] = 0x12; p[5] = 0x34;
    memcpy(p + 28, mac, 6);
    uint32_t m = htonl(0x63825363u);
    memcpy(p + 236, &m, 4);
    size_t o = 240;
    p[o++] = 53; p[o++] = 1; p[o++] = (uint8_t)type;
    if (req) { p[o++] = 50; p[o++] = 4; memcpy(p + o, &req, 4); o += 4; }
    p[o++] = 255;
    return o;
}

static void test_dhcp(void)
{
    dhcp_pool_t pool = {0};
    inet_pton(AF_INET, "192.168.66.1", &pool.server);
    inet_pton(AF_INET, "192.168.66.100", &pool.first);
    pool.count = 2;
    uint8_t in[548], out[576];
    const uint8_t m1[6] = {1, 2, 3, 4, 5, 6}, m2[6] = {1, 2, 3, 4, 5, 7}, m3[6] = {9, 9, 9, 9, 9, 9};
    size_t n = dhcp_reply(&pool, in, discover(in, 1, m1, 0), out, sizeof out);
    CHECK(n >= 300 && out[0] == 2 && out[242] == 2);
    uint32_t y;
    memcpy(&y, out + 16, 4);
    char s[16];
    inet_ntop(AF_INET, &y, s, sizeof s);
    CHECK(!strcmp(s, "192.168.66.100"));
    n = dhcp_reply(&pool, in, discover(in, 3, m1, y), out, sizeof out);
    CHECK(n && out[242] == 5);                                     /* ACK */
    uint32_t wrong;
    inet_pton(AF_INET, "192.168.66.150", &wrong);
    n = dhcp_reply(&pool, in, discover(in, 3, m1, wrong), out, sizeof out);
    CHECK(n && out[242] == 6);                                     /* NAK */
    n = dhcp_reply(&pool, in, discover(in, 1, m2, 0), out, sizeof out);
    memcpy(&y, out + 16, 4);
    inet_ntop(AF_INET, &y, s, sizeof s);
    CHECK(n && !strcmp(s, "192.168.66.101"));
    CHECK(dhcp_reply(&pool, in, discover(in, 1, m3, 0), out, sizeof out) == 0);   /* pool full */
    CHECK(dhcp_reply(&pool, in, 100, out, sizeof out) == 0);                      /* short */
}

int main(void)
{
    char dir[] = "/tmp/setupd-test-XXXXXX";
    if (!mkdtemp(dir)) return 1;
    test_form();
    test_fields(dir);
    test_dhcp();
    char cmd[64];
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) {}
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("setupd tests: ok");
    return 0;
}
