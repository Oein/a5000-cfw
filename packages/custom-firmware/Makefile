# Build inside the established a5k-cross container.
ARM_CC ?= arm-linux-gnueabi-gcc
REPLACEMENT_FLAGS = -DLAUNCHER_TRACE -DOSAL_ENGINE_THREAD -DSELF_GATE \
	-DPREAPPFW_INIT -DAPPFW_INIT -DPUSHEV_TEST -DMEDIA_STACK \
	-DMEDIA_SALVAGE_TEST -DMEDIA_FUSE_TEST -DINFRA_LANC_STARTUP \
	-DSD_GUARD_STARTUP_TEST -DCAMERA_BACKGROUND_STARTUP \
	-DROOT_POWER_VIEW_TEST -DMEDIA_POWER_MANAGER_STARTUP \
	-DREPLACEMENT_UI_TEST -DSTLREC_TEST='"view/STLREC"'

# The camera's C library ends at GLIBC_2.4 symbol versions for these programs.
CHECK_GLIBC = @if arm-linux-gnueabi-readelf -V $@ | grep -o 'GLIBC_[0-9.]*' | grep -vx 'GLIBC_2\.4'; then \
	echo "FATAL: $@ needs more than GLIBC_2.4"; rm -f $@; exit 1; fi

.PHONY: replacement replacement-enroll replacement-shutdown replacement-enroll-shutdown
replacement: build/engine_host-replacement
replacement-enroll: build/engine_host-replacement-enroll
replacement-shutdown: build/engine_host-replacement-shutdown
replacement-enroll-shutdown: build/engine_host-replacement-enroll-shutdown

build/engine_host-replacement-enroll: REPLACEMENT_FLAGS += -DSD_GUARD_ENROLL_TEST
build/engine_host-replacement build/engine_host-replacement-enroll: src/engine_host.c Makefile
	mkdir -p $(@D)
	$(ARM_CC) -O2 -Wall -Wextra $(REPLACEMENT_FLAGS) $< -o $@ -ldl -lrt -lpthread
	$(CHECK_GLIBC)

# Opt-in NOHOT lever and idle-timer shutdown for SD-guarded emulator fixtures.
# A wake starts the stock cold loader. Guarded HOT resume is still open.
build/engine_host-replacement-enroll-shutdown: SHUTDOWN_FLAGS = -DSD_GUARD_ENROLL_TEST
build/engine_host-replacement-shutdown build/engine_host-replacement-enroll-shutdown: src/engine_host.c src/native_shutdown.c src/native_shutdown.h src/native_services.c src/native_services.h src/native_shutdown.exports Makefile
	mkdir -p $(@D)
	$(ARM_CC) -std=gnu99 -O2 -Wall -Wextra $(REPLACEMENT_FLAGS) -DNATIVE_MECHANICAL_SHUTDOWN -DGS_INIT -DNATIVE_SERVICES $(SHUTDOWN_FLAGS) $(filter %.c,$^) -s -Wl,--dynamic-list=src/native_shutdown.exports -o $@ -ldl -lrt -lpthread
	$(CHECK_GLIBC)
