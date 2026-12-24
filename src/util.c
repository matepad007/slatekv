#include "util.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>

static int match_token(const char *pat, size_t plen, size_t *p, unsigned char c) {
    size_t i = *p;
    unsigned char t = (unsigned char)pat[i];

    if (t == '?') {
        *p = i + 1;
        return 1;
    }
    if (t == '\\' && i + 1 < plen) {
        *p = i + 2;
        return (unsigned char)pat[i + 1] == c;
    }
    if (t == '[') {
        size_t j = i + 1;
        int negate = 0, matched = 0;
        if (j < plen && pat[j] == '^') {
            negate = 1;
            j++;
        }
        int first = 1;
        while (j < plen && (pat[j] != ']' || first)) {
            first = 0;
            unsigned char lo = (unsigned char)pat[j];
            if (lo == '\\' && j + 1 < plen) lo = (unsigned char)pat[++j];
            if (j + 2 < plen && pat[j + 1] == '-' && pat[j + 2] != ']') {
                unsigned char hi = (unsigned char)pat[j + 2];
                j += 2;
                if (hi == '\\' && j + 1 < plen) hi = (unsigned char)pat[++j];
                if (lo > hi) {
                    unsigned char tmp = lo;
                    lo = hi;
                    hi = tmp;
                }
                if (c >= lo && c <= hi) matched = 1;
            } else if (c == lo) {
                matched = 1;
            }
            j++;
        }
        if (j < plen) {
            *p = j + 1;
            return matched != negate;
        }
    }
    *p = i + 1;
    return t == c;
}

int glob_match(const char *pat, size_t plen, const char *str, size_t slen) {
    size_t p = 0, s = 0;
    size_t star_p = (size_t)-1, star_s = 0;

    while (s < slen) {
        if (p < plen) {
            if (pat[p] == '*') {
                star_p = ++p;
                star_s = s;
                continue;
            }
            size_t np = p;
            if (match_token(pat, plen, &np, (unsigned char)str[s])) {
                p = np;
                s++;
                continue;
            }
        }
        if (star_p == (size_t)-1) return 0;
        p = star_p;
        s = ++star_s;
    }
    while (p < plen && pat[p] == '*') p++;
    return p == plen;
}

int parse_ll(const char *p, size_t n, long long *out) {
    size_t i = 0;
    int neg = 0;
    unsigned long long v = 0;
    unsigned long long limit = (unsigned long long)LLONG_MAX;

    if (n == 0) return -1;
    if (p[0] == '-') {
        neg = 1;
        i = 1;
        limit += 1;
        if (n == 1) return -1;
    }
    if (p[i] == '0' && n - i > 1) return -1;
    if (neg && p[i] == '0') return -1;
    for (; i < n; i++) {
        if (p[i] < '0' || p[i] > '9') return -1;
        unsigned d = (unsigned)(p[i] - '0');
        if (v > (limit - d) / 10) return -1;
        v = v * 10 + d;
    }
    if (neg) *out = v == limit ? LLONG_MIN : -(long long)v;
    else *out = (long long)v;
    return 0;
}

int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void log_msg(const char *fmt, ...) {
    char ts[32];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
    fprintf(stderr, "%s ", ts);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}
