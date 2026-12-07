CC = cc
CFLAGS = -std=c17 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Wpedantic -O2

all: bin/table bin/philosopher bin/observer

bin/%: src/%.c src/net.c src/net.h | bin
	$(CC) $(CFLAGS) $< src/net.c -o $@

bin:
	mkdir -p $@

test: all
	python3 tests/run_tests.py

clean:
	rm -rf bin

.PHONY: all test clean
