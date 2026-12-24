#include <string.h>

#include "../src/proto.h"
#include "test.h"

#define ARG_IS(req, i, s) \
    ((req).argl[i] == strlen(s) && memcmp((req).argv[i], (s), strlen(s)) == 0)

static void test_multibulk(void) {
    const char *in = "*3\r\n$3\r\nSET\r\n$3\r\nkey\r\n$5\r\nvalue\r\n";
    request r;
    const char *err = NULL;
    long n = proto_parse(in, strlen(in), &r, &err);
    CHECK(n == (long)strlen(in));
    CHECK(r.argc == 3);
    CHECK(ARG_IS(r, 0, "SET") && ARG_IS(r, 1, "key") && ARG_IS(r, 2, "value"));
}

static void test_partial(void) {
    const char *in = "*2\r\n$4\r\nECHO\r\n$11\r\nhello world\r\n";
    size_t len = strlen(in);
    request r;
    const char *err = NULL;
    int bad = 0;
    for (size_t i = 0; i < len; i++)
        if (proto_parse(in, i, &r, &err) != 0) bad++;
    CHECK(bad == 0);
    CHECK(proto_parse(in, len, &r, &err) == (long)len);
    CHECK(r.argc == 2 && ARG_IS(r, 1, "hello world"));
}

static void test_pipelined(void) {
    const char *in = "*1\r\n$4\r\nPING\r\n*2\r\n$3\r\nGET\r\n$1\r\nk\r\n";
    request r;
    const char *err = NULL;
    long n = proto_parse(in, strlen(in), &r, &err);
    CHECK(n == 14 && r.argc == 1 && ARG_IS(r, 0, "PING"));
    long m = proto_parse(in + n, strlen(in) - (size_t)n, &r, &err);
    CHECK(m > 0 && r.argc == 2 && ARG_IS(r, 1, "k"));
}

static void test_binary_bulk(void) {
    const char in[] = "*1\r\n$4\r\na\r\nb\r\n";
    request r;
    const char *err = NULL;
    CHECK(proto_parse(in, sizeof(in) - 1, &r, &err) == (long)sizeof(in) - 1);
    CHECK(r.argc == 1 && r.argl[0] == 4 && memcmp(r.argv[0], "a\r\nb", 4) == 0);
}

static void test_inline(void) {
    const char *in = "  set  foo\tbar \r\n";
    request r;
    const char *err = NULL;
    CHECK(proto_parse(in, strlen(in), &r, &err) == (long)strlen(in));
    CHECK(r.argc == 3 && ARG_IS(r, 0, "set") && ARG_IS(r, 2, "bar"));

    CHECK(proto_parse("\n", 1, &r, &err) == 1 && r.argc == 0);
    CHECK(proto_parse("PING", 4, &r, &err) == 0);
}

static void test_errors(void) {
    request r;
    const char *err;
    const char *cases[] = {
        "*x\r\n",
        "*1\r\n:3\r\n",
        "*1\r\n$-1\r\n",
        "*1\r\n$3\r\nabcd\r\n",
        "*1\r\n$abc\r\n",
        "*65\r\n",
        "*1\r\n$99999999999\r\n",
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        err = NULL;
        long n = proto_parse(cases[i], strlen(cases[i]), &r, &err);
        CHECK(n == -1 && err != NULL);
    }
}

static void test_oversized_inline(void) {
    static char buf[PROTO_MAX_INLINE + 10];
    memset(buf, 'a', sizeof(buf));
    request r;
    const char *err = NULL;
    CHECK(proto_parse(buf, sizeof(buf), &r, &err) == -1);
}

int main(void) {
    RUN(test_multibulk);
    RUN(test_partial);
    RUN(test_pipelined);
    RUN(test_binary_bulk);
    RUN(test_inline);
    RUN(test_errors);
    RUN(test_oversized_inline);
    TEST_EXIT();
}
