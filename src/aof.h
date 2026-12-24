#ifndef SLATE_AOF_H
#define SLATE_AOF_H

#include <stddef.h>
#include <stdint.h>

#include "buf.h"
#include "server.h"

enum aof_fsync {
    AOF_FSYNC_ALWAYS,
    AOF_FSYNC_EVERYSEC,
    AOF_FSYNC_NO,
};

struct aof;

struct aof *aof_open(const char *path, enum aof_fsync policy);

void aof_close(struct aof *a);

int aof_load(const char *path, struct server *s);

void aof_feed(struct aof *a, size_t argc, const char *const *argv, const size_t *argl);

int aof_flush(struct aof *a, int64_t now);

void aof_cron(struct aof *a, const dict *db, int64_t now);

int aof_rewrite_start(struct aof *a, const dict *db, int64_t now);

int aof_write_error(const struct aof *a);

void aof_info(const struct aof *a, buf *out);

enum aof_fsync aof_parse_policy(const char *s, int *ok);

#endif
