#!/bin/sh
# Build libb2erootexec.so with NDK r10e (docker image a5k-ndk, android-9 / armeabi, the
# toolchain used for the other bionic code of this project) and place it, together with
# the start wrapper (libb2estart.so = jni/b2e_start.sh), where Gradle packs it:
# app/src/main/jniLibs/armeabi/.
set -e
here=$(cd "$(dirname "$0")/.." && pwd)
docker run --rm -v "$here":/work a5k-ndk sh -c '
    set -e
    cd /work && /opt/android-ndk-r10e/ndk-build -s NDK_PROJECT_PATH=/work/jni/out \
        APP_BUILD_SCRIPT=/work/jni/Android.mk NDK_APPLICATION_MK=/work/jni/Application.mk
    mkdir -p /work/app/src/main/jniLibs/armeabi
    cp /work/jni/out/libs/armeabi/libb2erootexec.so /work/app/src/main/jniLibs/armeabi/
    rm -rf /work/jni/out
    chown -R '"$(id -u):$(id -g)"' /work/app/src/main/jniLibs'
# The start wrapper is a shell script; packing it as lib*.so makes the installer extract
# it to the app's native library directory, where the root command can read it.
cp "$here/jni/b2e_start.sh" "$here/app/src/main/jniLibs/armeabi/libb2estart.so"
md5sum "$here/app/src/main/jniLibs/armeabi/"*.so
