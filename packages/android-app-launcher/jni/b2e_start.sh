#!/bin/sh
# boot2emuNAND start wrapper (docs/RE/boot/0023 s3). Packed into the APK as
# lib/armeabi/libb2estart.so so that the installer extracts it next to the app's native
# library; the app has bootin run it as native root:
#     /bin/sh <native lib dir>/libb2estart.so <app pid> <nonce> [parts] ... &
# (parts, optional: A5K_PARTS for the launcher, e.g. "usbx" = only the USB channel; default: the
#  launcher's own default, emuNAND + custom UI + USB channel)
# 1. "b2e <nonce>" as the first line of tmpfs /android/a5k/b2e.out tells the app that the
#    command runs as root (the start is armed).
# 2. Wait until the app process is gone. The user leaves the app with a shutter half-press,
#    which takes the camera straight to its shooting screen (the engine resync and the
#    custom UI need that screen in front). A cancel marker from the app (MENU) or an app
#    still open after $WAIT s ends the wrapper; nothing is started then.
# 3. Run the card launcher; its output and "exit=N" go to the same tmpfs file (the launcher
#    keeps its own log on the card).
# A power-off ends a guarded session (docs/RE/boot/0025): the next power-on is stock and the app
# is opened again; nothing here survives that (tmpfs).
# Writes nothing outside tmpfs itself.
B=/bin/busybox
PATH=/bin:/sbin:/usr/bin:/usr/sbin
export PATH
RUN=/android/a5k
LAUNCH=/android/mnt/sdcard/A5K/LAUNCH.SH
CANCEL=$RUN/b2e.cancel
WAIT=90
$B mkdir -p $RUN || exit 1
$B rm -f $CANCEL
exec > $RUN/b2e.out 2>&1 < /dev/null
echo "b2e $2"
up() { u=; read u _x < /proc/uptime; echo $u; }
uid() { while read k v _x; do [ "$k" = Uid: ] && { echo $v; return; }; done < /proc/self/status; }
case "$1" in ''|*[!0-9]*) echo "b2e: bad pid argument '$1' -- nothing started"; exit 0 ;; esac
case "$3" in *[!a-z,]*) echo "b2e: bad parts argument '$3' -- nothing started"; exit 0 ;; esac
echo "b2e: running as uid $(uid) up=$(up); waiting for the app (pid $1) to close"
i=0
while [ -d /proc/$1 ]; do
    if [ -f $CANCEL ]; then
        $B rm -f $CANCEL
        echo "b2e: cancelled from the app -- launcher not started"
        exit 0
    fi
    if [ $i -ge $WAIT ]; then
        echo "b2e: app still open after $WAIT s -- launcher not started"
        exit 0
    fi
    $B sleep 1
    i=$((i + 1))
done
echo "b2e: app closed after ~$i s (up=$(up)); starting the launcher in 2 s"
$B sleep 2
if [ -f $CANCEL ]; then
    $B rm -f $CANCEL
    echo "b2e: cancelled from the app -- launcher not started"
    exit 0
fi
if [ ! -f $LAUNCH ]; then
    echo "b2e: $LAUNCH missing -- nothing started"
    exit 0
fi
if [ -n "$3" ]; then
    echo "b2e: launcher parts $3"
    A5K_PARTS=$3 sh $LAUNCH
else
    sh $LAUNCH
fi
echo "exit=$?"
