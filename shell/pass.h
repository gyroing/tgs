#ifndef SOIE_PASS_H
#define SOIE_PASS_H

#include <stddef.h>

/* Save or update saved login for an exact origin ("https://host[:port]"). */
void pass_save(const char *origin, const char *user, const char *pass);

/* Look up saved login for an exact origin. Returns 1 if found, 0 otherwise. */
int pass_lookup(const char *origin, char *user, size_t usize,
                char *pass, size_t psize);

/* Remove all saved passwords. */
void pass_clear(void);

#endif
