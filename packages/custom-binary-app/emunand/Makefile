# Build with: docker run --rm -v "$PWD":/work a5k-cross make -C /work/emunand
CC := arm-linux-gnueabi-gcc
CFLAGS := -march=armv7-a -O2 -Wall -static
all: build/loop_attach
build:
	mkdir -p build
build/loop_attach: loop_attach.c | build
	$(CC) $(CFLAGS) -o $@ loop_attach.c
	file $@
clean:
	rm -rf build
