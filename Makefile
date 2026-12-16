# Relish Loader: native build for a PC / the device. The image build compiles src/relish.c itself (see GallaOS' relish.mk).
CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -ffunction-sections -fdata-sections
SDL_CFLAGS := $(shell pkg-config --cflags sdl2 2>/dev/null || sdl2-config --cflags 2>/dev/null)
SDL_LIBS   := $(shell pkg-config --libs sdl2 2>/dev/null || sdl2-config --libs 2>/dev/null)
PREFIX  ?= /usr

all: build/relish

build/relish: src/relish.c include/libretro.h
	@mkdir -p build
	$(CC) $(CFLAGS) -Iinclude $(SDL_CFLAGS) -o $@ src/relish.c $(SDL_LIBS) -ldl -lm -Wl,--gc-sections

test: build/relish
	sh test/run.sh build/test

install: all
	install -D -m 0755 build/relish $(DESTDIR)$(PREFIX)/bin/relish

clean:
	rm -rf build
.PHONY: all test install clean
