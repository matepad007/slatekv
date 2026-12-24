#ifndef SLATE_DICT_H
#define SLATE_DICT_H

#include <stddef.h>
#include <stdint.h>

typedef struct dict dict;

dict *dict_new(void);
void dict_free(dict *d);

int dict_set(dict *d, const char *key, size_t klen, const char *val, size_t vlen);

const char *dict_get(const dict *d, const char *key, size_t klen, size_t *vlen);

int dict_del(dict *d, const char *key, size_t klen);

size_t dict_size(const dict *d);
void dict_clear(dict *d);

uint64_t dict_hash(const char *key, size_t klen);

#endif
