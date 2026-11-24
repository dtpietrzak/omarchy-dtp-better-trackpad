CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu11 -Wall -Wextra -Wno-unused-parameter $(shell pkg-config --cflags libevdev libinput)
LDLIBS += $(shell pkg-config --libs libevdev libinput) -lm

BIN = build/omarchy-dtp-inertiad
TEST = build/test_momentum

all: $(BIN)

build:
	mkdir -p build

$(BIN): src/inertiad.c src/momentum.c src/config.c src/stats.c src/momentum.h src/config.h src/stats.h | build
	$(CC) $(CFLAGS) -o $@ src/inertiad.c src/momentum.c src/config.c src/stats.c $(LDLIBS)

$(TEST): tests/test_momentum.c src/momentum.c src/config.c src/stats.c src/momentum.h src/config.h src/stats.h | build
	$(CC) $(CFLAGS) -o $@ tests/test_momentum.c src/momentum.c src/config.c src/stats.c -lm

test: $(TEST) $(BIN)
	./$(TEST)
	bash tests/cli-test.sh

clean:
	rm -rf build

.PHONY: all test clean
