#ifndef SLATE_PROTO_H
#define SLATE_PROTO_H

#include <stddef.h>

#define PROTO_MAX_ARGS 64
#define PROTO_MAX_BULK (64u * 1024 * 1024)
#define PROTO_MAX_INLINE (64u * 1024)

typedef struct {
    size_t argc;
    const char *argv[PROTO_MAX_ARGS];
    size_t argl[PROTO_MAX_ARGS];
} request;

long proto_parse(const char *buf, size_t len, request *req, const char **err);

#endif
