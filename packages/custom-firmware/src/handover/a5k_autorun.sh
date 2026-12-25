ARGS=       
# Last command of init in the handover kernel (docs/RE/boot/0033 s10). EMULATOR PROTOTYPE.
# a5k_handover fills in ARGS (--check, or nothing) and has verified both seed files. A non-zero
# exit makes init restart the camera, which boots stock because pm.sus_error is already 1.
# The start contract is custom-firmware/docs/CARD_START.md section 1.
D=/android/a5k
stop() {
    echo "a5k autorun: $*, restart to stock" > /dev/kmsg
    busybox sync
    exit 1
}
[ -z "$(pidof im.elf)" ] || stop "im.elf is running"
busybox mount -t tmpfs -o size=16m tmpfs /tmp && busybox mount -t tmpfs -o size=16m tmpfs /android &&
    busybox mkdir $D && cd $D || stop "tmpfs"
busybox cp /initrd/sbin/a5kboot a5kstore && busybox cp /initrd/sbin/replace.sh replace.sh &&
    busybox chmod 755 a5kstore replace.sh || stop "seed files"
sh $D/replace.sh $ARGS </dev/null >/tmp/replace.out 2>&1 || stop "REPLACE.SH $ARGS returned $?"
[ -z "$ARGS" ] || stop "check passed"
exit 0
