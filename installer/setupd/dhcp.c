#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "dhcp.h"

#define BOOTREQUEST 1
#define BOOTREPLY   2
#define MAGIC       0x63825363u
#define OPT_OFF     240
#define DISCOVER 1
#define OFFER    2
#define REQUEST  3
#define DECLINE  4
#define ACK      5
#define NAK      6
#define RELEASE  7
#define INFORM   8

/* Find option code in the options area; returns a pointer to its length byte, or NULL. */
static const uint8_t *opt_find(const uint8_t *in, size_t len, uint8_t code)
{
    size_t i = OPT_OFF;
    while (i < len) {
        uint8_t c = in[i];
        if (c == 255) break;
        if (c == 0) { i++; continue; }
        if (i + 1 >= len || i + 2 + in[i + 1] > len) break;
        if (c == code) return &in[i + 1];
        i += 2 + in[i + 1];
    }
    return NULL;
}

static int lease_for(dhcp_pool_t *p, const uint8_t *mac, int create)
{
    for (int i = 0; i < p->count; i++)
        if (p->used[i] && !memcmp(p->mac[i], mac, 6)) return i;
    if (!create) return -1;
    for (int i = 0; i < p->count; i++)
        if (!p->used[i]) { p->used[i] = 1; memcpy(p->mac[i], mac, 6); return i; }
    return -1;
}

static uint32_t addr_of(const dhcp_pool_t *p, int i)
{
    return htonl(ntohl(p->first) + (uint32_t)i);
}

size_t dhcp_reply(dhcp_pool_t *p, const uint8_t *in, size_t len, uint8_t *out, size_t cap)
{
    if (len < OPT_OFF + 4 || cap < 300 || in[0] != BOOTREQUEST || in[1] != 1 || in[2] != 6) return 0;
    uint32_t magic;
    memcpy(&magic, in + 236, 4);
    if (ntohl(magic) != MAGIC) return 0;
    const uint8_t *t = opt_find(in, len, 53);
    if (!t || t[0] != 1) return 0;
    int type = t[1];
    const uint8_t *mac = in + 28;
    int idx = -1, reply = 0;
    uint32_t yiaddr = 0;

    if (type == DISCOVER) {
        idx = lease_for(p, mac, 1);
        if (idx < 0) return 0;
        reply = OFFER;
    } else if (type == REQUEST) {
        uint32_t want = 0;
        const uint8_t *r = opt_find(in, len, 50);
        if (r && r[0] == 4) memcpy(&want, r + 1, 4);
        else memcpy(&want, in + 12, 4);                     /* ciaddr when renewing */
        const uint8_t *sid = opt_find(in, len, 54);
        if (sid && sid[0] == 4 && memcmp(sid + 1, &p->server, 4)) return 0;   /* chose another server */
        idx = lease_for(p, mac, 1);
        reply = (idx >= 0 && want == addr_of(p, idx)) ? ACK : NAK;
    } else if (type == RELEASE || type == DECLINE) {
        idx = lease_for(p, mac, 0);
        if (idx >= 0 && type == RELEASE) p->used[idx] = 0;
        return 0;
    } else {
        return 0;
    }
    if (reply != NAK) yiaddr = addr_of(p, idx);

    memset(out, 0, cap);
    out[0] = BOOTREPLY; out[1] = 1; out[2] = 6;
    memcpy(out + 4, in + 4, 4);                            /* xid */
    memcpy(out + 10, in + 10, 2);                          /* flags */
    memcpy(out + 16, &yiaddr, 4);
    memcpy(out + 20, &p->server, 4);                       /* siaddr */
    memcpy(out + 28, mac, 16);                             /* chaddr */
    magic = htonl(MAGIC);
    memcpy(out + 236, &magic, 4);
    size_t o = OPT_OFF;
    out[o++] = 53; out[o++] = 1; out[o++] = (uint8_t)reply;
    out[o++] = 54; out[o++] = 4; memcpy(out + o, &p->server, 4); o += 4;
    if (reply != NAK) {
        uint32_t lease = htonl(3600), mask = htonl(0xffffff00u);
        out[o++] = 51; out[o++] = 4; memcpy(out + o, &lease, 4); o += 4;
        out[o++] = 1;  out[o++] = 4; memcpy(out + o, &mask, 4); o += 4;
        out[o++] = 3;  out[o++] = 4; memcpy(out + o, &p->server, 4); o += 4;
    }
    out[o++] = 255;
    return o < 300 ? 300 : o;
}

int dhcp_serve(const char *iface, dhcp_pool_t *p)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
#ifdef SO_BINDTODEVICE
    if (setsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, iface, (socklen_t)strlen(iface) + 1))
        fprintf(stderr, "setupd: dhcp: SO_BINDTODEVICE %s: %s\n", iface, strerror(errno));
#endif
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(67), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(s, (struct sockaddr *)&a, sizeof a)) { close(s); return -1; }
    uint8_t in[1500], out[576];
    for (;;) {
        ssize_t n = recv(s, in, sizeof in, 0);
        if (n < 0) { if (errno == EINTR) continue; usleep(100000); continue; }
        size_t r = dhcp_reply(p, in, (size_t)n, out, sizeof out);
        if (!r) continue;
        struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(68), .sin_addr.s_addr = htonl(INADDR_BROADCAST)};
        sendto(s, out, r, 0, (struct sockaddr *)&to, sizeof to);
    }
}
