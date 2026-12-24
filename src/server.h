#ifndef SLATE_SERVER_H
#define SLATE_SERVER_H

#include <stddef.h>
#include <stdint.h>

#include "dict.h"

#define SLATEKV_VERSION "0.2.0"

struct aof;

struct server {
    dict *db;
    struct aof *aof;
    int loading;
    int64_t now;
    int64_t start_ms;
    const char *port;

    size_t expire_cursor;
    size_t clients;
    uint64_t total_connections;
    uint64_t total_commands;
    uint64_t expired_keys;
};

#endif
