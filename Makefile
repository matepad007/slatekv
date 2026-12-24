CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic -D_POSIX_C_SOURCE=200809L
LDFLAGS ?=

TESTS = tests/test_dict

all: $(TESTS)

tests/test_dict: tests/test_dict.c src/dict.c src/dict.h tests/test.h
	$(CC) $(CFLAGS) -o $@ tests/test_dict.c src/dict.c $(LDFLAGS)

test: $(TESTS)
	@for t in $(TESTS); do echo "== $$t"; ./$$t || exit 1; done

clean:
	rm -f $(TESTS)

.PHONY: all test clean
