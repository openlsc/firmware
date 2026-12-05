#include <stdlib.h>
#include <string.h>

#include "form.h"

static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Decode s in place ('+' is a space, %XX a byte). -1 on a bad escape or an encoded NUL. */
static int decode(char *s)
{
    char *w = s;
    for (char *r = s; *r; r++) {
        if (*r == '+') { *w++ = ' '; continue; }
        if (*r == '%') {
            int h = hexv((unsigned char)r[1]), l = h < 0 ? -1 : hexv((unsigned char)r[2]);
            if (h < 0 || l < 0) return -1;
            if (h == 0 && l == 0) return -1;
            *w++ = (char)(h * 16 + l);
            r += 2;
            continue;
        }
        *w++ = *r;
    }
    *w = 0;
    return 0;
}

int form_parse(form_t *fm, const char *body, size_t len)
{
    memset(fm, 0, sizeof *fm);
    if (memchr(body, 0, len)) return -1;
    fm->buf = malloc(len + 1);
    if (!fm->buf) return -1;
    memcpy(fm->buf, body, len);
    fm->buf[len] = 0;
    char *p = fm->buf;
    while (*p) {
        char *amp = strchr(p, '&');
        if (amp) *amp = 0;
        if (*p) {
            char *eq = strchr(p, '=');
            char *v = eq ? eq + 1 : p + strlen(p);
            if (eq) *eq = 0;
            if (fm->n >= FORM_MAX_FIELDS || decode(p) || decode(v) || !*p) goto bad;
            if (form_get(fm, p)) goto bad;
            fm->f[fm->n].name = p;
            fm->f[fm->n].value = v;
            fm->n++;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return 0;
bad:
    form_free(fm);
    return -1;
}

const char *form_get(const form_t *fm, const char *name)
{
    for (int i = 0; i < fm->n; i++)
        if (!strcmp(fm->f[i].name, name)) return fm->f[i].value;
    return NULL;
}

void form_free(form_t *fm)
{
    free(fm->buf);
    memset(fm, 0, sizeof *fm);
}
