# EMULATOR PROTOTYPE (docs/RE/boot/0033). Freestanding module, no kernel tree needed.
CC = arm-linux-gnueabi-gcc
LD = arm-linux-gnueabi-ld
OUT ?= build
CFLAGS = -marm -march=armv7-a -mfloat-abi=soft -O2 -ffreestanding -fno-builtin -fno-pic \
	-fno-stack-protector -fno-omit-frame-pointer -Wall $(DEFS)

$(OUT)/a5k_handover.ko: a5k_handover.c a5k_handover_stub.S ../../../custom-binary-app/emunand/a5k_nohot.h
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -c a5k_handover.c -o $(OUT)/c.o
	$(CC) $(CFLAGS) -c a5k_handover_stub.S -o $(OUT)/s.o
	$(LD) -r --build-id=none $(OUT)/c.o $(OUT)/s.o -o $@
