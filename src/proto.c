#include "proto.h"

#include <string.h>

static const char *find_crlf(const char *p, const char *end) {
    while (p + 1 < end) {
        const char *cr = memchr(p, '\r', (size_t)(end - p - 1));
        if (!cr) return NULL;
        if (cr[1] == '\n') return cr;
        p = cr + 1;
    }
    return NULL;
}

static int parse_long(const char *p, const char *end, long *out) {
    int neg = 0;
    long v = 0;
    if (p < end && *p == '-') {
        neg = 1;
        p++;
    }
    if (p == end) return -1;
    for (; p < end; p++) {
        if (*p < '0' || *p > '9') return -1;
        if (v > (1L << 40)) return -1;
        v = v * 10 + (*p - '0');
    }
    *out = neg ? -v : v;
    return 0;
}

static long parse_multibulk(const char *buf, size_t len, request *req, const char **err) {
    const char *end = buf + len;
    const char *p = buf + 1;
    const char *nl = find_crlf(p, end);
    long n;

    if (!nl) {
        if (len > PROTO_MAX_INLINE) {
            *err = "array header too long";
            return -1;
        }
        return 0;
    }
    if (parse_long(p, nl, &n) < 0) {
        *err = "invalid array length";
        return -1;
    }
    if (n > PROTO_MAX_ARGS) {
        *err = "too many arguments";
        return -1;
    }
    p = nl + 2;
    req->argc = 0;
    if (n <= 0) return (long)(p - buf);

    for (long i = 0; i < n; i++) {
        long blen;
        if (p >= end) return 0;
        if (*p != '$') {
            *err = "expected '$'";
            return -1;
        }
        nl = find_crlf(p + 1, end);
        if (!nl) {
            if ((size_t)(end - p) > 32) {
                *err = "bulk header too long";
                return -1;
            }
            return 0;
        }
        if (parse_long(p + 1, nl, &blen) < 0 || blen < 0) {
            *err = "invalid bulk length";
            return -1;
        }
        if ((unsigned long)blen > PROTO_MAX_BULK) {
            *err = "bulk too large";
            return -1;
        }
        p = nl + 2;
        if ((size_t)(end - p) < (size_t)blen + 2) return 0;
        if (p[blen] != '\r' || p[blen + 1] != '\n') {
            *err = "bulk not terminated by CRLF";
            return -1;
        }
        req->argv[req->argc] = p;
        req->argl[req->argc] = (size_t)blen;
        req->argc++;
        p += blen + 2;
    }
    return (long)(p - buf);
}

static long parse_inline(const char *buf, size_t len, request *req, const char **err) {
    const char *nl = memchr(buf, '\n', len);
    if (!nl) {
        if (len > PROTO_MAX_INLINE) {
            *err = "inline request too long";
            return -1;
        }
        return 0;
    }
    if ((size_t)(nl - buf) > PROTO_MAX_INLINE) {
        *err = "inline request too long";
        return -1;
    }
    const char *line_end = nl;
    if (line_end > buf && line_end[-1] == '\r') line_end--;

    req->argc = 0;
    const char *p = buf;
    while (p < line_end) {
        while (p < line_end && (*p == ' ' || *p == '\t')) p++;
        if (p == line_end) break;
        const char *start = p;
        while (p < line_end && *p != ' ' && *p != '\t') p++;
        if (req->argc == PROTO_MAX_ARGS) {
            *err = "too many arguments";
            return -1;
        }
        req->argv[req->argc] = start;
        req->argl[req->argc] = (size_t)(p - start);
        req->argc++;
    }
    return (long)(nl + 1 - buf);
}

long proto_parse(const char *buf, size_t len, request *req, const char **err) {
    if (len == 0) return 0;
    if (buf[0] == '*') return parse_multibulk(buf, len, req, err);
    return parse_inline(buf, len, req, err);
}
