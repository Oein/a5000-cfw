# EMULATOR PROTOTYPE (docs/RE/boot/0033). Freestanding modules, no kernel tree needed.
CC = arm-linux-gnueabi-gcc
LD = arm-linux-gnueabi-ld
STRIP = arm-linux-gnueabi-strip
OUT ?= build
SCRIPT ?= a5k_autorun.sh
NOHOT = ../../../custom-binary-app/emunand/a5k_nohot.h
CFLAGS = -marm -march=armv7-a -mfloat-abi=soft -O2 -ffreestanding -fno-builtin -fno-pic \
	-fno-stack-protector -fno-omit-frame-pointer -Wall $(DEFS)

$(OUT)/a5k_handover.ko: a5k_handover.c a5k_handover_stub.S $(SCRIPT) $(OUT)/a5k_early.ko
	$(CC) $(CFLAGS) -c a5k_handover.c -o $(OUT)/c.o
	$(CC) $(CFLAGS) -Wa,-I$(OUT) -DSCRIPT='"$(SCRIPT)"' -c a5k_handover_stub.S -o $(OUT)/s.o
	$(LD) -r --build-id=none $(OUT)/c.o $(OUT)/s.o -o $@

$(OUT)/a5k_early.ko: a5k_early.c a5k_early_mod.S $(NOHOT)
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -c a5k_early.c -o $(OUT)/ec.o
	$(CC) $(CFLAGS) -c a5k_early_mod.S -o $(OUT)/es.o
	$(LD) -r --build-id=none $(OUT)/ec.o $(OUT)/es.o -o $@
	$(STRIP) --strip-unneeded -R .comment -R .ARM.attributes $@
