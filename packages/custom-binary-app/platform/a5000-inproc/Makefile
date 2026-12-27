# a5000 in-process backend -> a5kinproc.so (route (b), loaded into im.elf).
#
# Builds the platform-agnostic uicore sources + the in-process adapters into one
# glibc ARM shared object. im.elf is glibc (/lib/ld-2.11.2.so), so this uses the
# a5k-cross (glibc) toolchain, NOT bionic. The C++ runtime is linked STATICALLY
# (-static-libstdc++ -static-libgcc) so the .so has no libstdc++ NEEDED to satisfy
# on the guest -- only libc/libpthread/libm, which im.elf already has.
#
# Run inside docker: make            (image a5k-cross)
# Wrapper:           ../../build.sh a5000-inproc
NATIVE  := ../..
UICORE  := $(NATIVE)/uicore
CXX     := arm-linux-gnueabi-g++
CC      := arm-linux-gnueabi-gcc
ARCH    := -march=armv7-a -mthumb -mfpu=vfpv3-d16 -mfloat-abi=softfp
CXXFLAGS := $(ARCH) -Os -Wall -fPIC -fno-exceptions -fno-rtti -fno-stack-protector \
            -U_FORTIFY_SOURCE -DUICORE_ASSETS_MMAP \
            -I$(UICORE)/include -I. -MMD -MP
# -MMD -MP: emit header dependency files (.d) next to each object and include them below.
# Without this a header-only change (e.g. the Canvas layout in uicore/canvas.h) left the
# objects that include it STALE: on 2026-11-19 canvas.o/gfx.o kept the pre-per-row-dirty Canvas
# while app.o/display_rigel.o used the new one, so present() saw every row as clean and the
# panel only updated on the 16th-present safety sweep (the real-device "render cadence" bug,
# docs/RE/display/0005 §8.10).
# Debug build: make DEBUG=1 -> -DA5K_DEBUG (in-app dbgcmd/dbgout channel), separate output dir.
ifeq ($(DEBUG),1)
CXXFLAGS += -DA5K_DEBUG
OUT := build-debug
else
OUT := build
endif
# SONAME is overridable so a no-reboot re-inject gets a FRESH dlopen+constructor.
# (constructor-once is keyed on DT_SONAME per-process; a new filename with the same
# soname returns the already-loaded lib and does NOT re-run init. Build device-test
# iterations with e.g. `make SONAME=a5kinproc_d1.so`.)
SONAME ?= a5kinproc.so
LDFLAGS := $(ARCH) -shared -fPIC -static-libstdc++ -static-libgcc \
           -Wl,--hash-style=sysv -Wl,-soname,$(SONAME)
LDLIBS  := -lpthread -lm

OBJDIR  := $(OUT)/obj
TARGETSO:= $(OUT)/a5kinproc.so
# one-shot engine resync after the emuNAND reload (resync_main.cpp, docs/RE/settings/0005)
RESYNCSO:= $(OUT)/a5kresync.so

# uicore core (compiled here with -fPIC; the committed libuicore.a is non-PIC).
UICORE_SRCS := \
  src/action.cpp src/keymap.cpp src/keymap_shoot.cpp src/log.cpp src/canvas.cpp src/app.cpp \
  src/screen_test.cpp src/gfx/assets_loader.cpp src/gfx/gfx.cpp \
  src/model/catalog.cpp src/model/catalog_gen.cpp src/model/camera_model.cpp \
  src/ui/screens/shooting_osd.cpp src/ui/screens/menu_cascade.cpp src/ui/screens/key_config.cpp src/ui/screens/tuning.cpp src/ui/screens/operation.cpp src/ui/screens/editors.cpp src/ui/screens/wireless.cpp src/ui/screens/link.cpp src/ui/screens/apps.cpp src/ui/screens/faces.cpp src/ui/screens/notice.cpp src/ui/screens/clock_start.cpp src/ui/screens/movie_player.cpp \
  src/ui/screens/playback.cpp src/ui/screens/wifi.cpp src/ui/screens/nfc.cpp src/ui/screens/menu_actions.cpp src/ui/widgets/text_input.cpp src/ui/widgets/left_rail.cpp \
  src/model/menu_gen.cpp src/model/apply.cpp src/model/apply_gen.cpp

# this backend + reused a5000 data/sys
LOCAL_SRCS  := debug_channel.cpp inproc.cpp display_osd.cpp display_rigel.cpp input_createevent.cpp camera_inproc.cpp playback_inproc.cpp avchd_thumb.cpp actions_inproc.cpp stock_ops.cpp wireless_ops.cpp link_ops.cpp app_ops.cpp wifi_files.cpp face_ops.cpp playback_ops.cpp cautions.cpp early_hold.cpp clock_start.cpp resync.cpp emunand_session.cpp
CLOCAL_SRCS := nanojpeg.c            # baseline JPEG decoder (MIT, compiled as C)
REUSE_SRCS  := $(NATIVE)/platform/a5000/keymap.cpp $(NATIVE)/platform/a5000/sys_a5000.cpp

UICORE_OBJS := $(patsubst %.cpp,$(OBJDIR)/uicore/%.o,$(UICORE_SRCS))
LOCAL_OBJS  := $(patsubst %.cpp,$(OBJDIR)/local/%.o,$(LOCAL_SRCS))
CLOCAL_OBJS := $(patsubst %.c,$(OBJDIR)/local/%.o,$(CLOCAL_SRCS))
REUSE_OBJS  := $(OBJDIR)/reuse/keymap.o $(OBJDIR)/reuse/sys_a5000.o

.PHONY: all clean
all: $(TARGETSO) $(RESYNCSO)
	@echo "built $(TARGETSO) $(RESYNCSO)"

# Inline the per-pixel interpolation, sampling and scanout conversion loops on ARMv7.
$(OBJDIR)/uicore/src/ui/screens/playback.o $(OBJDIR)/local/playback_inproc.o $(OBJDIR)/local/display_rigel.o \
$(OBJDIR)/uicore/src/canvas.o $(OBJDIR)/uicore/src/gfx/assets_loader.o: CXXFLAGS += -O2
$(OBJDIR)/uicore/%.o: $(UICORE)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c -o $@ $<
$(OBJDIR)/local/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c -o $@ $<
# Optimize the decoder hot loops independently from the rest of the UI.
$(OBJDIR)/local/%.o: %.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(ARCH) -O2 -Wall -fPIC -fno-stack-protector -U_FORTIFY_SOURCE -std=c99 -c -o $@ $<
$(OBJDIR)/reuse/keymap.o: $(NATIVE)/platform/a5000/keymap.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c -o $@ $<
$(OBJDIR)/reuse/sys_a5000.o: $(NATIVE)/platform/a5000/sys_a5000.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(TARGETSO): $(UICORE_OBJS) $(LOCAL_OBJS) $(CLOCAL_OBJS) $(REUSE_OBJS)
	@mkdir -p $(OUT)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)
	@# a source missing from the list would only fail at dlopen in the camera
	@! $(CXX:g++=nm) --undefined-only $@ | grep -E "uicore|a5kinproc" || { rm -f $@; exit 1; }

$(RESYNCSO): $(OBJDIR)/local/resync_main.o $(OBJDIR)/local/resync.o
	@mkdir -p $(OUT)
	$(CXX) $(ARCH) -shared -fPIC -static-libstdc++ -static-libgcc -Wl,--hash-style=sysv -Wl,-soname,a5kresync.so -o $@ $^ $(LDLIBS)

-include $(shell find $(OBJDIR) -name '*.d' 2>/dev/null)

clean:
	rm -rf build build-debug
