#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LIMIT 0x6b000u /* sector-rounded footprint of the captured OEM upgrade */
#define CHUNK 1024u
#define PID 779
#define HEARTBEAT_MS 1000
#define ACK_MS 2000
#define ERASE_ACK_MS 60000

/* The vendor driver uses __nlmsg_put: nlmsg_len excludes alignment padding. */
#ifndef AIC_OTA_TEST
static
#endif
int aic_ota_netlink_payload_size(size_t received, size_t declared)
{
    const size_t header = 16;
    if (declared < header + 5 || declared > received) return -1;
    if (received != declared && (received % 4 || received - declared > 3)) return -1;
    return (int)(declared - header);
}

#ifdef AIC_OTA_TEST
int link_open(void);
void link_close(int fd);
int link_send(int fd, const uint8_t *frame, size_t len);
int link_recv(int fd, uint8_t *frame, size_t cap, int ms);
int64_t now_ms(void);
#else
#include <linux/netlink.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

static int link_open(void)
{
    int fd = socket(AF_NETLINK, SOCK_RAW, 30);
    if (fd < 0) return -1;
    struct sockaddr_nl local = { .nl_family = AF_NETLINK, .nl_pid = PID };
    if (bind(fd, (struct sockaddr *)&local, sizeof local) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void link_close(int fd) { close(fd); }

static int link_send(int fd, const uint8_t *frame, size_t len)
{
    uint8_t buf[NLMSG_HDRLEN + 5 + 8 + CHUNK];
    size_t total = NLMSG_HDRLEN + len;
    if (total < 48) total = 48;
    const struct nlmsghdr h = { .nlmsg_len = total, .nlmsg_pid = PID };
    memcpy(buf, &h, sizeof h);
    memcpy(buf + NLMSG_HDRLEN, frame, len);
    memset(buf + NLMSG_HDRLEN + len, 0, total - NLMSG_HDRLEN - len);
    const struct sockaddr_nl kernel = { .nl_family = AF_NETLINK };
    return sendto(fd, buf, total, 0, (const struct sockaddr *)&kernel, sizeof kernel) == (ssize_t)total ? 0 : -1;
}

static int link_recv(int fd, uint8_t *frame, size_t cap, int ms)
{
    struct pollfd p = { .fd = fd, .events = POLLIN };
    int rc = poll(&p, 1, ms);
    if (rc < 0 && errno == EINTR) return -2;
    if (rc <= 0) return rc;
    if (!(p.revents & POLLIN)) return -1;
    struct nlmsghdr h;
    struct sockaddr_nl source = {0};
    struct iovec iov[] = {{ &h, sizeof h }, { frame, cap }};
    struct msghdr msg = { .msg_name = &source, .msg_namelen = sizeof source,
                          .msg_iov = iov, .msg_iovlen = 2 };
    ssize_t n = recvmsg(fd, &msg, MSG_DONTWAIT);
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) return -2;
    if (n < 0) return -1;
    if (source.nl_pid != 0) return -2;
    if ((msg.msg_flags & MSG_TRUNC) || n < NLMSG_HDRLEN) return -1;
    return aic_ota_netlink_payload_size((size_t)n, h.nlmsg_len);
}
#endif

static uint32_t crc32(const uint8_t *p, size_t n)
{
    uint32_t table[256];
    for (unsigned i = 0; i < 256; ++i) {
        uint32_t x = i;
        for (unsigned j = 0; j < 8; ++j) x = (x >> 1) ^ (x & 1 ? 0xedb88320u : 0);
        table[i] = x;
    }
    uint32_t crc = UINT32_MAX;
    while (n--) crc = (crc >> 8) ^ table[(crc ^ *p++) & 255];
    return crc;
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t x)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(x >> (8 * i));
}

#ifndef AIC_OTA_TEST
static int64_t now_ms(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) < 0) return -1;
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
#endif

struct ota_link {
    int fd;
    int64_t next_heartbeat;
};

static int heartbeat(struct ota_link *link, int64_t now)
{
    if (now < 0) return -1;
    if (now < link->next_heartbeat) return 0;
    const uint8_t frame[] = {0x68, 5, 0, 0xb0, 0};
    if (link_send(link->fd, frame, sizeof frame) != 0) return -1;
    link->next_heartbeat = now + HEARTBEAT_MS;
    return 0;
}

static int request(struct ota_link *link, uint8_t cmd, uint8_t *frame, size_t len)
{
    frame[0] = 0x68; frame[1] = len; frame[2] = len >> 8; frame[3] = cmd; frame[4] = 0;
    int64_t start = now_ms();
    if (heartbeat(link, start) != 0 || link_send(link->fd, frame, len) != 0) {
        fprintf(stderr, "0x%02x send failed; stop\n", cmd);
        return 1;
    }
    /* Stock sends the 0xa0 ACK only after the entire synchronous erase. */
    int64_t deadline = start + (cmd == 0xa0 ? ERASE_ACK_MS : ACK_MS);
    for (;;) {
        int64_t now = now_ms();
        if (now < 0 || now >= deadline) break;
        if (heartbeat(link, now) != 0) {
            fputs("OTA: heartbeat send failed\n", stderr);
            break;
        }
        int64_t until = deadline < link->next_heartbeat ? deadline : link->next_heartbeat;
        uint8_t reply[4096];
        int n = link_recv(link->fd, reply, sizeof reply, (int)(until - now));
        if (n == -2 || n == 0) continue;
        if (n < 5 || reply[0] != 0x68) break;
        int declared = reply[1] | reply[2] << 8;
        if (declared < 5 || declared > n) break;
        if (cmd == 0x20) {
            if (reply[3] == 0x20 && declared >= 13) return 0;
            continue;
        }
        if (reply[3] != 0x80) continue;
        if (declared < 10) break;
        if (reply[5] != cmd) continue;
        uint32_t result = get32(reply + 6);
        if (!result) {
            if (cmd == 0xa0) fprintf(stderr, "OTA: erase ACK after %lld ms\n", (long long)(now_ms() - start));
            return 0;
        }
        fprintf(stderr, "0x%02x rejected: 0x%08x\n", cmd, (unsigned)result);
        return 1;
    }
    if (cmd == 0xa3) {
        fputs("0xa3 outcome unknown; do not resend\n", stderr);
        return 2;
    }
    fprintf(stderr, "0x%02x has no valid ACK; stop\n", cmd);
    return 1;
}

static int check_link(struct ota_link *link)
{
    uint8_t frame[5];
    if (request(link, 0x20, frame, sizeof frame)) return 1;
    fputs("OTA: read-only GET_INFO replied on the update socket\n", stderr);
    return 0;
}

static int transfer(struct ota_link *link, const uint8_t *data, size_t size)
{
    uint8_t frame[5 + 8 + CHUNK];
    fputs("OTA: entering update mode (0x92)\n", stderr);
    if (request(link, 0x92, frame, 5)) return 1;
    put32(frame + 5, size);
    put32(frame + 9, 0x12345678);
    fprintf(stderr, "OTA: erasing upgrade slot for %zu bytes (0xa0)\n", size);
    if (request(link, 0xa0, frame, 13)) return 1;
    for (size_t offset = 0; offset < size; offset += CHUNK) {
        size_t len = size - offset;
        if (len > CHUNK) len = CHUNK;
        put32(frame + 5, offset);
        put32(frame + 9, len);
        memcpy(frame + 13, data + offset, len);
        memset(frame + 13 + len, 0, CHUNK - len);
        fprintf(stderr, "OTA: writing offset=%zu length=%zu (0xa1)\n", offset, len);
        if (request(link, 0xa1, frame, sizeof frame)) return 1;
    }
    fputs("OTA: verifying upgrade readback (0xa2)\n", stderr);
    if (request(link, 0xa2, frame, 5)) return 1;
    fputs("OTA: requesting AIC restart (0xa3)\n", stderr);
    int rc = request(link, 0xa3, frame, 5);
    if (!rc) fputs("OTA: restart acknowledged\n", stderr);
    return rc;
}

int aic_ota_run(const char *path, const char *expected)
{
    if (strlen(expected) != 8 || strspn(expected, "0123456789abcdefABCDEF") != 8) return 1;
    FILE *file = fopen(path, "rb");
    if (!file) { perror(path); return 1; }
    uint8_t *data = malloc(LIMIT + 1);
    if (!data) { fclose(file); return 1; }
    size_t size = fread(data, 1, LIMIT + 1, file);
    int failed = ferror(file);
    fclose(file);
    int rc = 1;
    if (failed || size < 0x1000 + 13 || size > LIMIT || memcmp(data, "IMGH", 4) ||
        get32(data + 4) != 0x08157000 || get32(data + 8) != size - 0x1000 ||
        get32(data + 32) != 1 || get32(data + 12) != crc32(data + 0x1000, size - 0x1000) ||
        crc32(data, size) != strtoul(expected, NULL, 16)) {
        fputs("invalid OEM OTA container or CRC\n", stderr);
    } else {
        int fd = link_open();
        if (fd < 0) perror("OSLINK");
        else {
            struct ota_link link = { .fd = fd };
            rc = check_link(&link);
            if (!rc) rc = transfer(&link, data, size);
            link_close(fd);
        }
    }
    free(data);
    return rc;
}

#ifndef AIC_OTA_TEST
int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: %s OTA_CONTAINER CRC32\n", argv[0]); return 1; }
    int rc = aic_ota_run(argv[1], argv[2]);
    if (!rc) puts("All OTA commands ACKed; verify the rebooted image over UART");
    return rc;
}
#endif
