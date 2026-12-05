/* Network hostname, see hostname.h. */
#define _GNU_SOURCE
#include <net/if.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "hostname.h"

const char *hostname_path = HOSTNAME_FILE;
const char *hostname_ifname;

int hostname_valid(const char *n)
{
    size_t l = strlen(n);
    if (l < 1 || l > 32 || n[0] == '-' || n[l - 1] == '-') return 0;
    int alldigits = 1;
    for (size_t i = 0; i < l; i++) {
        char ch = n[i];
        int dig = ch >= '0' && ch <= '9';
        if (!dig && !(ch >= 'a' && ch <= 'z') && !(ch >= 'A' && ch <= 'Z') && ch != '-') return 0;
        if (!dig) alldigits = 0;
    }
    return !alldigits;
}

static void lower(char *s)
{
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z') *s = (char)(*s + 32);
}

static int if_query(unsigned long req, const char *name, struct ifreq *ifr)
{
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    memset(ifr, 0, sizeof(*ifr));
    snprintf(ifr->ifr_name, sizeof(ifr->ifr_name), "%s", name);
    int rc = ioctl(s, req, ifr);
    close(s);
    return rc;
}

/* The probed interface name is cached once found (the interface does not change at run time). */
static const char *if_name(void)
{
    struct ifreq r;
    static const char *found;
    if (hostname_ifname) return hostname_ifname;
    if (found) return found;
    if (if_query(SIOCGIFHWADDR, "wlan0", &r) == 0) return found = "wlan0";
    if (if_query(SIOCGIFHWADDR, "eth0", &r) == 0) return found = "eth0";
    if (if_query(SIOCGIFHWADDR, "iot0", &r) == 0) return found = "iot0"; /* LSC 3225730: the AIC8800 netdev */
    return "wlan0";
}

/* The MAC of an interface is static: cached per interface name after the first successful read. */
static int if_mac(char out[18])
{
    struct ifreq r;
    static char cname[IFNAMSIZ], cmac[18];
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    const char *n = if_name();
    pthread_mutex_lock(&mu);
    if (cname[0] && strcmp(cname, n) == 0) {
        memcpy(out, cmac, 18);
        pthread_mutex_unlock(&mu);
        return 0;
    }
    pthread_mutex_unlock(&mu);
    if (if_query(SIOCGIFHWADDR, n, &r) != 0) {
        strcpy(out, "00:00:00:00:00:00");
        return -1;
    }
    const unsigned char *m = (const unsigned char *)r.ifr_hwaddr.sa_data;
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    pthread_mutex_lock(&mu);
    snprintf(cname, sizeof(cname), "%s", n);
    memcpy(cmac, out, 18);
    pthread_mutex_unlock(&mu);
    return 0;
}

void hostname_get(char *out)
{
    char line[64] = "";
    FILE *f = fopen(hostname_path, "re");
    if (f) {
        if (fgets(line, sizeof(line), f)) line[strcspn(line, "\r\n")] = '\0';
        fclose(f);
        if (hostname_valid(line)) {
            lower(line);
            memcpy(out, line, strlen(line) + 1);
            return;
        }
    }
    char mac[18];
    if (if_mac(mac) == 0) snprintf(out, 33, "openlsc-%c%c%c%c", mac[12], mac[13], mac[15], mac[16]);
    else snprintf(out, 33, "openlsc");
    lower(out);
}
