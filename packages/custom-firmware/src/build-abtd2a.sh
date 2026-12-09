#!/usr/bin/env bash
# Build abtd2a as a bionic (Android) ARM binary via the a5k-ndk docker toolchain.
# ABT_set_state is exported only by the bionic /android/system/lib/libarbiter_proxy.so,
# so a glibc build cannot use it (see abtd2a.c header). Output: build/abtd2a (gitignored).
#
#   ./build-abtd2a.sh          # build into ./build/abtd2a
#   OUT=/some/dir ./build-abtd2a.sh
set -e
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)               # repo root (…/sony-a5000-custom-firmware)
out=${OUT:-"$here/build"}
mkdir -p "$out"
docker run --rm -v "$repo":/work -v "$out":/out a5k-ndk sh -c '
  set -e
  NDK=/opt/android-ndk-r10e
  PLAT=$NDK/platforms/android-9/arch-arm
  DEV=/work/packages/custom-binary-app/sysroot-android/lib
  cd /work/packages/custom-firmware/src
  arm-linux-androideabi-gcc -march=armv7-a -mthumb -mfpu=vfpv3-d16 -mfloat-abi=softfp -O2 -Wall \
    --sysroot=$PLAT -DANDROID -nostdlib \
    -Wl,--dynamic-linker=/android/system/bin/linker -Wl,-z,nocopyreloc \
    -L$DEV -Wl,-rpath-link,$DEV $PLAT/usr/lib/crtbegin_dynamic.o \
    -o /out/abtd2a abtd2a.c \
    -ldl -lc $(arm-linux-androideabi-gcc -print-libgcc-file-name) $PLAT/usr/lib/crtend_android.o
'
echo "built $out/abtd2a"
echo "deploy: a5kshell push $out/abtd2a ; run: LD_LIBRARY_PATH=/android/system/lib /android/a5k/abtd2a --boot"
