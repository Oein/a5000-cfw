#!/bin/sh
# Continue only the known emulator fixtures.
set -eu

cd /android/a5k
disk=/dev/mmca
card=/android/mnt/sdcard
test "$#" -le 1
fs=fat32
store_lba=16512
store_sectors=1179712
overlay_lba=1196224
overlay_sectors=26632
case "${1-}" in
    --exfat-fixture)
        fs=exfat
        store_sectors=1179904
        shift
        ;;
esac
ui_digest=${1-}
case "$ui_digest" in *[!0123456789abcdef]*) exit 1 ;; esac
if [ -n "$ui_digest" ]; then
    test "${#ui_digest}" = 32
fi
mount_setting() {
    busybox mount -t vfat -o rw,sync,dirsync,noatime /dev/nflasha2 /setting
}
# Used only while no guard is proven: physical NAND /setting comes back read-only.
restore_setting_ro() {
    busybox mount -t vfat -o ro,noatime /dev/nflasha2 /setting
}
guard_state() {
    opn= base= nonce= watch=
    line=$(busybox cat /proc/a5k_emunand)
    state=${line%% why=*}
    case " $state " in
        ' state=UP sub=- '*' usb=idle '*' format=idle '*) ;;
        *) return 1 ;;
    esac
    for field in $state; do
        case "$field" in
            nonce=*) nonce=${field#nonce=} ;;
            opn=*) opn=${field#opn=} ;;
            base=*) base=${field#base=} ;;
            watch=*) watch=${field#watch=} ;;
        esac
    done
    case "$nonce" in *[!0123456789abcdef]*) return 1 ;; esac
    case "$opn:$base" in *[!0123456789:]*) return 1 ;; esac
    test "${#nonce}" = 16 && test -n "$base" && test "$opn" = "$base"
}

strict_usb_mode() {
    result=$(./a5kstore usb-backup "$disk" "$1" "$store_lba" "$store_sectors" "$overlay_lba" "$overlay_sectors") || return 1
    case "$result" in
        "usb_mode=03 nonce=$1"|"usb_mode=04 nonce=$1") ;;
        *) return 1 ;;
    esac
    echo "$result"
}

for path in /tmp /android; do
    busybox grep "^[^ ]* $path " /proc/mounts | busybox tail -1 |
        busybox grep -q "^tmpfs $path tmpfs "
done
if busybox grep -q '^[^ ]* /android/a5k ' /proc/mounts; then exit 1; fi
test -n "$(pidof engine_host)" && test -z "$(pidof im.elf)$(pidof a5kstore)" || exit 1
busybox grep -q 'native SD ready' /tmp/eh.early.log
if busybox grep -q 'returned; appFw' /tmp/eh.early.log; then exit 1; fi
test ! -e early-sd.ready && test ! -e /proc/a5k_emunand || exit 1
test -f /setting/Backup.bin
if [ -z "$ui_digest" ]; then
    test -f ui.so
fi
busybox grep -q '^/dev/nflasha2 /setting vfat ' /proc/mounts
test -b "$disk"
set -- $(busybox ls -l "$disk")
test "$5" = '250,' && test "$6" = 10 || exit 1

if [ "$fs" = exfat ]; then
    layout=$(./a5kstore exfat-fixture-nonce "$disk" --layout)
    prior_nonce=${layout##* }
    case "$prior_nonce" in ''|*[!0123456789abcdef]*) exit 1 ;; esac
    test "${#prior_nonce}" = 16
    case "$layout" in
        "43008 1222912 $prior_nonce") store_lba=43008; overlay_lba=1222912 ;;
        "44032 1223936 $prior_nonce") store_lba=44032; overlay_lba=1223936 ;;
        *) echo "unexpected exFAT fixture layout receipt" >&2; exit 1 ;;
    esac
fi

for spec in "EMUNAND.BIN:$store_lba:$store_sectors" "SETTING.IMG:$overlay_lba:$overlay_sectors"; do
    name=${spec%%:*}
    pair=${spec#*:}
    fields=$(./a5kstore resolve "$disk" "A5K/$name")
    for required in fs="$fs" lba="${pair%:*}" sectors="${pair#*:}" contiguous=1 extents=1; do
        case " $fields " in
            *" $required "*) ;;
            *) echo "unexpected extent for $name" >&2; exit 1 ;;
        esac
    done
done
./a5kstore vhdr "$disk" "$store_lba" emu "$store_sectors"
if [ -n "$ui_digest" ]; then
    # The enrollment profile leaves FuFsys uninitialized until nonce release.
    if busybox grep -q 'CALL InfraFuFsys_Init' /tmp/eh.early.log ||
       busybox grep -q ' /android/mnt/sdcard ' /proc/mounts ||
       busybox grep -q '^/dev/mmca1 ' /proc/mounts; then
        exit 1
    fi
    test -b /dev/mmca1
    set -- $(busybox ls -l /dev/mmca1)
    test "$5" = '250,' && test "$6" = 11 || exit 1
    busybox dd if=/dev/zero of=blank-overlay-header bs=512 count=8 2>/dev/null
    ./a5kstore vimg "$disk" 1196224 blank-overlay-header 8
elif [ "$fs" = exfat ]; then
    prior_usb=$(strict_usb_mode "$prior_nonce")
    expected_usb=${prior_usb#usb_mode=}
    expected_usb=${expected_usb% nonce=*}
    echo "exFAT fixture preflight: usb_mode=$expected_usb"
else
    ./a5kstore vhdr "$disk" "$overlay_lba" lovl 12800 26624
    busybox dd if="$disk" of=lovl-header bs=512 skip="$overlay_lba" count=1 2>/dev/null
    marker=$(busybox dd if=lovl-header bs=1 skip=32 count=8 2>/dev/null)
    test "$marker" != A5KFLUSH
fi
./a5kstore patch emunand.ko "$store_lba" "$overlay_lba" 12800 26624

busybox cp /setting/Backup.bin bkphys.bin
if [ -n "$ui_digest" ]; then
    mkdir /android/enrollment-card
    overlay=/android/enrollment-card/A5K/SETTING.IMG
    busybox mount -t vfat -o rw,sync,dirsync,noatime /dev/mmca1 /android/enrollment-card
    trap 'busybox umount /android/enrollment-card' EXIT
    busybox cp /android/enrollment-card/A5K/A5KUI.SO ui.so
    set -- $(busybox md5sum ui.so)
    test "$1" = "$ui_digest"
    busybox sync
    busybox umount /setting
    trap 'busybox umount /android/enrollment-card; restore_setting_ro' EXIT
    ./a5kstore fput "$overlay" 4096 /dev/nflasha2 13631488
    busybox sync
    echo 3 > /proc/sys/vm/drop_caches
    ./a5kstore vimg "$disk" 1196232 /dev/nflasha2 26624
    ./a5kstore lovl "$overlay" 1196224 0 12800 26624
    ./a5kstore vhdr "$disk" 1196224 lovl 12800 26624
    busybox sync
    busybox umount /android/enrollment-card
    trap - EXIT
else
    busybox sync
    busybox umount /setting
fi
if ! busybox insmod /android/a5k/emunand.ko; then
    restore_setting_ro
    exit 1
fi
for marker in 'SDSTORE ready' 'LOVL on' 'NOHOT armed' 'SHADOW active, 18 leaves hooked'; do
    busybox dmesg | busybox grep -q "a5k_nandguard: $marker" || exit 1
done
guard_state
guard_nonce=$nonce
if [ "$fs" = exfat ]; then
    test "$guard_nonce" != "$prior_nonce"
fi
mount_setting
if busybox dmesg | busybox grep -q 'a5k_bkreload: reloaded from file'; then exit 1; fi
busybox insmod /android/a5k/bkreload.ko 2>/dev/null || :
busybox dmesg | busybox grep -q 'a5k_bkreload: reloaded from file: .*baseline used'
status=0
usb=$(/usr/bin/bk.elf r 0107001F 2>/dev/null) || status=$?
case "$status" in 0|255) ;; *) exit 1 ;; esac
header='id:0107001f size:1 data:
'
case "$usb" in "$header"03,|"$header"04,) ;; *) exit 1 ;; esac
if [ "$fs" = exfat ]; then
    test "$usb" = "$header$expected_usb,"
fi
guard_state
test "$nonce" = "$guard_nonce"
if busybox grep -q 'returned; appFw' /tmp/eh.early.log; then exit 1; fi
echo "$nonce" > early-sd.next
busybox mv early-sd.next early-sd.ready

n=0
while ! busybox grep -q "^[^ ]* $card fuse.FuFsys " /proc/mounts ||
      ! busybox grep -q 'release startup media handle: 0' /tmp/eh.early.log ||
      [ ! -f "$card/A5K/EMUNAND.BIN" ] || [ ! -f "$card/A5K/SETTING.IMG" ]; do
    test "$n" -lt 40
    test -n "$(pidof engine_host)" && test -z "$(pidof im.elf)" || exit 1
    n=$((n+1))
    busybox sleep 1
done
guard_state
test "$nonce" = "$guard_nonce"
./a5kstore watch "$disk" "$store_lba" "$store_sectors" "$overlay_lba" "$overlay_sectors" "$card"
n=0
while :; do
    if guard_state && [ "$nonce" = "$guard_nonce" ] && [ -n "$(pidof a5kstore)" ]; then
        case "$watch" in
            ''|*[!0123456789]*) ;;
            *) break ;;
        esac
    fi
    if [ "$n" -ge 10 ] || [ -z "$(pidof a5kstore)" ]; then
        echo "SD watcher did not report guarded readiness" >&2
        echo "$line" >&2
        exit 1
    fi
    n=$((n+1))
    busybox sleep 1
done
if [ "$fs" = exfat ]; then
    live_usb=$(
        echo probe > /proc/a5k_emunand || exit 1
        trap 'echo probe end > /proc/a5k_emunand' EXIT
        strict_usb_mode "$guard_nonce"
    ) || {
        echo "exFAT fixture guarded USB read failed" >&2
        exit 1
    }
    if [ "$live_usb" != "usb_mode=$expected_usb nonce=$guard_nonce" ]; then
        echo "unexpected guarded USB receipt: $live_usb" >&2
        exit 1
    fi
    # The guard worker samples openers asynchronously. The read-only probe
    # closed its descriptor before the worker may have sampled the close.
    n=0
    until guard_state; do
        if [ "$n" -ge 5 ] || [ "$nonce" != "$guard_nonce" ]; then
            echo "guard did not settle after the USB probe: $line" >&2
            exit 1
        fi
        n=$((n+1))
        busybox sleep 1
    done
    test "$nonce" = "$guard_nonce"
    echo "exFAT fixture guarded read: $live_usb"
fi
echo "$line"
n=0
until busybox grep -q 'uicore UI running' ui.log 2>/dev/null; do
    if busybox grep -q 'native shooting view unavailable' /tmp/eh.early.log; then
        echo "native shooting view unavailable; SD guard and watcher are active" >&2
        exit 1
    fi
    test "$n" -lt 40
    test -n "$(pidof engine_host)" && test -z "$(pidof im.elf)" || exit 1
    n=$((n+1))
    busybox sleep 1
done
guard_state
test "$nonce" = "$guard_nonce"
busybox grep 'uicore UI running' ui.log
