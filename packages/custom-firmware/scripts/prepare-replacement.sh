#!/bin/sh
# Runs only in the emulator guest through stage-replacement.py.
set -eu
test -z "$(pidof im.elf)$(pidof engine_host)"
for path in /tmp /android; do
    busybox grep "^[^ ]* $path " /proc/mounts | busybox tail -1 |
        busybox grep -q "^tmpfs $path tmpfs "
done
if busybox grep -q '^[^ ]* /android/a5k ' /proc/mounts; then
    exit 1
fi
test ! -e /android/a5k/early-sd.ready
for mod in osal_utm osal_uipc utimer backup osal_ulogio input udate indctr i2c sircs stream stream2 usb_portMonitor usbg_sen usb_extcmd kikilog dmm upm nfc grm_ma grm_gles hdmi cec accel mag compass mcmn_drv ms_drv mmc_drv sprop; do
    busybox grep -q "^$mod " /proc/modules && continue
    set --
    if [ "$mod" = osal_ulogio ] && [ -f /setting/ulogio.bin ]; then
        set -- ulogio_initfile=/setting/ulogio.bin
    elif [ "$mod" = dmm ] && [ -f /setting/DmmConfig.bin ]; then
        set -- DmmConfig=/setting/DmmConfig.bin
    fi
    busybox insmod "/usr/kmod/$mod.ko" "$@"
done
busybox insmod /usr/kmod/liro.ko adr=0x83541000 fn=/system/av-cam.bin load=1 debug=1 delay=1
test -e /proc/liro/start
LD_LIBRARY_PATH=/usr/lib:/lib /tmp/engine_host --go </dev/null >/tmp/eh.early.log 2>&1 &
