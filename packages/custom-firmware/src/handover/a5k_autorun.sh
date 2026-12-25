# Last command of init in the handover kernel (docs/RE/boot/0033 s10). EMULATOR PROTOTYPE.
# Powers the card and runs A5K/REPLACE.SH from it. A non-zero exit makes init restart the camera,
# which boots stock because pm.sus_error is already 1. Nothing here writes to NAND or the card.
#
# What REPLACE.SH gets: no im.elf, no arguments, cwd /android/a5k (tmpfs), the firmware modules
# below loaded, the card present but closed and unmounted, and two files:
#   /android/a5k/replace.sh   A5K/REPLACE.SH, read from the card now
#   /android/a5k/a5kstore     the card tool carried over in the ramdisk
# It must return 0 only once the replacement system is running.
D=/android/a5k
stop() {
    echo "a5k autorun: $*, restart to stock" > /dev/kmsg
    [ -z "$holder" ] || kill "$holder" 2>/dev/null
    exit 1
}
holder=
[ -z "$(pidof im.elf)" ] || stop "im.elf is running"
busybox mount -t tmpfs -o size=16m tmpfs /tmp && busybox mount -t tmpfs -o size=16m tmpfs /android || stop "tmpfs"
busybox mkdir $D && cd $D && busybox cp /initrd/sbin/a5kboot a5kstore && busybox chmod 755 a5kstore || stop "card tool"
for mod in osal_utm osal_uipc utimer backup osal_ulogio input udate indctr i2c sircs stream stream2 usb_portMonitor usbg_sen usb_extcmd kikilog dmm upm nfc grm_ma grm_gles hdmi cec accel mag compass mcmn_drv ms_drv mmc_drv sprop; do
    set --
    if [ $mod = osal_ulogio ] && [ -f /setting/ulogio.bin ]; then set -- ulogio_initfile=/setting/ulogio.bin
    elif [ $mod = dmm ] && [ -f /setting/DmmConfig.bin ]; then set -- DmmConfig=/setting/DmmConfig.bin; fi
    busybox insmod /usr/kmod/$mod.ko "$@" || stop "insmod $mod"
done
LD_LIBRARY_PATH=/usr/lib:/lib ./a5kstore card-open card.boot 60 </dev/null >card.boot.log 2>&1 &
holder=$!
n=0
until [ "$(busybox cat card.boot 2>/dev/null)" = open ]; do
    [ -d /proc/$holder ] && [ $n -lt 30 ] || stop "no card"
    n=$((n+1)); busybox sleep 1
done
./a5kstore cat /dev/mmca A5K/REPLACE.SH replace.sh 262144 || stop "no A5K/REPLACE.SH"
kill $holder
wait $holder || stop "card close"
holder=
busybox rm -f card.boot card.boot.log
echo "a5k autorun: starting REPLACE.SH" > /dev/kmsg
sh $D/replace.sh </dev/null >/tmp/replace.out 2>&1 || stop "REPLACE.SH returned $?"
exit 0
