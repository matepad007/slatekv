#include <limits.h>
#include <string.h>

#include "../src/util.h"
#include "test.h"

static int gm(const char *pat, const char *s) {
    return glob_match(pat, strlen(pat), s, strlen(s));
}

static void test_glob_basic(void) {
    CHECK(gm("*", ""));
    CHECK(gm("*", "anything"));
    CHECK(gm("user:*", "user:42"));
    CHECK(!gm("user:*", "session:42"));
    CHECK(gm("h?llo", "hello") && gm("h?llo", "hallo"));
    CHECK(!gm("h?llo", "hllo"));
    CHECK(gm("*:*:*", "a:b:c"));
    CHECK(!gm("*:*:*", "a:b"));
    CHECK(gm("a*b*c", "aXXbYYc"));
    CHECK(!gm("a*b*c", "aXXbYY"));
    CHECK(gm("**a", "bbba"));
    CHECK(gm("", ""));
    CHECK(!gm("", "x"));
}

static void test_glob_classes(void) {
    CHECK(gm("h[ae]llo", "hello") && gm("h[ae]llo", "hallo"));
    CHECK(!gm("h[ae]llo", "hillo"));
    CHECK(gm("h[^e]llo", "hallo") && !gm("h[^e]llo", "hello"));
    CHECK(gm("[a-c]x", "bx") && !gm("[a-c]x", "dx"));
    CHECK(gm("[c-a]x", "bx"));
    CHECK(gm("[]]", "]"));
    CHECK(gm("[a-]", "-"));
    CHECK(gm("[abc", "[abc"));
}

static void test_glob_escapes(void) {
    CHECK(gm("a\\*b", "a*b") && !gm("a\\*b", "aXb"));
    CHECK(gm("\\?", "?") && !gm("\\?", "x"));
    CHECK(gm("a\\", "a\\"));
    CHECK(gm("[\\]]", "]"));
}

static void test_glob_pathological(void) {
    char s[4096], p[256];
    memset(s, 'a', sizeof(s) - 1);
    s[sizeof(s) - 1] = '\0';
    size_t n = 0;
    for (int i = 0; i < 60; i++) {
        p[n++] = 'a';
        p[n++] = '*';
    }
    p[n++] = 'b';
    p[n] = '\0';
    CHECK(!gm(p, s));
}

static int pl(const char *s, long long *v) { return parse_ll(s, strlen(s), v); }

static void test_parse_ll(void) {
    long long v;
    CHECK(pl("0", &v) == 0 && v == 0);
    CHECK(pl("123", &v) == 0 && v == 123);
    CHECK(pl("-45", &v) == 0 && v == -45);
    CHECK(pl("9223372036854775807", &v) == 0 && v == LLONG_MAX);
    CHECK(pl("-9223372036854775808", &v) == 0 && v == LLONG_MIN);
    CHECK(pl("9223372036854775808", &v) == -1);
    CHECK(pl("-9223372036854775809", &v) == -1);
    CHECK(pl("", &v) == -1);
    CHECK(pl("-", &v) == -1);
    CHECK(pl("-0", &v) == -1);
    CHECK(pl("007", &v) == -1);
    CHECK(pl(" 1", &v) == -1);
    CHECK(pl("1 ", &v) == -1);
    CHECK(pl("+1", &v) == -1);
    CHECK(pl("1e3", &v) == -1);
}

int main(void) {
    RUN(test_glob_basic);
    RUN(test_glob_classes);
    RUN(test_glob_escapes);
    RUN(test_glob_pathological);
    RUN(test_parse_ll);
    TEST_EXIT();
}
