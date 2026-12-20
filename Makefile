# Gallium Loader: native build for a PC / the device. The image build compiles src/gallium.c itself (see GallaOS' gallium.mk).
CC      ?= cc
CFLAGS  ?= -O3 -Wall -Wextra -ffunction-sections -fdata-sections
SDL_CFLAGS := $(shell pkg-config --cflags sdl2 2>/dev/null || sdl2-config --cflags 2>/dev/null)
SDL_LIBS   := $(shell pkg-config --libs sdl2 2>/dev/null || sdl2-config --libs 2>/dev/null)
PREFIX  ?= /usr

all: build/gallium

build/gallium: src/gallium.c include/libretro.h
	@mkdir -p build
	$(CC) $(CFLAGS) -Iinclude $(SDL_CFLAGS) -o $@ src/gallium.c $(SDL_LIBS) -ldl -lm -lz -Wl,--gc-sections

test: build/gallium
	sh test/run.sh build/test

install: all
	install -D -m 0755 build/gallium $(DESTDIR)$(PREFIX)/bin/gallium

clean:
	rm -rf build
.PHONY: all test install clean
