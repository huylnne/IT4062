# Makefile - BTL IT4062 SPEC v2
# Targets: all (default), test, asan, test-asan, clean. See SPEC 9.2.

CC      := gcc
STD     := -std=c11
WARN    := -Wall -Wextra -Werror
DEFS    := -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64
OPT     := -O2 -g
CFLAGS  := $(STD) $(WARN) $(OPT) $(DEFS) -Icommon
LDFLAGS := -pthread

BUILD   := build
COMMON_SRC  := $(wildcard common/*.c)
TRACKER_SRC := $(wildcard tracker/*.c)
PEER_SRC    := $(wildcard peer/*.c)

COMMON_OBJ  := $(patsubst %.c,$(BUILD)/%.o,$(COMMON_SRC))
TRACKER_OBJ := $(patsubst %.c,$(BUILD)/%.o,$(TRACKER_SRC))
PEER_OBJ    := $(patsubst %.c,$(BUILD)/%.o,$(PEER_SRC))

.PHONY: all test test-slow asan test-asan clean

all: tracker peer tests/unit_test tests/fake_peer tests/fake_tracker

tracker: $(TRACKER_OBJ) $(COMMON_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

peer: $(PEER_OBJ) $(COMMON_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

tests/unit_test: $(BUILD)/tests/unit_test.o $(COMMON_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

tests/fake_peer: $(BUILD)/tests/fake_peer.o $(COMMON_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

tests/fake_tracker: $(BUILD)/tests/fake_tracker.o $(COMMON_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

test: all
	tests/unit_test
	@fail=0; \
	for s in tests/e2e_*.sh; do \
		[ -e "$$s" ] || continue; \
		bash $$s || fail=1; \
	done; \
	exit $$fail

asan:
	$(MAKE) BUILD=build-asan CFLAGS="$(STD) $(WARN) -O0 -g -fsanitize=address,undefined -fno-omit-frame-pointer $(DEFS) -Icommon" LDFLAGS="-pthread -fsanitize=address,undefined" \
		tracker-asan peer-asan tests/unit_test-asan tests/fake_peer-asan tests/fake_tracker-asan

tracker-asan: $(patsubst %.c,build-asan/%.o,$(TRACKER_SRC)) $(patsubst %.c,build-asan/%.o,$(COMMON_SRC))
	$(CC) $(CFLAGS) -o tracker-asan $^ $(LDFLAGS)

peer-asan: $(patsubst %.c,build-asan/%.o,$(PEER_SRC)) $(patsubst %.c,build-asan/%.o,$(COMMON_SRC))
	$(CC) $(CFLAGS) -o peer-asan $^ $(LDFLAGS)

tests/unit_test-asan: build-asan/tests/unit_test.o $(patsubst %.c,build-asan/%.o,$(COMMON_SRC))
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

tests/fake_peer-asan: build-asan/tests/fake_peer.o $(patsubst %.c,build-asan/%.o,$(COMMON_SRC))
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

tests/fake_tracker-asan: build-asan/tests/fake_tracker.o $(patsubst %.c,build-asan/%.o,$(COMMON_SRC))
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

build-asan/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

test-asan: asan
	ASAN_TRACKER=tracker-asan ASAN_PEER=peer-asan tests/unit_test-asan
	@for s in tests/e2e_*.sh; do \
		[ -e "$$s" ] || continue; \
		TRACKER_BIN=./tracker-asan PEER_BIN=./peer-asan bash $$s || exit 1; \
	done

clean:
	rm -rf build build-asan tracker peer tracker-asan peer-asan \
		tests/unit_test tests/fake_peer tests/fake_tracker \
		tests/unit_test-asan tests/fake_peer-asan tests/fake_tracker-asan \
		/tmp/btl-test-*
