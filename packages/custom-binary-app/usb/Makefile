# a5kusbx.so - custom USB command channel (ext-cmd plug-in injected into im.elf).
# Build (glibc ARM, docker image a5k-cross):
#   docker run --rm -v "$PWD/packages/custom-binary-app":/work a5k-cross make -C /work/usb
# Deploy (RAM only): copy a5kusbx.so to /android/a5k/, then
#   a5kinject $(pidof im.elf) /android/a5k/a5kusbx.so c37cc
CROSS   ?= arm-linux-gnueabi-
CC      := $(CROSS)gcc
CFLAGS  := -std=gnu99 -O2 -fPIC -Wall -Wextra -Wno-unused-parameter -fno-stack-protector \
           -march=armv7-a -mthumb -mfpu=vfpv3-d16 -mfloat-abi=softfp
# a running im.elf keeps a loaded copy by soname: give a rebuilt copy a new NAME to re-inject it
NAME    ?= a5kusbx
LDFLAGS := -shared -Wl,--hash-style=sysv -Wl,-soname,$(NAME).so
OUT     := build

all: $(OUT)/$(NAME).so

$(OUT)/$(NAME).so: a5kusbx.c remote_panel.h Makefile
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ a5kusbx.c -ldl -lpthread

clean:
	rm -rf $(OUT)

.PHONY: all clean
