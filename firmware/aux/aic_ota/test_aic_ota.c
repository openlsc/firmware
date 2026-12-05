#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int aic_ota_run(const char *, const char *);
int aic_ota_netlink_payload_size(size_t, size_t);
static uint8_t payload[0x6b000];
static size_t size, offset;
static int sent, received, fail_at, failure, opened;
static uint8_t command;
static int64_t clock_ms, request_ms, last_heartbeat;
static int erase_heartbeats;

int64_t now_ms(void) { return clock_ms; }

static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int link_open(void) { ++opened; return 1; }
void link_close(int fd) { assert(fd == 1); }

int link_send(int fd, const uint8_t *p, size_t n)
{
    assert(fd == 1);
    assert(p[0] == 0x68 && (size_t)(p[1] | p[2] << 8) == n && !p[4]);
    if (p[3] == 0xb0) {
        assert(n == 5);
        if (sent != received && command == 0xa0) {
            assert(clock_ms - last_heartbeat == 1000);
            ++erase_heartbeats;
        }
        last_heartbeat = clock_ms;
        return 0;
    }
    assert(sent == received);
    command = p[3];
    request_ms = clock_ms;
    if (sent == 0) assert(command == 0x20 && n == 5);
    else if (sent == 1) assert(command == 0x92 && n == 5);
    else if (sent == 2) assert(command == 0xa0 && n == 13 && get32(p + 5) == size && get32(p + 9) == 0x12345678);
    else if (offset < size) {
        size_t len = size - offset;
        if (len > 1024) len = 1024;
        assert(command == 0xa1 && n == 1037 && get32(p + 5) == offset && get32(p + 9) == len);
        assert(!memcmp(p + 13, payload + offset, len));
        for (size_t i = len; i < 1024; ++i) assert(!p[13 + i]);
        offset += len;
    } else assert(command == (sent == 3 + (int)((size + 1023) / 1024) ? 0xa2 : 0xa3) && n == 5);
    ++sent;
    return 0;
}

int link_recv(int fd, uint8_t *p, size_t cap, int ms)
{
    assert(fd == 1 && cap >= 13 && ms > 0 && ms <= 1000 && sent == received + 1);
    if (sent == fail_at && failure == 1) {
        clock_ms += ms;
        return 0;
    }
    if (command == 0x20) {
        static int unrelated;
        if (!unrelated++) { memcpy(p, "\x68\x05\0\x51\0", 5); return 5; }
        memcpy(p, "\x68\x0d\0\x20\0\0\0\0\0\0\0\0\0", 13);
        ++received;
        return 13;
    }
    if (command == 0xa0 && sent != fail_at) {
        /* Erase takes longer than an ordinary ACK but must not starve heartbeat. */
        int64_t left = request_ms + 3500 - clock_ms;
        if (left > ms) { clock_ms += ms; return 0; }
        clock_ms += left;
    }
    ++received;
    memcpy(p, "\x68\x0a\0\x80\0\0\0\0\0\0", 10);
    p[5] = command;
    if (sent == fail_at && failure == 2) p[6] = 1;
    if (sent == fail_at && failure == 3) p[1] = 11;
    return aic_ota_netlink_payload_size(28, 26); /* 10-byte ACK plus two netlink pad bytes */
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    assert(aic_ota_netlink_payload_size(26, 26) == 10);
    assert(aic_ota_netlink_payload_size(25, 26) == -1);
    assert(aic_ota_netlink_payload_size(27, 26) == -1);
    assert(aic_ota_netlink_payload_size(32, 26) == -1);
    assert(aic_ota_netlink_payload_size(20, 20) == -1);
    FILE *f = fopen(argv[1], "rb");
    assert(f);
    size = fread(payload, 1, sizeof payload, f);
    fclose(f);
    assert(size % 1024);
    assert(aic_ota_run(argv[1], "00000000") != 0 && !opened);
    int total = 5 + (int)((size + 1023) / 1024);
    assert(aic_ota_run(argv[1], argv[2]) == 0 && sent == total && offset == size);
    assert(erase_heartbeats == 3);
    fail_at = 1; failure = 1; sent = received = 0;
    assert(aic_ota_run(argv[1], argv[2]) == 1 && sent == 1);
    const int stages[] = {2, 3, 4, total - 1, total};
    for (size_t i = 0; i < sizeof stages / sizeof *stages; ++i) {
        for (failure = 1; failure <= 3; ++failure) {
            fail_at = stages[i]; sent = received = 0; offset = 0;
            int expected = fail_at == total && failure != 2 ? 2 : 1;
            assert(aic_ota_run(argv[1], argv[2]) == expected && sent == fail_at);
        }
    }
    puts("OTA protocol tests passed");
}
