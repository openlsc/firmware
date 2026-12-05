/* Host test of firmware/core/hostname.c: the name rules of openlsc_hostname.sh, the stored name (lower case, first line
 * only, invalid content ignored) and the openlsc-XXXX / openlsc fallbacks. Run: hostname_c_test TEMPDIR (tests/hostname_c_test.sh) */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "hostname.h"

static int fails;
#define CHECK(cond, msg) do { if (cond) printf("  ok   - %s\n", msg); \
    else { printf("  FAIL - %s (line %d)\n", msg, __LINE__); fails++; } } while (0)

static char path[300];

static void put(const char *s)
{
    FILE *f = fopen(path, "w");
    if (!f) { perror("fopen"); _exit(2); }
    fputs(s, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    snprintf(path, sizeof(path), "%s/hostname", argv[1]);
    hostname_path = path;
    char hn[64];

    printf("name rules\n");
    CHECK(hostname_valid("cam-salon"), "letters, digits and dashes");
    CHECK(hostname_valid("Cam1"), "upper case is valid (stored lower case)");
    CHECK(hostname_valid("a"), "one character");
    CHECK(hostname_valid("abcdefghijklmnopqrstuvwxyz012345"), "32 characters");
    CHECK(!hostname_valid("abcdefghijklmnopqrstuvwxyz0123456"), "33 characters refused");
    CHECK(!hostname_valid(""), "empty refused");
    CHECK(!hostname_valid("-cam"), "leading dash refused");
    CHECK(!hostname_valid("cam-"), "trailing dash refused");
    CHECK(!hostname_valid("12345"), "all digits refused");
    CHECK(!hostname_valid("cam_1"), "underscore refused");
    CHECK(!hostname_valid("cam.lan"), "dot refused");
    CHECK(!hostname_valid("cam salon"), "space refused");

    printf("stored name\n");
    put("Cam-Salon\n");
    hostname_get(hn);
    CHECK(!strcmp(hn, "cam-salon"), "the stored name, in lower case");
    put("lobby\r\nsecond-line\n");
    hostname_get(hn);
    CHECK(!strcmp(hn, "lobby"), "first line only, CR LF removed");

    printf("fallbacks\n");
    hostname_ifname = "lo"; /* the loopback interface: an all-zero MAC */
    put("bad_name\n");
    hostname_get(hn);
    CHECK(!strcmp(hn, "openlsc-0000"), "an invalid stored name falls back to openlsc-XXXX from the MAC");
    unlink(path);
    hostname_get(hn);
    CHECK(!strcmp(hn, "openlsc-0000"), "no file: openlsc-XXXX from the MAC");
    printf("%s\n", fails ? "FAILED" : "hostname_c_test: all ok");
    return fails ? 1 : 0;
}
