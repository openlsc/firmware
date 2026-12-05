/* application/x-www-form-urlencoded decoding for setupd. */
#pragma once
#include <stddef.h>

#define FORM_MAX_FIELDS 48

typedef struct {
    char *name;   /* decoded, NUL-terminated, point into the form's own buffer */
    char *value;
} form_field_t;

typedef struct {
    char *buf;               /* owned copy of the body, decoded in place */
    form_field_t f[FORM_MAX_FIELDS];
    int n;
} form_t;

/* Parse len bytes of body. 0 on success, -1 on a malformed escape, too many fields, a repeated name or no memory.
 * Decoded values may not contain NUL (refused). */
int  form_parse(form_t *fm, const char *body, size_t len);
const char *form_get(const form_t *fm, const char *name);
void form_free(form_t *fm);
