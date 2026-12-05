/* The camera's network hostname, read the way openlsc_hostname.sh `show` prints it. The name is stored by that helper
 * in HOSTNAME_FILE (one line); the kernel hostname and the DHCP request pick it up at the next boot. */
#pragma once

#ifndef HOSTNAME_FILE
#define HOSTNAME_FILE "/etc/config/openlsc/hostname"
#endif

/* ---- hooks, replaceable by tests ---- */
extern const char *hostname_path; /* default HOSTNAME_FILE */
extern const char *hostname_ifname; /* NULL (default): the first of wlan0, eth0, iot0 that exists */

/* The stored valid name in lower case, else openlsc-XXXX (last 4 hex digits of the MAC of the network interface), else
 * "openlsc". out >= 33 bytes. */
void hostname_get(char *out);
/* The helper's rules: RFC 1123 label, 1..32 of A-Za-z0-9-, no leading/trailing -, not all digits. */
int hostname_valid(const char *name);
