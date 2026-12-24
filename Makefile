CC ?= cc
CFLAGS ?= -O2 -g
override CFLAGS += -std=c11 -Wall -Wextra -Wpedantic -D_POSIX_C_SOURCE=200809L
LDFLAGS ?=

SRCS = src/server.c src/cmd.c src/aof.c src/dict.c src/proto.c src/buf.c src/util.c
HDRS = $(wildcard src/*.h)
TESTS = tests/test_dict tests/test_proto tests/test_util

all: slatekv bench/slatebench $(TESTS)

slatekv: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS)

tests/test_dict: tests/test_dict.c src/dict.c src/dict.h tests/test.h
	$(CC) $(CFLAGS) -o $@ tests/test_dict.c src/dict.c $(LDFLAGS)

tests/test_proto: tests/test_proto.c src/proto.c src/proto.h tests/test.h
	$(CC) $(CFLAGS) -o $@ tests/test_proto.c src/proto.c $(LDFLAGS)

tests/test_util: tests/test_util.c src/util.c src/util.h tests/test.h
	$(CC) $(CFLAGS) -o $@ tests/test_util.c src/util.c $(LDFLAGS)

bench/slatebench: bench/slatebench.c
	$(CC) $(CFLAGS) -o $@ bench/slatebench.c $(LDFLAGS)

test: $(TESTS)
	@for t in $(TESTS); do echo "== $$t"; ./$$t || exit 1; done

clean:
	rm -f slatekv bench/slatebench $(TESTS)

.PHONY: all test clean
