#ifndef SLATE_DICT_H
#define SLATE_DICT_H

#include <stddef.h>
#include <stdint.h>

typedef struct dict dict;

dict *dict_new(void);
void dict_free(dict *d);

int dict_set(dict *d, const char *key, size_t klen, const char *val, size_t vlen);
int dict_set_keepttl(dict *d, const char *key, size_t klen, const char *val, size_t vlen);

const char *dict_get(const dict *d, const char *key, size_t klen, size_t *vlen);

int dict_del(dict *d, const char *key, size_t klen);

int dict_set_expire(dict *d, const char *key, size_t klen, int64_t at);

int64_t dict_get_expire(const dict *d, const char *key, size_t klen);

size_t dict_expire_scan(dict *d, size_t *cursor, size_t max_buckets, int64_t now);

typedef void (*dict_visit_fn)(void *ctx, const char *key, size_t klen, const char *val,
                              size_t vlen, int64_t expire_at);

void dict_foreach(const dict *d, dict_visit_fn fn, void *ctx);

size_t dict_size(const dict *d);
size_t dict_expires(const dict *d);
void dict_clear(dict *d);

uint64_t dict_hash(const char *key, size_t klen);

#endif
