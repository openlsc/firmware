/* hbfeed: keep the AIC8800 supervisor from resetting the Anyka SoC once stock app_boot is gone.
 * Stock app_boot (thread sub_570dc) sends OSLINK cmd 0xb0 with no payload once per second; without it the
 * AIC resets the SoC within ~5 s. This tool does the same and logs what comes back.
 * usage: hbfeed <nl-pid> [interval-ms=1000] [logfile] [log-every-s=30]
 * Frame: 0x68 | u16 LE (len+5) | cmd | 0 | data, inside a netlink message (proto 30) padded to >= 48 bytes.
 * Logs counters, plus the bytes of a few state events that carry no secrets: 0x50 EVENT_WIFI, 0x51 EVENT_NET
 * (LAN ip/mask/gw/dns), 0x52-0x55, 0x24, 0x57-0x5a (keys). Never MQTT (0x74), scan results (0x63) or anything else.
 * EVENT_NET (0x51) and EVENT_NET_EX (0x54, same first 16 bytes; seen after deep sleep) are also written to /tmp/hbfeed.net as "ip mask gw dns" (dotted), for a payload to configure iot0.
 * Exits on SIGTERM/SIGINT. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <linux/netlink.h>

#define NETLINK_OSLINK 30
static volatile int stop;
static void on_sig(int s) { (void)s; stop = 1; }

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static void logline(const char *path, const char *msg) {
  FILE *f = path ? fopen(path, "a") : stdout;
  if (!f) return;
  double up = 0; FILE *u = fopen("/proc/uptime", "r"); if (u) { if (fscanf(u, "%lf", &up) != 1) up = 0; fclose(u); }
  fprintf(f, "[hbfeed up=%.1f] %s\n", up, msg); fflush(f);
  if (path) { fsync(fileno(f)); fclose(f); }
}

int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: hbfeed <nl-pid> [interval-ms] [logfile] [log-every-s]\n"); return 2; }
  unsigned pid = strtoul(argv[1], 0, 0);
  int iv_ms = argc > 2 ? atoi(argv[2]) : 1000; if (iv_ms < 100) iv_ms = 100;
  const char *logp = argc > 3 ? argv[3] : NULL;
  int log_every = argc > 4 ? atoi(argv[4]) : 30; if (log_every < 1) log_every = 30;
  signal(SIGTERM, on_sig); signal(SIGINT, on_sig); signal(SIGPIPE, SIG_IGN);

  int fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_OSLINK);
  if (fd < 0) { logline(logp, "socket failed"); return 1; }
  struct sockaddr_nl me = { .nl_family = AF_NETLINK, .nl_pid = pid };
  if (bind(fd, (struct sockaddr *)&me, sizeof me) < 0) { logline(logp, "bind failed"); return 1; }

  unsigned char tx[48]; memset(tx, 0, sizeof tx);
  struct nlmsghdr *h = (struct nlmsghdr *)tx; h->nlmsg_len = sizeof tx; h->nlmsg_pid = pid;
  unsigned char *fr = tx + 16; fr[0] = 0x68; fr[1] = 5; fr[2] = 0; fr[3] = 0xb0; fr[4] = 0;
  struct sockaddr_nl k = { .nl_family = AF_NETLINK, .nl_pid = 0 };

  unsigned long sent = 0, sendfail = 0, acks = 0, ackbad = 0, rx = 0;
  unsigned long bycmd[256]; memset(bycmd, 0, sizeof bycmd);
  unsigned last_res = 0;
  char msg[512];
  snprintf(msg, sizeof msg, "start pid=%u interval=%dms", pid, iv_ms); logline(logp, msg);

  double next_tx = now(), next_log = now() + log_every;
  while (!stop) {
    double t = now();
    if (t >= next_tx) {
      if (sendto(fd, tx, sizeof tx, 0, (struct sockaddr *)&k, sizeof k) < 0) sendfail++; else sent++;
      next_tx += iv_ms / 1000.0; if (next_tx < t) next_tx = t + iv_ms / 1000.0;
    }
    if (t >= next_log) {
      int n = snprintf(msg, sizeof msg, "sent=%lu fail=%lu ack=%lu ackbad=%lu last_res=0x%x rx=%lu cmds:", sent, sendfail, acks, ackbad, last_res, rx);
      for (int c = 0; c < 256 && n < (int)sizeof msg - 12; c++) if (bycmd[c]) n += snprintf(msg + n, sizeof msg - n, " %02x=%lu", c, bycmd[c]);
      logline(logp, msg); next_log += log_every;
    }
    double wait = next_tx - now(); if (wait < 0) wait = 0;
    fd_set rf; FD_ZERO(&rf); FD_SET(fd, &rf);
    struct timeval tv = { (long)wait, (long)((wait - (long)wait) * 1e6) };
    if (select(fd + 1, &rf, 0, 0, &tv) <= 0) continue;
    unsigned char rb[4096];
    int m = recv(fd, rb, sizeof rb, 0);
    if (m <= 16 + 4) continue;
    unsigned char *f = rb + 16; m -= 16;
    if (f[0] != 0x68) continue;
    rx++; bycmd[f[3]]++;
    { unsigned c = f[3];
      if (c == 0x50 || c == 0x51 || (c >= 0x52 && c <= 0x55) || c == 0x24 || (c >= 0x57 && c <= 0x5a)) {
        int n = snprintf(msg, sizeof msg, "event 0x%02x len %d:", c, m);
        for (int i = 0; i < m && i < 32 && n < (int)sizeof msg - 4; i++) n += snprintf(msg + n, sizeof msg - n, " %02x", f[i]);
        logline(logp, msg);
        if ((c == 0x51 || c == 0x54) && m >= 21) {
          FILE *o = fopen("/tmp/hbfeed.net.tmp", "w");
          if (o) {
            fprintf(o, "%u.%u.%u.%u %u.%u.%u.%u %u.%u.%u.%u %u.%u.%u.%u\n", f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12],
                    f[13], f[14], f[15], f[16], f[17], f[18], f[19], f[20]);
            fclose(o); rename("/tmp/hbfeed.net.tmp", "/tmp/hbfeed.net");
          }
        }
      }
    }
    if (f[3] == 0x80 && m >= 10 && f[5] == 0xb0) {
      last_res = f[6] | f[7] << 8 | f[8] << 16 | (unsigned)f[9] << 24;
      if (last_res == 0) acks++; else ackbad++;
    }
  }
  snprintf(msg, sizeof msg, "stop sent=%lu ack=%lu ackbad=%lu rx=%lu", sent, acks, ackbad, rx); logline(logp, msg);
  close(fd);
  return 0;
}
