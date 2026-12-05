/* Host test of firmware/core/ptz_logic.c (run by tests/ptz_logic_test.sh). */
#include <stdio.h>
#include <string.h>

#include "ptz_logic.h"

#define CHECK(c) do { if (!(c)) { printf("ptz_logic_test: FAILED line %d: %s\n", __LINE__, #c); return 1; } } while (0)

int main(void)
{
    int a, b;
    CHECK(ptz_parse_pair("12,-34", -100, 100, &a, &b) == 0 && a == 12 && b == -34);
    CHECK(ptz_parse_pair("1, 0", -1, 1, &a, &b) == 0 && a == 1 && b == 0);
    CHECK(ptz_parse_pair("2,0", -1, 1, &a, &b) == -1);
    CHECK(ptz_parse_pair("1", -1, 1, &a, &b) == -1);
    CHECK(ptz_parse_pair("1,", -1, 1, &a, &b) == -1);
    CHECK(ptz_parse_pair(",1", -1, 1, &a, &b) == -1);
    CHECK(ptz_parse_pair("1,1x", -1, 1, &a, &b) == -1);
    CHECK(ptz_parse_pair("a,b", -1, 1, &a, &b) == -1);
    CHECK(ptz_parse_pair("99999999999,1", -1, 1, &a, &b) == -1);
    CHECK(ptz_parse_pair(NULL, -1, 1, &a, &b) == -1);

    CHECK(ptz_clamp(5, 10, 20) == 10 && ptz_clamp(25, 10, 20) == 20 && ptz_clamp(15, 10, 20) == 15);

    int p, t;
    ptz_view_to_motor(1, 1, 0, 0, &p, &t);
    CHECK(p == 1 && t == 1);   /* view right: pan +, view down: tilt + */
    ptz_view_to_motor(1, 1, 1, 1, &p, &t);
    CHECK(p == -1 && t == -1); /* turned picture: both swapped */
    ptz_view_to_motor(0, -80, 0, 0, &p, &t);
    CHECK(p == 0 && t == -80);

    char buf[64];
    CHECK(ptz_state_format(1875, 800, buf, sizeof(buf)) > 0 && !strcmp(buf, "pan=1875\ntilt=800\n"));
    CHECK(ptz_state_parse(buf, &p, &t) == 0 && p == 1875 && t == 800);
    CHECK(ptz_state_parse("tilt=900\r\npan=100\r\n", &p, &t) == 0 && p == 100 && t == 900);
    CHECK(ptz_state_parse("pan=100\n", &p, &t) == -1);
    CHECK(ptz_state_parse("pan=100\ntilt=200\n", &p, &t) == -1);   /* tilt outside the usable range */
    CHECK(ptz_state_parse("pan=5000\ntilt=800\n", &p, &t) == -1);
    CHECK(ptz_state_parse("pan=1x\ntilt=800\n", &p, &t) == -1);
    CHECK(ptz_state_parse("", &p, &t) == -1);
    CHECK(ptz_state_format(1, 2, buf, 4) == -1);
    printf("ptz_logic_test: OK\n");
    return 0;
}
