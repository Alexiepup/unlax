# LaxFS core: portable C, no operating-system service in the core (DESIGN.md 2A).
# Tests run on the host; `make test` builds and runs them.

CC      ?= cc
CFLAGS  ?= -O2 -g
WARN    := -std=c99 -Wall -Wextra -Werror -pedantic
CPPFLAGS := -I include
SAN     ?=   # e.g. make test SAN="-fsanitize=address,undefined"

BUILD   := build
CORE    := $(BUILD)/crc32c.o
TESTS   := $(BUILD)/test_crc32c

.PHONY: all test clean

all: $(CORE)

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) -c $< -o $@

$(BUILD)/test_%: tests/test_%.c $(CORE) | $(BUILD)
	$(CC) $(WARN) $(CFLAGS) $(SAN) $(CPPFLAGS) $< $(CORE) -o $@

$(BUILD):
	mkdir -p $@

test: $(BUILD)/test_crc32c
	$(BUILD)/test_crc32c

clean:
	rm -rf $(BUILD)
