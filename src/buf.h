#ifndef SLATE_BUF_H
#define SLATE_BUF_H

#include <stddef.h>

typedef struct {
    char *p;
    size_t len;
    size_t cap;
} buf;

int buf_reserve(buf *b, size_t extra);
int buf_append(buf *b, const void *data, size_t n);
int buf_printf(buf *b, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

void buf_consume(buf *b, size_t n);
void buf_free(buf *b);

#endif
