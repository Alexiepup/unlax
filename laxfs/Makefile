# LaxFS core: portable C, no operating-system service in the core (DESIGN.md 2A).
# Tests run on the host; `make test` builds and runs them.

CC      ?= cc
CFLAGS  ?= -O2 -g
WARN    := -std=c99 -Wall -Wextra -Werror -pedantic
CPPFLAGS := -I include
SAN     ?=   # e.g. make test SAN="-fsanitize=address,undefined"

BUILD   := build
CORE    := $(BUILD)/crc32c.o $(BUILD)/format.o $(BUILD)/alloc.o

.PHONY: all test clean

all: $(CORE)

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) -c $< -o $@

$(BUILD)/test_%: tests/test_%.c $(CORE) | $(BUILD)
	$(CC) $(WARN) $(CFLAGS) $(SAN) $(CPPFLAGS) $< $(CORE) -o $@

$(BUILD):
	mkdir -p $@

TEST_BINS := $(BUILD)/test_crc32c $(BUILD)/test_format $(BUILD)/test_alloc

test: $(TEST_BINS)
	@for t in $(TEST_BINS); do $$t || exit 1; done

clean:
	rm -rf $(BUILD)
