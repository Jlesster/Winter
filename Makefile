.PHONY: all clean setup compile install test

all: compile

clean:
	rm -rf builddir

setup:
	meson setup builddir

compile:
	meson compile -C builddir

install:
	sudo meson install -C builddir

test:
	meson test -C builddir
