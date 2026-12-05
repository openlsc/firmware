/* osl: send one raw OSLINK frame to the AIC8800 (aic8800_netdrv, netlink proto 30) and dump replies.
 * usage: osl <nl-pid> <cmd-hex> [data-byte-hex ...]   send, then print frames received for $OSL_WAIT s (default 3)
 *        osl <nl-pid> listen <seconds>                 only print received frames
 * Frame: 0x68 | u16 LE (len+5) | cmd | 0 | data. Netlink payload padded so nlmsg_len >= 48.
 * Prints hex only. Never pass credentials through this tool. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <linux/netlink.h>

#define NETLINK_OSLINK 30

static void dump(const unsigned char *f, int n) {
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
  printf("[%ld.%03ld] rx %d:", (long)ts.tv_sec, ts.tv_nsec / 1000000, n);
  for (int i = 0; i < n; i++) printf(" %02x", f[i]);
  if (n >= 4 && f[0] == 0x68) {
    printf("  (cmd 0x%02x", f[3]);
    if (f[3] == 0x80 && n >= 10) printf(" ACK of 0x%02x result=0x%08x", f[5],
        f[6] | f[7] << 8 | f[8] << 16 | (unsigned)f[9] << 24);
    printf(")");
  }
  printf("\n"); fflush(stdout);
}

int main(int argc, char **argv) {
  if (argc < 3) { fprintf(stderr, "usage: osl <pid> <cmd-hex> [bytes...] | osl <pid> listen <s>\n"); return 2; }
  unsigned pid = strtoul(argv[1], 0, 0);
  int listen_only = !strcmp(argv[2], "listen");
  int wait_s = listen_only ? (argc > 3 ? atoi(argv[3]) : 10) : (getenv("OSL_WAIT") ? atoi(getenv("OSL_WAIT")) : 3);

  int fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_OSLINK);
  if (fd < 0) { perror("socket"); return 1; }
  struct sockaddr_nl me = { .nl_family = AF_NETLINK, .nl_pid = pid };
  if (bind(fd, (struct sockaddr *)&me, sizeof me) < 0) { perror("bind"); return 1; }

  if (!listen_only) {
    unsigned char buf[16 + 1100]; memset(buf, 0, sizeof buf);
    unsigned char *fr = buf + 16;
    int len = argc - 3; if (len > 1024) len = 1024;
    fr[0] = 0x68; fr[1] = (len + 5) & 0xff; fr[2] = (len + 5) >> 8; fr[3] = strtoul(argv[2], 0, 16); fr[4] = 0;
    for (int i = 0; i < len; i++) fr[5 + i] = strtoul(argv[3 + i], 0, 16);
    int total = 16 + len + 5; if (total < 48) total = 48;
    struct nlmsghdr *h = (struct nlmsghdr *)buf;
    h->nlmsg_len = total; h->nlmsg_pid = pid;
    struct sockaddr_nl k = { .nl_family = AF_NETLINK, .nl_pid = 0 };
    if (sendto(fd, buf, total, 0, (struct sockaddr *)&k, sizeof k) < 0) { perror("sendto"); return 1; }
    printf("tx cmd 0x%02x len %d\n", fr[3], len); fflush(stdout);
  }

  time_t end = time(0) + wait_s;
  while (time(0) < end) {
    fd_set rf; FD_ZERO(&rf); FD_SET(fd, &rf);
    struct timeval tv = { 1, 0 };
    if (select(fd + 1, &rf, 0, 0, &tv) <= 0) continue;
    unsigned char rb[4096];
    int n = recv(fd, rb, sizeof rb, 0);
    if (n <= 16) continue;
    dump(rb + 16, n - 16);
  }
  close(fd);
  return 0;
}
