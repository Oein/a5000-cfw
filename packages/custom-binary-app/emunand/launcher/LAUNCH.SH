#!/bin/sh
# A5K emuNAND launcher (docs/RE/boot/0018 s4-9/s5, docs/RE/boot/0020).
#
# Run ONCE after the camera UI (im.elf) is up:   sh /android/mnt/sdcard/A5K/LAUNCH.SH
# Brings up the SD-backed NAND guard + the /setting logical overlay + the settings reload.
# Everything it needs lives in A5K/ on the card; executables are copied to RAM tmpfs
# /android/a5k/ first (the card is noexec, /tmp is NAND). Nothing is written to /setting
# except by mounting it.
#
# Order (fail-stock):
#   1. checks only, camera untouched: module not yet loaded, im.elf alive, /setting mounted
#      from nflasha2, card disk node = 250:10 (the node the module opens), tool/.ko copied
#      to tmpfs and md5-checked against A5K/MD5SUMS, both extents re-resolved from the card
#      FS (never a stored LBA), contiguous + big enough + not overlapping, store header valid
#      at the resolved LBA, overlay header valid (or absent = first run), .ko copy patched.
#   2. sync; umount /setting                    (fails -> nothing changed, exit 1)
#   3. first run only: enroll = copy nflasha2 into SETTING.IMG through the card FS, verify
#      the raw sectors at the resolved LBA, then write the overlay header (commit mark)
#   4. insmod the guard                         (fails -> /setting re-mounted stock, exit 1)
#   5. mount /setting (now served from the card image), insmod the one-shot settings reload
#   After step 4 there is no way back (the guard is permanent): later failures are logged
#   loudly with exit 2; the NAND stays protected, a power cycle returns the camera to stock.
#
# Exit: 0 = up (or already up), 1 = failed, camera stock, 2 = failed AFTER the guard loaded.
# Env (optional): A5K_CARD (default /android/mnt/sdcard), A5K_DISK (default /dev/mmca),
# A5K_FAULT=enroll|insmod (TEST ONLY: inject a failure after the umount to exercise the
# stock-restore path).

B=busybox
CARD=${A5K_CARD:-/android/mnt/sdcard}
DIR=$CARD/A5K
REL=A5K                       # same directory, as a path inside the card filesystem
DISK=${A5K_DISK:-/dev/mmca}
RUN=/android/a5k
LOG=$DIR/LAUNCH.LOG
MOPT=rw,sync,dirsync,noatime  # stock options minus posix_attr (not accepted by busybox mount)
ST=12800                      # /setting = nflasha2: first absolute flash sector
NS=26624                      #   and its length in sectors (13 MiB)
NEED=1179656                  # store sectors: 8 + 131072 rows x 9
MOD=a5k_nandguard             # module name in /proc/modules (all guard builds)

log() {
    up=; read up _x < /proc/uptime
    echo "a5k-launch: $*"
    echo "$($B date '+%Y-%m-%d %H:%M:%S' 2>/dev/null) up=$up $*" >> "$LOG" 2>/dev/null
}
UMOUNTED=0
fail() {    # before the guard is loaded: restore stock and exit 1
    log "FAIL: $*"
    if [ $UMOUNTED = 1 ]; then
        if $B mount -t vfat -o $MOPT /dev/nflasha2 /setting; then
            log "/setting re-mounted stock (physical NAND)"
        else
            log "*** /setting re-mount FAILED rc=$? -- camera has no /setting until power cycle (NAND untouched)"
        fi
    fi
    log "result: STOCK (exit 1)"
    $B rm -rf "$RUN/launch.lock"
    exit 1
}
loud() {    # after the guard is loaded: no way back
    log "*** $* ***"
    log "*** guard is RESIDENT; NAND stays protected; POWER-CYCLE returns the camera to stock ***"
    log "result: PARTIAL (exit 2)"
    $B rm -rf "$RUN/launch.lock"
    exit 2
}
imelf() { for c in /proc/[0-9]*/comm; do read n < $c 2>/dev/null && [ "$n" = im.elf ] && { p=${c#/proc/}; echo ${p%/comm}; return 0; }; done; return 1; }
md5of() { set -- $($B md5sum "$1" 2>/dev/null); echo "$1"; }
last() { l=; while read x; do l=$x; done; echo "$l"; }          # no tail on the camera
tool() { $T "$@" 2>"$RUN/tool.err"; }                            # stdout only; stderr kept apart
terr() { e=; while read x; do e="$e $x"; done < "$RUN/tool.err"; echo "$e"; }
kv() {      # parse "k=v k=v ..." from a5kstore into fs/lba/sectors/contiguous (no eval)
    fs=; lba=; sectors=; contiguous=
    for p in $1; do case $p in fs=*) fs=${p#fs=} ;; lba=*) lba=${p#lba=} ;;
        sectors=*) sectors=${p#sectors=} ;; contiguous=*) contiguous=${p#contiguous=} ;; esac; done
    case "$lba$sectors" in ''|*[!0-9]*) return 1 ;; esac
}
want_md5() { while read m n; do [ "$n" = "$1" ] && { echo $m; return 0; }; done < "$DIR/MD5SUMS"; return 1; }

# ---- 0. idempotence / single instance ----------------------------------------------------
if $B grep -q "^$MOD " /proc/modules 2>/dev/null; then
    log "guard already loaded -- nothing to do (exit 0)"; exit 0
fi
$B mkdir -p "$RUN" || { echo "a5k-launch: cannot create $RUN"; exit 1; }
if ! $B mkdir "$RUN/launch.lock" 2>/dev/null; then
    log "another launcher instance is running -- nothing to do (exit 0)"; exit 0
fi
if [ -f "$LOG" ]; then           # keep the card log small
    set -- $($B ls -l "$LOG" 2>/dev/null)
    [ "${5:-0}" -gt 65536 ] 2>/dev/null && $B mv -f "$LOG" "$DIR/LAUNCH.OLD"
fi
log "---- launcher start (card $CARD, disk $DISK) ----"

# ---- 1. checks (camera untouched) ---------------------------------------------------------
PID=$(imelf) || fail "im.elf is not running"
$B grep -q '^/dev/nflasha2 /setting vfat ' /proc/mounts || fail "/setting is not the stock nflasha2 vfat mount"
[ -d "$DIR" ] || fail "$DIR missing"
set -- $($B ls -l "$DISK" 2>/dev/null)
[ "${1#b}" != "$1" ] && [ "$5" = "250," ] && [ "$6" = 10 ] || fail "$DISK is not block device 250,10 (got: $*)"

for f in A5KSTORE:a5kstore EMUNAND.KO:emunand.ko BKRELOAD.KO:bkreload.ko; do
    src=${f%%:*}; dst=$RUN/${f#*:}
    [ -f "$DIR/$src" ] || fail "$REL/$src missing on the card"
    $B rm -f "$dst"; $B cp "$DIR/$src" "$dst" || fail "copy $src to $RUN failed"
    $B chmod 755 "$dst" || fail "chmod $dst failed"
    w=$(want_md5 "$src") || fail "no md5 for $src in $REL/MD5SUMS"
    g=$(md5of "$dst")
    [ "$g" = "$w" ] || fail "$src md5 $g != $w (MD5SUMS)"
done
T=$RUN/a5kstore
echo 3 > /proc/sys/vm/drop_caches 2>/dev/null

o=$(tool resolve "$DISK" "$REL/EMUNAND.BIN"); rc=$?
[ $rc = 0 ] || fail "EMUNAND.BIN not usable (rc $rc): $o$(terr)"
kv "$o" || fail "resolve output unparsable: $o"
E=$lba; ES=$sectors; FS=$fs
[ "$contiguous" = 1 ] && [ "$ES" -ge $NEED ] || fail "EMUNAND.BIN: contiguous=$contiguous sectors=$ES (need $NEED)"
o=$(tool resolve "$DISK" "$REL/SETTING.IMG"); rc=$?
[ $rc = 0 ] || fail "SETTING.IMG not usable (rc $rc): $o$(terr)"
kv "$o" || fail "resolve output unparsable: $o"
L=$lba; LS=$sectors
[ "$contiguous" = 1 ] && [ "$LS" -ge $((NS + 8)) ] || fail "SETTING.IMG: contiguous=$contiguous sectors=$LS (need $((NS + 8)))"
[ $((L + NS + 8)) -le $E ] || [ $((E + ES)) -le $L ] || fail "extents overlap (store $E+$ES, image $L+$LS)"
log "resolved ($FS): EMUNAND.BIN lba=$E sectors=$ES; SETTING.IMG lba=$L sectors=$LS"

o=$(tool vhdr "$DISK" $E emu $ES); rc=$?
[ $rc = 0 ] || fail "store header at lba $E invalid (rc $rc): $o$(terr)"
o=$(tool vhdr "$DISK" $L lovl $ST $NS); rc=$?
case $rc in
    0) ENROLL=0; log "overlay image enrolled (header ok at lba $L)" ;;
    3) ENROLL=1; log "overlay image has no header -> first run, will enroll" ;;
    *) fail "overlay header at lba $L invalid (rc $rc): $o$(terr) -- refusing (file moved or damaged?)" ;;
esac

PL=$E; [ "$A5K_FAULT" = insmod ] && PL=$((E + 1)) && log "TEST FAULT: patching a wrong store lba"
o=$(tool patch "$RUN/emunand.ko" $PL $L $ST $NS) || fail "patch failed: $o$(terr)"
case "$o" in *"base_lba=$PL lovl_lba=$L start=$ST nsect=$NS"*) ;; *) fail "patch output unexpected: $o" ;; esac
log "checks passed; im.elf pid $PID; touching the camera now"

# ---- 2. unmount /setting ------------------------------------------------------------------
# baseline for the settings reload: the PHYSICAL Backup.bin as it is now (tmpfs copy). The
# reload keeps every byte where the live RAM image differs from it (bootloader/boot-time state).
$B rm -f "$RUN/bkphys.bin"
$B cp /setting/Backup.bin "$RUN/bkphys.bin" || fail "cannot copy /setting/Backup.bin to $RUN (reload baseline)"
$B sync
$B umount /setting || fail "umount /setting failed (rc $?) -- nothing changed"
UMOUNTED=1

# ---- 3. enroll (first run) ----------------------------------------------------------------
if [ $ENROLL = 1 ]; then
    o=$(tool fput "$DIR/SETTING.IMG" 4096 /dev/nflasha2 $((NS * 512))) || fail "enroll copy failed: $o$(terr)"
    [ "$A5K_FAULT" = enroll ] && fail "TEST FAULT: enroll"
    $B sync; echo 3 > /proc/sys/vm/drop_caches 2>/dev/null
    o=$(tool vimg "$DISK" $((L + 8)) /dev/nflasha2 $NS) || fail "enroll verify (raw lba $((L + 8))) failed: $o$(terr)"
    o=$(tool lovl "$DIR/SETTING.IMG" $L 0 $ST $NS) || fail "overlay header write failed: $o$(terr)"
    o=$(tool vhdr "$DISK" $L lovl $ST $NS) || fail "overlay header not visible raw at lba $L: $o$(terr)"
    log "enrolled: nflasha2 -> SETTING.IMG ($NS sectors, raw verified), header committed"
fi

# ---- 4. load the guard (point of no return on success) ------------------------------------
$B insmod "$RUN/emunand.ko"; rc=$?
if [ $rc != 0 ] || ! $B grep -q "^$MOD " /proc/modules; then
    log "  dmesg: $($B dmesg | $B grep -E 'a5k_nandguard: .*(not loading|REFUSED|abort|mismatch|failed)' | last)"
    fail "insmod failed (rc $rc)"
fi
UMOUNTED=0
$B dmesg | $B grep -E 'a5k_nandguard: (SDSTORE ready|LOVL on|SHADOW active)' | while read l; do log "  $l"; done

# ---- 5. mount /setting from the overlay, reload the settings RAM image --------------------
$B mount -t vfat -o $MOPT /dev/nflasha2 /setting || loud "mount /setting over the overlay failed (rc $?)"
$B insmod "$RUN/bkreload.ko" 2>/dev/null    # init always returns an error by design
l=$($B dmesg | $B grep 'a5k_bkreload: ' | last)
case "$l" in *"a5k_bkreload: reloaded from file"*"baseline used"*) log "  $l" ;;
    *"a5k_bkreload: reloaded from file"*) log "  $l"; log "*** settings reload ran WITHOUT the boot-time baseline ***" ;; *) loud "settings reload failed: ${l:-no a5k_bkreload line}" ;; esac
PID2=$(imelf) || loud "im.elf vanished"
log "result: UP (enroll=$ENROLL store=$E image=$L im.elf=$PID2) (exit 0)"
$B rm -rf "$RUN/launch.lock"
exit 0
