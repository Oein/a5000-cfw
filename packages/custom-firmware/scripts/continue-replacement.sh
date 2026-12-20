#!/bin/sh
# Continue only the known pre-enrolled emulator FAT32 fixture.
set -eu

cd /android/a5k
disk=/dev/mmca
card=/android/mnt/sdcard
mount_setting() {
    busybox mount -t vfat -o rw,sync,dirsync,noatime /dev/nflasha2 /setting
}
guard_state() {
    line=$(busybox cat /proc/a5k_emunand)
    state=${line%% why=*}
    case " $state " in
        ' state=UP sub=- '*' usb=idle '*' format=idle '*) ;;
        *) return 1 ;;
    esac
    opn= base= nonce= watch=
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

for path in /tmp /android; do
    busybox grep "^[^ ]* $path " /proc/mounts | busybox tail -1 |
        busybox grep -q "^tmpfs $path tmpfs "
done
if busybox grep -q '^[^ ]* /android/a5k ' /proc/mounts; then exit 1; fi
test -n "$(pidof engine_host)" && test -z "$(pidof im.elf)$(pidof a5kstore)" || exit 1
busybox grep -q 'native SD ready' /tmp/eh.early.log
if busybox grep -q 'returned; appFw' /tmp/eh.early.log; then exit 1; fi
test ! -e early-sd.ready && test ! -e /proc/a5k_emunand || exit 1
test -f ui.so && test -f /setting/Backup.bin || exit 1
busybox grep -q '^/dev/nflasha2 /setting vfat ' /proc/mounts
test -b "$disk"
set -- $(busybox ls -l "$disk")
test "$5" = '250,' && test "$6" = 10 || exit 1

for spec in EMUNAND.BIN:16512:1179712 SETTING.IMG:1196224:26632; do
    name=${spec%%:*}
    pair=${spec#*:}
    fields=$(./a5kstore resolve "$disk" "A5K/$name")
    for required in fs=fat32 lba="${pair%:*}" sectors="${pair#*:}" contiguous=1 extents=1; do
        case " $fields " in
            *" $required "*) ;;
            *) echo "unexpected extent for $name" >&2; exit 1 ;;
        esac
    done
done
./a5kstore vhdr "$disk" 16512 emu 1179712
./a5kstore vhdr "$disk" 1196224 lovl 12800 26624
busybox dd if="$disk" of=lovl-header bs=512 skip=1196224 count=1 2>/dev/null
marker=$(busybox dd if=lovl-header bs=1 skip=32 count=8 2>/dev/null)
test "$marker" != A5KFLUSH
./a5kstore patch emunand.ko 16512 1196224 12800 26624

busybox cp /setting/Backup.bin bkphys.bin
busybox sync
busybox umount /setting
if ! busybox insmod /android/a5k/emunand.ko; then
    mount_setting
    exit 1
fi
for marker in 'SDSTORE ready' 'LOVL on' 'NOHOT armed' 'SHADOW active, 18 leaves hooked'; do
    busybox dmesg | busybox grep -q "a5k_nandguard: $marker" || exit 1
done
guard_state
guard_nonce=$nonce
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
./a5kstore watch "$disk" 16512 1179712 1196224 26632 "$card"
busybox sleep 3
guard_state
test "$nonce" = "$guard_nonce" && test -n "$(pidof a5kstore)" || exit 1
case "$watch" in ''|*[!0123456789]*) exit 1 ;; esac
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
