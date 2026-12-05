/* Minimal DHCP server for the setup access point (one /24, leases kept in memory). */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define DHCP_LEASES 32

typedef struct {
    uint32_t server;      /* network order */
    uint32_t first;       /* first pool address, network order */
    int      count;       /* pool size (<= DHCP_LEASES) */
    uint8_t  mac[DHCP_LEASES][6];
    int      used[DHCP_LEASES];
} dhcp_pool_t;

/* Build the reply to one request packet. Returns the reply length, or 0 when nothing is to be sent. Pure: no I/O,
 * so the tests can drive it. */
size_t dhcp_reply(dhcp_pool_t *p, const uint8_t *in, size_t in_len, uint8_t *out, size_t cap);

/* Serve forever on iface (blocks). -1 when the socket cannot be set up. */
int dhcp_serve(const char *iface, dhcp_pool_t *p);
