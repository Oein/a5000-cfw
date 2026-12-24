#!/usr/bin/env bash
# Build a5kusbx.so with the GCC 4.6 "precise" cross toolchain when the a5k-cross
# Docker image is not available on this host.
#
# WHY THIS EXISTS: the camera's glibc is 2.11.2. A bare `make` here picks up the
# host's modern /usr/bin/arm-linux-gnueabi-gcc, whose output references
# GLIBC_2.34/2.38 symbols (libpthread merged into libc, 64-bit time_t, C23).
# The camera's 2.11.2 loader cannot resolve those, so dlopen() returns NULL and
# the plug-in never loads (SIGSEGV through pc=0, no usbx.log). Verified in the
# emulator 2026-12-24. The rest of the CFW (a5kinproc.so, a5kresync.so, the
# emunand .ko's) is built with this same old toolchain (or a5k-cross Docker) and
# references GLIBC_2.4 only. a5kusbx.so must match.
#
# The toolchain is an extracted Ubuntu 12.04 (Precise) cross package tree under
# ~/.cache/a5k-cross-precise/root: gcc-4.6.3 + binutils 2.22 + an arm glibc-2.15
# sysroot. glibc 2.15 still tags dlopen/pthread_create/... at GLIBC_2.4, so the
# output resolves against the camera's 2.11.2. cc1/as need the tree's own host
# libs (libmpc, libmpfr, libgmp, libbfd, libopcodes) on LD_LIBRARY_PATH.
#
# Usage: ./build-precise.sh [make args...]   (default target: all)
# Prefer the Docker path when it exists: `make -C ... ` inside a5k-cross.
set -euo pipefail

PR="${A5K_CROSS_PRECISE:-$HOME/.cache/a5k-cross-precise/root}"
GCC="$PR/usr/bin/arm-linux-gnueabi-gcc-4.6"
SYSROOT="$PR/usr/arm-linux-gnueabi"
[ -x "$GCC" ] || { echo "build-precise: toolchain not found at $PR (set A5K_CROSS_PRECISE)" >&2; exit 1; }

here=$(cd "$(dirname "$0")" && pwd)
export PATH="$PR/usr/bin:$PATH"
export LD_LIBRARY_PATH="$PR/usr/lib/x86_64-linux-gnu:$PR/usr/lib:$PR/lib/x86_64-linux-gnu:$PR/usr/x86_64-linux-gnu/arm-linux-gnueabi/lib:${LD_LIBRARY_PATH:-}"

make -C "$here" CC="arm-linux-gnueabi-gcc-4.6 --sysroot=$SYSROOT" "$@"

out="$here/build/a5kusbx.so"
if command -v readelf >/dev/null 2>&1 && [ -f "$out" ]; then
    bad=$(readelf -V "$out" 2>/dev/null | grep -oE 'GLIBC_[0-9.]+' | sort -u \
          | grep -vxE 'GLIBC_2\.(0|1|2|3|3\.[0-9]+|4)' || true)
    if [ -n "$bad" ]; then
        echo "build-precise: FAIL - output references symbol versions newer than the camera's glibc 2.11.2:" >&2
        echo "$bad" >&2
        exit 1
    fi
    echo "build-precise: OK - $out references GLIBC_2.4 only (camera-compatible)"
fi
