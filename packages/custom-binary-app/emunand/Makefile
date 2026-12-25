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

# Kernel module (probe/tripwire). ld -r like the a6400 emunand_guard recipe.
ko: build/a5k_nandguard.ko
build/a5k_nandguard.ko: a5k_nandguard.c a5k_nandguard_mod.S | build
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -O2 -ffreestanding -fno-builtin \
	  -fno-pic -fno-stack-protector -fno-omit-frame-pointer -mapcs-frame \
	  -Wall -c a5k_nandguard.c -o build/a5k_nandguard.o
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -c a5k_nandguard_mod.S -o build/a5k_nandguard_mod.o
	arm-linux-gnueabi-ld -r --build-id=none build/a5k_nandguard.o build/a5k_nandguard_mod.o -o $@
	arm-linux-gnueabi-readelf -S $@ | grep -iE 'modinfo|this_module|symtab'
	file $@

# GUARD build (sinks physical write/erase). Separate output name.
guard: build/a5k_nandguard_sink.ko
build/a5k_nandguard_sink.ko: a5k_nandguard.c a5k_nandguard_mod.S | build
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -O2 -ffreestanding -fno-builtin \
	  -fno-pic -fno-stack-protector -fno-omit-frame-pointer -mapcs-frame \
	  -DA5K_GUARD_SINK -Wall -c a5k_nandguard.c -o build/a5k_nandguard_sink.o
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -c a5k_nandguard_mod.S -o build/a5k_nandguard_mod.o
	arm-linux-gnueabi-ld -r --build-id=none build/a5k_nandguard_sink.o build/a5k_nandguard_mod.o -o $@
	arm-linux-gnueabi-readelf -s $@ | grep UND
	file $@

# COW guard (production design: block-layer CoW read-overlay).
cow: build/a5k_nandguard_cow.ko
build/a5k_nandguard_cow.ko: a5k_nandguard.c a5k_nandguard_mod.S | build
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -O2 -ffreestanding -fno-builtin \
	  -fno-pic -fno-stack-protector -fno-omit-frame-pointer -mapcs-frame \
	  -DA5K_GUARD_COW -Wall -c a5k_nandguard.c -o build/a5k_nandguard_cow.o
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -c a5k_nandguard_mod.S -o build/a5k_nandguard_mod.o
	arm-linux-gnueabi-ld -r --build-id=none build/a5k_nandguard_cow.o build/a5k_nandguard_mod.o -o $@
	arm-linux-gnueabi-readelf -s $@ | grep UND
	file $@

# SHADOW guard (production design: FTL physical page-shadow, docs/RE/boot/0008).
shadow: build/a5k_nandguard_shadow.ko
build/a5k_nandguard_shadow.ko: a5k_nandguard.c a5k_nandguard_mod.S | build
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -O2 -ffreestanding -fno-builtin \
	  -fno-pic -fno-stack-protector -fno-omit-frame-pointer -mapcs-frame \
	  -DA5K_GUARD_SHADOW -Wall -c a5k_nandguard.c -o build/a5k_nandguard_shadow.o
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -c a5k_nandguard_mod.S -o build/a5k_nandguard_mod.o
	arm-linux-gnueabi-ld -r --build-id=none build/a5k_nandguard_shadow.o build/a5k_nandguard_mod.o -o $@
	arm-linux-gnueabi-readelf -s $@ | grep UND
	file $@

# SHADOW guard + GAP E SD write-back (durability, docs/RE/boot/0014 §7). Separate
# output name; the production SHADOW .ko above is left byte-identical (no SDBACK).
sdback: build/a5k_nandguard_sdback.ko
build/a5k_nandguard_sdback.ko: a5k_nandguard.c a5k_nandguard_mod.S | build
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -O2 -ffreestanding -fno-builtin \
	  -fno-pic -fno-stack-protector -fno-omit-frame-pointer -mapcs-frame \
	  -DA5K_GUARD_SHADOW -DA5K_GUARD_SDBACK -Wall -c a5k_nandguard.c -o build/a5k_nandguard_sdback.o
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -c a5k_nandguard_mod.S -o build/a5k_nandguard_mod.o
	arm-linux-gnueabi-ld -r --build-id=none build/a5k_nandguard_sdback.o build/a5k_nandguard_mod.o -o $@
	arm-linux-gnueabi-readelf -s $@ | grep UND
	file $@

# SHADOW guard + on-device heartbeat/overflow observability (boot/0014 §9 GAP G).
# Separate output name; the production SHADOW .ko above stays byte-identical.
# Override the cadence with e.g. `make hb A5K_HB_EVERY=16`.
A5K_HB_EVERY ?=
hb: build/a5k_nandguard_hb.ko
build/a5k_nandguard_hb.ko: a5k_nandguard.c a5k_nandguard_mod.S | build
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -O2 -ffreestanding -fno-builtin \
	  -fno-pic -fno-stack-protector -fno-omit-frame-pointer -mapcs-frame \
	  -DA5K_GUARD_SHADOW -DA5K_GUARD_HEARTBEAT \
	  $(if $(A5K_HB_EVERY),-DA5K_HB_EVERY=$(A5K_HB_EVERY)u,) \
	  -Wall -c a5k_nandguard.c -o build/a5k_nandguard_hb.o
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -c a5k_nandguard_mod.S -o build/a5k_nandguard_mod.o
	arm-linux-gnueabi-ld -r --build-id=none build/a5k_nandguard_hb.o build/a5k_nandguard_mod.o -o $@
	arm-linux-gnueabi-readelf -s $@ | grep UND
	file $@

# Host unit test for the SHADOW core logic (runs on x86-64, no QEMU).
shtest: build/test_shadow
	./build/test_shadow
build/test_shadow: test_shadow.c a5k_nandguard.c | build
	cc -O1 -g -Wall -Wno-unused-function -DA5K_GUARD_SHADOW -DA5K_SHADOW_HOSTTEST \
	  -o $@ test_shadow.c
	file $@

# Host unit test for the NOHOT resume-vector check (a5k_nohot.h), runs on x86-64, no QEMU.
nohottest: build/test_nohot
	./build/test_nohot
build/test_nohot: test_nohot.c a5k_nohot.h | build
	cc -O1 -g -Wall -Wno-unused-function -o $@ test_nohot.c
	file $@

# FAT/exFAT raw file->LBA resolver (SD-VDisk backing).
vdisk: build/vdisk_fat
build/vdisk_fat: vdisk_fat.c | build
	$(CC) $(CFLAGS) -std=gnu99 -o $@ vdisk_fat.c
	file $@

# DEVICE build: shadow + heartbeat + STRICT (all-or-nothing install with byte-identity against
# the stock lld.ko, + ldec_write fail-closed tripwire). This is the ONLY target meant for a real
# camera (docs/RE/boot/0016). `devbad` = the same with one expected word wrong (negative test:
# insmod must refuse and patch nothing).
dev: build/a5k_nandguard_dev.ko
build/a5k_nandguard_dev.ko: a5k_nandguard.c a5k_nandguard_mod.S | build
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -O2 -ffreestanding -fno-builtin \
	  -fno-pic -fno-stack-protector -fno-omit-frame-pointer -mapcs-frame \
	  -DA5K_GUARD_SHADOW -DA5K_GUARD_HEARTBEAT -DA5K_GUARD_STRICT -DA5K_NO_UNLOAD $(DEVX) \
	  $(if $(A5K_HB_EVERY),-DA5K_HB_EVERY=$(A5K_HB_EVERY)u,) \
	  -Wall -c a5k_nandguard.c -o build/a5k_nandguard_dev.o
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -DA5K_NO_UNLOAD -c a5k_nandguard_mod.S -o build/a5k_nandguard_mod_perm.o
	arm-linux-gnueabi-ld -r --build-id=none build/a5k_nandguard_dev.o build/a5k_nandguard_mod_perm.o -o $@
	arm-linux-gnueabi-readelf -s $@ | grep UND
	@# build-time assertion: the device module must have NO exit pointer and NO teardown symbol
	@if arm-linux-gnueabi-readelf -r $@ | grep -q cleanup_module; then echo "FATAL: dev build is removable"; rm -f $@; exit 1; fi
	@if arm-linux-gnueabi-nm $@ | grep -q cleanup_module; then echo "FATAL: dev build has teardown code"; rm -f $@; exit 1; fi
	@echo "dev: non-removable OK (no cleanup_module reloc/symbol)"
	file $@
devbad:
	$(MAKE) -B dev DEVX=-DA5K_STRICT_SELFTEST_BAD
	mv build/a5k_nandguard_dev.ko build/a5k_nandguard_devbad.ko

# emuNAND proper: SD-card page store (direct-mapped, cannot overflow) + STRICT + non-removable.
# docs/RE/boot/0017. SDS_BASE_LBA is the default extent LBA; the deploy tool patches the
# "A5KCFG01" config word in a copy of the .ko with the real LBA of the store file.
# EMUX = extra -D flags for TEST builds only (e.g. the docs/RE/boot/0026 power-cut test knobs);
# empty by default, so the production build is unchanged.
EMUX ?=
emunand: build/a5k_emunand.ko
build/a5k_emunand.ko: a5k_nandguard.c a5k_nohot.h a5k_nandguard_mod.S | build
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -O2 -ffreestanding -fno-builtin \
	  -fno-pic -fno-stack-protector -fno-omit-frame-pointer -mapcs-frame \
	  -DA5K_GUARD_SHADOW -DA5K_GUARD_HEARTBEAT -DA5K_GUARD_STRICT -DA5K_NO_UNLOAD -DA5K_GUARD_SDSTORE $(EMUX) \
	  $(if $(A5K_HB_EVERY),-DA5K_HB_EVERY=$(A5K_HB_EVERY)u,) \
	  -Wall -c a5k_nandguard.c -o build/a5k_emunand.o
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -DA5K_NO_UNLOAD -c a5k_nandguard_mod.S -o build/a5k_nandguard_mod_perm.o
	arm-linux-gnueabi-ld -r --build-id=none build/a5k_emunand.o build/a5k_nandguard_mod_perm.o -o $@
	arm-linux-gnueabi-readelf -s $@ | grep UND
	@if arm-linux-gnueabi-nm $@ | grep -q cleanup_module; then echo "FATAL: emunand build has teardown code"; rm -f $@; exit 1; fi
	@echo "emunand: non-removable OK"

# a5kstore plus the card commands of launcher/REPLACE.SH. Dynamic: it loads the native media library.
boottool: build/a5kboot
build/a5kboot: tools/a5kboot.c tools/a5kstore.c | build
	$(CC) -march=armv7-a -D_LARGEFILE64_SOURCE -U_FORTIFY_SOURCE -O2 -Wall -o $@ tools/a5kboot.c -ldl -lrt
	@if arm-linux-gnueabi-readelf -V $@ | grep -o 'GLIBC_[0-9.]*' | grep -vx 'GLIBC_2\.4'; then echo "FATAL: needs more than GLIBC_2.4"; rm -f $@; exit 1; fi
	@echo "a5kboot: GLIBC_2.4 only"

# One-shot Backup RAM reload (docs/RE/boot/0020). init always fails -> never stays loaded.
bkreload: build/a5k_bkreload.ko
build/a5k_bkreload.ko: a5k_bkreload.c a5k_bkreload_mod.S | build
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -O2 -ffreestanding -fno-builtin \
	  -fno-pic -fno-stack-protector -fno-omit-frame-pointer -mapcs-frame \
	  -Wall -c a5k_bkreload.c -o build/a5k_bkreload.o
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -c a5k_bkreload_mod.S -o build/a5k_bkreload_mod.o
	arm-linux-gnueabi-ld -r --build-id=none build/a5k_bkreload.o build/a5k_bkreload_mod.o -o $@
	arm-linux-gnueabi-readelf -s $@ | grep UND

# One-shot pm.sus_error check modules (docs/RE/boot/0025 "smallest safe camera check", 0026 s2).
# Same identity checks as the guard's NOHOT arming (a5k_nohot.h). init always fails -> never stays
# loaded. a5k_nohotprobe.ko sets the word to 1, a5k_nohotpeek.ko only reads it, a5k_nohotclear.ko
# sets it to 0; a5k_nohotprobe_bad.ko = negative test (one expected word wrong: must refuse).
NOHOT_CC = $(CC) -marm -march=armv7-a -mfloat-abi=soft -O2 -ffreestanding -fno-builtin \
	  -fno-pic -fno-stack-protector -fno-omit-frame-pointer -mapcs-frame -Wall
nohotprobe: build/a5k_nohotprobe.ko build/a5k_nohotpeek.ko build/a5k_nohotclear.ko build/a5k_nohotprobe_bad.ko
build/a5k_nohotprobe_mod.o: a5k_nohotprobe_mod.S | build
	$(CC) -marm -march=armv7-a -mfloat-abi=soft -c a5k_nohotprobe_mod.S -o $@
build/a5k_nohotprobe.ko: a5k_nohotprobe.c a5k_nohot.h build/a5k_nohotprobe_mod.o
	$(NOHOT_CC) -c a5k_nohotprobe.c -o build/a5k_nohotprobe.o
	arm-linux-gnueabi-ld -r --build-id=none build/a5k_nohotprobe.o build/a5k_nohotprobe_mod.o -o $@
	arm-linux-gnueabi-readelf -s $@ | grep UND
build/a5k_nohotpeek.ko: a5k_nohotprobe.c a5k_nohot.h build/a5k_nohotprobe_mod.o
	$(NOHOT_CC) -DA5K_NOHOT_PEEK -c a5k_nohotprobe.c -o build/a5k_nohotpeek.o
	arm-linux-gnueabi-ld -r --build-id=none build/a5k_nohotpeek.o build/a5k_nohotprobe_mod.o -o $@
build/a5k_nohotclear.ko: a5k_nohotprobe.c a5k_nohot.h build/a5k_nohotprobe_mod.o
	$(NOHOT_CC) -DA5K_NOHOT_CLEAR -c a5k_nohotprobe.c -o build/a5k_nohotclear.o
	arm-linux-gnueabi-ld -r --build-id=none build/a5k_nohotclear.o build/a5k_nohotprobe_mod.o -o $@
build/a5k_nohotprobe_bad.ko: a5k_nohotprobe.c a5k_nohot.h build/a5k_nohotprobe_mod.o
	$(NOHOT_CC) -DA5K_NOHOT_SELFTEST_BAD -c a5k_nohotprobe.c -o build/a5k_nohotprobe_bad.o
	arm-linux-gnueabi-ld -r --build-id=none build/a5k_nohotprobe_bad.o build/a5k_nohotprobe_mod.o -o $@
