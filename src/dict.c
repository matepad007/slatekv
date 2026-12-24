#include "dict.h"

#include <stdlib.h>
#include <string.h>

#define DICT_INITIAL_BUCKETS 16

struct entry {
    struct entry *next;
    uint64_t hash;
    size_t klen;
    size_t vlen;
    char *val;
    char key[];
};

struct dict {
    struct entry **buckets;
    size_t nbuckets;
    size_t size;
};

uint64_t dict_hash(const char *key, size_t klen) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < klen; i++) {
        h ^= (unsigned char)key[i];
        h *= 1099511628211ULL;
    }
    return h;
}

dict *dict_new(void) {
    dict *d = malloc(sizeof(*d));
    if (!d) return NULL;
    d->buckets = calloc(DICT_INITIAL_BUCKETS, sizeof(*d->buckets));
    if (!d->buckets) {
        free(d);
        return NULL;
    }
    d->nbuckets = DICT_INITIAL_BUCKETS;
    d->size = 0;
    return d;
}

static void entry_free(struct entry *e) {
    free(e->val);
    free(e);
}

void dict_clear(dict *d) {
    for (size_t i = 0; i < d->nbuckets; i++) {
        struct entry *e = d->buckets[i];
        while (e) {
            struct entry *next = e->next;
            entry_free(e);
            e = next;
        }
        d->buckets[i] = NULL;
    }
    d->size = 0;
}

void dict_free(dict *d) {
    if (!d) return;
    dict_clear(d);
    free(d->buckets);
    free(d);
}

size_t dict_size(const dict *d) { return d->size; }

static struct entry **find_slot(const dict *d, const char *key, size_t klen, uint64_t h) {
    struct entry **pp = &d->buckets[h & (d->nbuckets - 1)];
    while (*pp) {
        struct entry *e = *pp;
        if (e->hash == h && e->klen == klen && memcmp(e->key, key, klen) == 0) return pp;
        pp = &e->next;
    }
    return pp;
}

static void maybe_grow(dict *d) {
    if (d->size < d->nbuckets) return;
    if (d->nbuckets > SIZE_MAX / 2 / sizeof(*d->buckets)) return;
    size_t n = d->nbuckets * 2;
    struct entry **nb = calloc(n, sizeof(*nb));
    if (!nb) return;
    for (size_t i = 0; i < d->nbuckets; i++) {
        struct entry *e = d->buckets[i];
        while (e) {
            struct entry *next = e->next;
            size_t j = e->hash & (n - 1);
            e->next = nb[j];
            nb[j] = e;
            e = next;
        }
    }
    free(d->buckets);
    d->buckets = nb;
    d->nbuckets = n;
}

static char *dup_bytes(const char *p, size_t n) {
    char *c = malloc(n ? n : 1);
    if (c && n) memcpy(c, p, n);
    return c;
}

int dict_set(dict *d, const char *key, size_t klen, const char *val, size_t vlen) {
    uint64_t h = dict_hash(key, klen);
    struct entry **pp = find_slot(d, key, klen, h);
    char *v = dup_bytes(val, vlen);
    if (!v) return -1;

    if (*pp) {
        free((*pp)->val);
        (*pp)->val = v;
        (*pp)->vlen = vlen;
        return 0;
    }

    if (klen > SIZE_MAX - sizeof(struct entry)) {
        free(v);
        return -1;
    }
    struct entry *e = malloc(sizeof(*e) + klen);
    if (!e) {
        free(v);
        return -1;
    }
    e->hash = h;
    e->klen = klen;
    memcpy(e->key, key, klen);
    e->val = v;
    e->vlen = vlen;
    e->next = NULL;
    *pp = e;
    d->size++;
    maybe_grow(d);
    return 0;
}

const char *dict_get(const dict *d, const char *key, size_t klen, size_t *vlen) {
    struct entry **pp = find_slot(d, key, klen, dict_hash(key, klen));
    if (!*pp) return NULL;
    if (vlen) *vlen = (*pp)->vlen;
    return (*pp)->val;
}

int dict_del(dict *d, const char *key, size_t klen) {
    struct entry **pp = find_slot(d, key, klen, dict_hash(key, klen));
    struct entry *e = *pp;
    if (!e) return 0;
    *pp = e->next;
    entry_free(e);
    d->size--;
    return 1;
}
