#ifndef SLATE_UTIL_H
#define SLATE_UTIL_H

#include <stddef.h>
#include <stdint.h>

int glob_match(const char *pat, size_t plen, const char *str, size_t slen);

int parse_ll(const char *p, size_t n, long long *out);

int64_t now_ms(void);

#endif
