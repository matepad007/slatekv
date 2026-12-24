#include <stdio.h>
#include <string.h>

#include "../src/dict.h"
#include "test.h"

static void test_set_get(void) {
    dict *d = dict_new();
    size_t n;
    CHECK(dict_set(d, "a", 1, "1", 1) == 0);
    CHECK(dict_set(d, "b", 1, "22", 2) == 0);
    const char *v = dict_get(d, "b", 1, &n);
    CHECK(v && n == 2 && memcmp(v, "22", 2) == 0);
    CHECK(dict_get(d, "c", 1, &n) == NULL);
    CHECK(dict_size(d) == 2);
    dict_free(d);
}

static void test_overwrite(void) {
    dict *d = dict_new();
    size_t n;
    dict_set(d, "k", 1, "old", 3);
    dict_set(d, "k", 1, "newer", 5);
    const char *v = dict_get(d, "k", 1, &n);
    CHECK(v && n == 5 && memcmp(v, "newer", 5) == 0);
    CHECK(dict_size(d) == 1);
    dict_free(d);
}

static void test_delete(void) {
    dict *d = dict_new();
    dict_set(d, "x", 1, "1", 1);
    CHECK(dict_del(d, "x", 1) == 1);
    CHECK(dict_del(d, "x", 1) == 0);
    CHECK(dict_get(d, "x", 1, NULL) == NULL);
    CHECK(dict_size(d) == 0);
    dict_free(d);
}

static void test_binary_and_empty(void) {
    dict *d = dict_new();
    size_t n = 99;
    const char k[] = {'a', 0, 'b'};
    const char k2[] = {'a', 0, 'c'};
    dict_set(d, k, 3, "", 0);
    dict_set(d, "", 0, "empty", 5);
    CHECK(dict_get(d, k, 3, &n) != NULL && n == 0);
    CHECK(dict_get(d, k2, 3, NULL) == NULL);
    CHECK(dict_get(d, "a", 1, NULL) == NULL);
    const char *v = dict_get(d, "", 0, &n);
    CHECK(v && n == 5);
    dict_free(d);
}

static void test_many_keys(void) {
    dict *d = dict_new();
    char key[32], val[32];
    const int count = 100000;
    for (int i = 0; i < count; i++) {
        int kl = snprintf(key, sizeof(key), "key:%d", i);
        int vl = snprintf(val, sizeof(val), "%d", i * 7);
        CHECK(dict_set(d, key, (size_t)kl, val, (size_t)vl) == 0);
    }
    CHECK(dict_size(d) == (size_t)count);
    int bad = 0;
    for (int i = 0; i < count; i++) {
        size_t n;
        int kl = snprintf(key, sizeof(key), "key:%d", i);
        int vl = snprintf(val, sizeof(val), "%d", i * 7);
        const char *v = dict_get(d, key, (size_t)kl, &n);
        if (!v || n != (size_t)vl || memcmp(v, val, n) != 0) bad++;
    }
    CHECK(bad == 0);
    for (int i = 0; i < count; i += 2) {
        int kl = snprintf(key, sizeof(key), "key:%d", i);
        dict_del(d, key, (size_t)kl);
    }
    CHECK(dict_size(d) == (size_t)count / 2);
    dict_clear(d);
    CHECK(dict_size(d) == 0);
    CHECK(dict_get(d, "key:1", 5, NULL) == NULL);
    dict_free(d);
}

static void test_expire_bookkeeping(void) {
    dict *d = dict_new();
    dict_set(d, "a", 1, "1", 1);
    CHECK(dict_get_expire(d, "a", 1) == 0);
    CHECK(dict_get_expire(d, "zz", 2) == -1);
    CHECK(dict_set_expire(d, "zz", 2, 100) == 0);
    CHECK(dict_set_expire(d, "a", 1, 100) == 1);
    CHECK(dict_get_expire(d, "a", 1) == 100 && dict_expires(d) == 1);
    CHECK(dict_set_expire(d, "a", 1, 200) == 1 && dict_expires(d) == 1);

    dict_set_keepttl(d, "a", 1, "2", 1);
    CHECK(dict_get_expire(d, "a", 1) == 200);
    dict_set(d, "a", 1, "3", 1);
    CHECK(dict_get_expire(d, "a", 1) == 0 && dict_expires(d) == 0);

    dict_set_expire(d, "a", 1, 300);
    dict_del(d, "a", 1);
    CHECK(dict_expires(d) == 0);
    dict_free(d);
}

static void test_expire_scan(void) {
    dict *d = dict_new();
    char key[32];
    for (int i = 0; i < 1000; i++) {
        int kl = snprintf(key, sizeof(key), "k%d", i);
        dict_set(d, key, (size_t)kl, "v", 1);
        if (i % 3 == 0) dict_set_expire(d, key, (size_t)kl, 50);
        else if (i % 3 == 1) dict_set_expire(d, key, (size_t)kl, 500);
    }
    size_t cursor = 0, deleted = 0;
    for (int round = 0; round < 10000 && dict_size(d) > 666; round++)
        deleted += dict_expire_scan(d, &cursor, 7, 100);
    CHECK(deleted == 334);
    CHECK(dict_size(d) == 666 && dict_expires(d) == 333);
    CHECK(dict_get(d, "k0", 2, NULL) == NULL);
    CHECK(dict_get(d, "k1", 2, NULL) != NULL);
    CHECK(dict_get(d, "k2", 2, NULL) != NULL);
    dict_free(d);
}

static void count_visit(void *ctx, const char *k, size_t kl, const char *v, size_t vl,
                        int64_t exp) {
    (void)k; (void)kl; (void)v; (void)vl;
    size_t *c = ctx;
    c[0]++;
    if (exp) c[1]++;
}

static void test_foreach(void) {
    dict *d = dict_new();
    char key[32];
    for (int i = 0; i < 500; i++) {
        int kl = snprintf(key, sizeof(key), "k%d", i);
        dict_set(d, key, (size_t)kl, "v", 1);
        if (i < 10) dict_set_expire(d, key, (size_t)kl, 1);
    }
    size_t counts[2] = {0, 0};
    dict_foreach(d, count_visit, counts);
    CHECK(counts[0] == 500 && counts[1] == 10);
    dict_free(d);
}

int main(void) {
    RUN(test_set_get);
    RUN(test_overwrite);
    RUN(test_delete);
    RUN(test_binary_and_empty);
    RUN(test_many_keys);
    RUN(test_expire_bookkeeping);
    RUN(test_expire_scan);
    RUN(test_foreach);
    TEST_EXIT();
}
