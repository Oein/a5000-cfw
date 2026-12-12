#!/bin/sh
# A5K card launcher: emuNAND (docs/RE/boot/0018 s4-9/s5, 0020, 0021) + Track B custom UI.
#
# Run ONCE after the camera UI (im.elf) is up:   sh /android/mnt/sdcard/A5K/LAUNCH.SH
# Part 1 brings up the SD-backed NAND guard + the /setting logical overlay + the settings
# reload. Part 2 injects the custom UI (a5kinproc.so) into the running im.elf.
# Everything it needs lives in A5K/ on the card; executables are copied to RAM tmpfs
# /android/a5k/ first (the card is noexec, /tmp is NAND). Nothing is written to /setting
# except by mounting it.
#
# Part 1, emuNAND (fail-stock):
#   1. checks only, camera untouched: im.elf alive, /setting mounted from nflasha2, card disk
#      node = 250:10 (the node the module opens), tool/.ko copied to tmpfs and md5-checked
#      against A5K/MD5SUMS, both extents re-resolved from the card FS (never a stored LBA),
#      contiguous + big enough + not overlapping, store header valid at the resolved LBA,
#      overlay header valid (or absent = first run) and its flush marker clear (set = the
#      last flush was interrupted -> refuse unless A5K_REENROLL=1), .ko copy patched.
#   2. sync; umount /setting                    (fails -> nothing changed, exit 1)
#   3. first run only: enroll = copy nflasha2 into SETTING.IMG through the card FS, verify
#      the raw sectors at the resolved LBA, then write the overlay header (commit mark)
#   4. insmod the guard                         (fails -> /setting re-mounted stock, exit 1)
#   5. mount /setting (now served from the card image), insmod the one-shot settings reload
#   After step 4 there is no way back (the guard is permanent): later failures are logged
#   loudly with exit 2; the NAND stays protected, a power cycle returns the camera to stock.
#   Already loaded -> part 1 is skipped (the second run goes straight to part 2).
#
# Part 2, custom UI (only after part 1 is up, or when part 1 is not requested):
#   6. already injected (a5kinproc mapped in im.elf) -> nothing to do. A5KUI.SO and A5KINJ
#      both absent on the card -> emuNAND only (exit 0). Otherwise copy both to tmpfs, md5
#      against MD5SUMS, inject with a5kinject (ptrace + dlopen inside im.elf), then verify:
#      dlopen handle != 0, im.elf alive with the same pid, the .so mapped in its address
#      space, and the UI's own log line "uicore UI running" in /android/a5k/ui.log.
#   A UI failure never touches part 1: the guard and the overlay stay as they are.
#
# Exit: 0 = everything requested is up (or already up), or the UI payload is absent
#       1 = failed, camera stock (part 1 failed before the guard loaded; part 2 not tried)
#       2 = failed after an irreversible step (guard loaded, or im.elf lost during the
#           inject); power cycle returns the camera to stock
#       3 = UI not up (copy / md5 / inject / verify failed), im.elf alive; part 1 unaffected
# Env (optional): A5K_CARD (default /android/mnt/sdcard), A5K_DISK (default /dev/mmca),
# A5K_PARTS=emunand,ui (default both; "ui" alone = UI without the emuNAND, "emunand" alone
# = no UI), A5K_UI_WAIT (seconds to wait for the UI log line, default 60),
# A5K_REENROLL=1 (re-enroll the overlay image from the camera's /setting, discarding the card's
# /setting contents; the way out after an interrupted flush),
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
PARTS=${A5K_PARTS:-emunand,ui}
case ",$PARTS," in *,emunand,*) DO_EMU=1 ;; *) DO_EMU=0 ;; esac
case ",$PARTS," in *,ui,*) DO_UI=1 ;; *) DO_UI=0 ;; esac
UIWAIT=${A5K_UI_WAIT:-60}
DLOPEN=c37cc                  # __libc_dlopen_mode in the firmware 1.10 libc-2.11.2 (Thumb)
EMU=skipped                   # part 1 outcome, for the result line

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
loud() {    # after an irreversible step (guard loaded, or im.elf lost): no way back
    log "*** $* ***"
    if $B grep -q "^$MOD " /proc/modules 2>/dev/null; then
        log "*** guard is RESIDENT; NAND stays protected; POWER-CYCLE returns the camera to stock ***"
    else
        log "*** POWER-CYCLE returns the camera to stock ***"
    fi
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

# ---- 0. single instance ------------------------------------------------------------------
$B mkdir -p "$RUN" || { echo "a5k-launch: cannot create $RUN"; exit 1; }
if ! $B mkdir "$RUN/launch.lock" 2>/dev/null; then
    echo "a5k-launch: another launcher instance is running -- nothing to do (exit 0)"; exit 0
fi
if [ -f "$LOG" ]; then           # keep the card log small
    set -- $($B ls -l "$LOG" 2>/dev/null)
    [ "${5:-0}" -gt 65536 ] 2>/dev/null && $B mv -f "$LOG" "$DIR/LAUNCH.OLD"
fi
log "---- launcher start (card $CARD, disk $DISK, parts $PARTS) ----"

emunand_up() {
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
# The module brackets every overlay flush (card return, suspend) with "A5KFLUSH" at bytes
# 0x20..0x27 of this header sector; still set = the last flush was interrupted (power cut,
# crash) and the image's FAT may be torn. Never re-enroll silently: that replaces the card's
# /setting image with the camera's own /setting and drops what the card sessions saved.
if [ $ENROLL = 0 ]; then
    $B rm -f "$RUN/lovlhdr.bin"
    $B dd if="$DISK" of="$RUN/lovlhdr.bin" bs=512 skip=$L count=1 2>/dev/null || fail "cannot read the overlay header sector (lba $L)"
    m=$($B dd if="$RUN/lovlhdr.bin" bs=1 skip=32 count=8 2>/dev/null)
    if [ "$m" = A5KFLUSH ]; then
        if [ "$A5K_REENROLL" = 1 ]; then
            log "overlay flush marker A5KFLUSH set at lba $L (interrupted flush) -- A5K_REENROLL=1: re-enrolling"
        else
            fail "overlay image may be TORN: flush marker A5KFLUSH set in its header (lba $L), the last overlay flush was interrupted. Refusing. To discard the card's /setting image and re-enroll it from the camera's /setting, run: A5K_REENROLL=1 sh $DIR/LAUNCH.SH"
        fi
    fi
    if [ "$A5K_REENROLL" = 1 ]; then
        ENROLL=1; log "A5K_REENROLL=1: the overlay image will be re-enrolled from the camera's /setting (card /setting contents discarded)"
    fi
fi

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
log "emuNAND UP (enroll=$ENROLL store=$E image=$L im.elf=$PID2)"
EMU=up
}

if [ $DO_EMU = 1 ]; then
    if $B grep -q "^$MOD " /proc/modules 2>/dev/null; then
        log "emuNAND: guard already loaded -- part 1 skipped"; EMU=already
    else
        emunand_up
    fi
else
    log "emuNAND: not requested (A5K_PARTS=$PARTS)"
fi

# ---- 6. custom UI: inject a5kinproc.so into im.elf -----------------------------------------
done_ok() {
    log "result: emuNAND $EMU, UI $1 (exit 0)"
    $B rm -rf "$RUN/launch.lock"
    exit 0
}
uifail() {  # UI not up; im.elf alive; part 1 untouched
    log "UI FAIL: $*"
    log "result: emuNAND $EMU, UI NOT UP (exit 3)"
    $B rm -rf "$RUN/launch.lock"
    exit 3
}
uilog() {   # copy the UI's own tmpfs log into the card log (it lives in RAM only)
    [ -f "$RUN/ui.log" ] || return 0
    n=0
    while read l; do n=$((n + 1)); [ $n -le 40 ] && log "  ui.log: $l"; done < "$RUN/ui.log"
}

[ $DO_UI = 1 ] || done_ok "not requested (A5K_PARTS=$PARTS)"
PID=$(imelf) || uifail "im.elf is not running"
if $B grep -q a5kinproc "/proc/$PID/maps" 2>/dev/null; then
    done_ok "already injected (im.elf pid $PID)"
fi
if [ ! -f "$DIR/A5KUI.SO" ] && [ ! -f "$DIR/A5KINJ" ]; then
    done_ok "payload absent on the card ($REL/A5KUI.SO, $REL/A5KINJ) -> emuNAND only"
fi
for f in A5KUI.SO:a5kinproc.so A5KINJ:a5kinject; do
    src=${f%%:*}; dst=$RUN/${f#*:}
    [ -f "$DIR/$src" ] || uifail "$REL/$src missing on the card"
    $B rm -f "$dst"; $B cp "$DIR/$src" "$dst" || uifail "copy $src to $RUN failed"
    $B chmod 755 "$dst" || uifail "chmod $dst failed"
    w=$(want_md5 "$src") || uifail "no md5 for $src in $REL/MD5SUMS"
    g=$(md5of "$dst")
    [ "$g" = "$w" ] || { $B rm -f "$dst"; uifail "$src md5 $g != $w (MD5SUMS)"; }
done
$B rm -f "$RUN/stop"                      # a stale teardown flag would end the UI at once
[ -f "$RUN/ui.log" ] && $B mv -f "$RUN/ui.log" "$RUN/ui.log.old"
log "UI: injecting $RUN/a5kinproc.so into im.elf pid $PID"
"$RUN/a5kinject" $PID "$RUN/a5kinproc.so" $DLOPEN > "$RUN/inject.out" 2>&1; rc=$?
while read l; do log "  $l"; done < "$RUN/inject.out"
n=; read n < "/proc/$PID/comm" 2>/dev/null
[ "$n" = im.elf ] || loud "im.elf pid $PID is gone after the inject (now: $(imelf || echo none))"
$B grep -q 'handle=0x0*[1-9a-f]' "$RUN/inject.out" || uifail "a5kinject rc $rc: no dlopen handle"
$B grep -q a5kinproc "/proc/$PID/maps" || uifail "a5kinproc.so is not mapped in im.elf"
i=0; st=wait
while [ $i -lt $UIWAIT ]; do
    if $B grep -q 'inproc: uicore UI running' "$RUN/ui.log" 2>/dev/null; then st=up; break; fi
    if $B grep -qE 'inproc: .*-> abort|inproc: app init FAILED' "$RUN/ui.log" 2>/dev/null; then st=abort; break; fi
    $B sleep 1; i=$((i + 1))
done
uilog
n=; read n < "/proc/$PID/comm" 2>/dev/null
[ "$n" = im.elf ] || loud "im.elf pid $PID died while the UI started"
case $st in
    up)    done_ok "UP (im.elf pid $PID, ${i} s)" ;;
    abort) uifail "the UI aborted its start (see ui.log lines above); it stays mapped but inactive" ;;
    *)     uifail "no 'uicore UI running' line in $RUN/ui.log after $UIWAIT s" ;;
esac
