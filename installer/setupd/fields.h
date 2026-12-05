/* The settings setupd accepts, their validation, and the answers file the install scripts read. */
#pragma once
#include <stddef.h>
#include "form.h"

/* Validate the form against the field table and the camera's feature list (comma separated, e.g.
 * "wifi,mqtt,ntp"). On success writes <dir>/answers (key=value, mode 0600) and returns NULL. On failure returns a fixed message naming the field (never a value) and writes
 * nothing. */
const char *answers_write(const char *dir, const form_t *fm, const char *features);

/* Exposed for tests. */
int feature_on(const char *features, const char *name);
