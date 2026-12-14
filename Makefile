CC      := gcc
CFLAGS  := -std=c11 -Wall -Wextra -Wpedantic -g -fsanitize=address,undefined -Iinclude
LDFLAGS := -lsqlite3 -lcurl -lncursesw

SRCS    := $(wildcard src/*.c)
OBJS    := $(patsubst src/%.c,build/%.o,$(SRCS))
TARGET  := build/kernrag

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) $(OBJS) $(LDFLAGS) -o $@

build/%.o: src/%.c
	@mkdir -p build
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf build

.PHONY: all clean

install: all
	install -Dm755 build/kernrag $(HOME)/.local/bin/kernrag

test:
	@mkdir -p build
	$(CC) $(CFLAGS) -Iinclude tests/test_patcher.c src/patcher.c -o build/test_patcher
	./build/test_patcher

.PHONY: install test
