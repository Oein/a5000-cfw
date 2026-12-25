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
#   1b. resident USB storage gate (docs/RE/usb/0005 s9): A5KRSYNC.SO + A5KINJ are md5-checked
#      and a5kresync.so is injected into im.elf. Its constructor installs a refuse-all Auto /
#      Mass Storage start gate (passes while no guard is loaded, refuses while the guard owns
#      the card). Missing payload, failed inject or no "gate installed" line = exit 1, stock:
#      the guard is never loaded without its gate.
#   2. sync; umount /setting                    (fails -> nothing changed, exit 1)
#   3. first run only: enroll = copy nflasha2 into SETTING.IMG through the card FS, verify
#      the raw sectors at the resolved LBA, then write the overlay header (commit mark)
#   4. insmod the guard                         (fails -> /setting re-mounted stock, exit 1)
#      (a resident module without "SHADOW active" = refused INERT, boot/0031: handled as a failure)
#   5. mount /setting (now served from the card image), insmod the one-shot settings reload
#   After step 4 there is no way back (the guard is permanent): later failures are logged
#   loudly with exit 2; the NAND stays protected, a power cycle returns the camera to stock.
#   The module loads only with its no-HOT-resume hook armed ("NOHOT armed", docs/RE/boot/0025):
#   a switch-off ends the session (settings saved to the card), the next power-on is stock,
#   and this launcher is run again to pick the card's settings up.
#   Already loaded -> part 1 is skipped (the second run goes straight to part 2).
#   USB (docs/RE/usb/0002): in USB Connection "Mass Storage" or "Auto" the camera hands the card
#   to a computer as a block device while the guard keeps writing its extents underneath; a
#   computer that deletes A5K/ files or formats the card makes the guard write over other files.
#   Part 1 requires MTP (03) or PC Remote (04) in the camera's settings. After reload it keeps
#   either safe mode, or switches the card-backed settings to MTP before continuing.
#   5a. ownership checker (docs/RE/boot/0028): `a5kstore watch` is started (it daemonizes) with
#      the two extents just resolved. Through /proc/a5k_emunand it re-resolves both files through
#      the card's file system whenever the card comes back (the guard writes nothing until it
#      says so) and every 10 s while the card is up, and tells the guard to hold while the
#      camera's own card file system is gone (USB mass storage). Not running = a card removal
#      ends in DETACHED (logged loudly; not a launch failure).
#   5b. engine resync (docs/RE/settings/0005, 0006): the camera built its setting models from the
#      NAND at boot, so right after the reload it still shows -- and on the next setting change
#      would store back -- the NAND values. a5kresync.so (injected in step 1b) waits for the
#      reload marker written here; it then calls the stock set-init for the current mode (what the stock mode selector
#      does), which re-reads the reloaded store. It waits without a time limit for a shooting
#      screen; its progress is in /android/a5k/resync.state (WAIT / OK / FAIL), its outcome in
#      resync.res. Still WAITing after A5K_RESYNC_WAIT s = pending (exit 5, not a failure: it
#      finishes by itself when a shooting screen opens); FAIL = exit 4.
#   5d. Wi-Fi access points (docs/RE/connectivity/0009): stock rebuilds its AP list at every Wi-Fi
#      start from /android/data/misc/wifi/wpa_supplicant.conf; Backup 0x013E0002/3 (in /setting,
#      i.e. the card image) only adds metadata. /android/data is outside the overlay: under the
#      guard its writes land in the per-session shadow and are gone at the next session. So, once
#      per guarded boot and only with the guard UP, the card copy A5K/WPA.CNF is written over that
#      file (through the guard: shadow rows on the card, never the NAND), and a small loop
#      (tmpfs wpasync.sh) copies the file back to A5K/WPA.CNF whenever it changes. Not fatal.
#
# Part 1c, USB channel (A5K_PARTS contains usbx and A5K/A5KUSBX.SO is on the card): inject the
#   ext-cmd plug-in a5kusbx.so (packages/custom-binary-app/usb, docs/RE/usb/0001-0002) so that a
#   computer on the USB cable (MTP mode) can read logs, ask for the status and arm a launcher run.
#   Absent on the card = skipped. A failure is logged and does not change the exit code.
#
# Part 2, custom UI (only after part 1 is up, or when part 1 is not requested):
#   6. already injected (a5kinproc mapped in im.elf) -> nothing to do. A5KUI.SO and A5KINJ
#      both absent on the card -> emuNAND only (exit 0). Otherwise copy both to tmpfs, md5
#      against MD5SUMS, inject with a5kinject (ptrace + dlopen inside im.elf), then verify:
#      dlopen handle != 0, im.elf alive with the same pid, the .so mapped in its address
#      space, and the UI's own log line "uicore UI running" in /android/a5k/ui.log.
#   A UI failure never touches part 1: the guard and the overlay stay as they are.
#
# Progress is recorded in /android/a5k/launch.stage for status readers.
#
# Exit: 0 = everything requested is up (or already up), or the UI payload is absent
#       1 = failed, camera stock (part 1 failed before the guard loaded; part 2 not tried)
#       2 = failed after an irreversible step (guard loaded, or im.elf lost during the
#           inject); power cycle returns the camera to stock
#       3 = UI not up (copy / md5 / inject / verify failed), im.elf alive; part 1 unaffected
#       4 = everything requested is up, but the engine was NOT re-synced after the settings
#           reload (the resync failed, or A5K_FAULT=resync): the camera shows the
#           internal-NAND values, and a setting change in the stock menu would store them over
#           the card values. The card values are intact until then. Our UI re-tries the resync
#           before its first setting write and refuses the write if it still fails. Selecting
#           a shooting mode in the stock mode selector also re-syncs.
#       5 = everything requested is up; the engine resync is still PENDING: a5kresync.so waits for
#           a shooting screen (a menu, playback or a dialog is in front) and finishes by itself
#           (resync.res / resync.done). Not a failure. Until then the camera shows the internal-NAND
#           values; a stock-menu change of image size / aspect / quality made before it is repaired
#           to the card values, other settings changed then are logged (docs/RE/settings/0006 s4).
# Env (optional): A5K_CARD (default /android/mnt/sdcard), A5K_DISK (default /dev/mmca),
# A5K_PARTS=emunand,ui,usbx (default all three; "ui" alone = UI without the emuNAND, "emunand"
# alone = no UI, "usbx" alone = only the USB channel on a stock camera),
# A5K_UI_WAIT (seconds to wait for the UI log line, default 180),
# A5K_RESYNC_WAIT (seconds to wait for the resync result before calling it pending, default 15),
# A5K_REENROLL=1 (re-enroll the overlay image from the camera's /setting, discarding the card's
# /setting contents; the way out after an interrupted flush),
# A5K_FAULT=enroll|insmod (TEST ONLY: inject a failure after the umount to exercise the
# stock-restore path), A5K_FAULT=resync (TEST ONLY: hold the engine resync -- the gate is still
# installed; a later run of the launcher releases it, which lets a test capture the stale state
# in between).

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
PARTS=${A5K_PARTS:-emunand,ui,usbx}
case ",$PARTS," in *,emunand,*) DO_EMU=1 ;; *) DO_EMU=0 ;; esac
case ",$PARTS," in *,ui,*) DO_UI=1 ;; *) DO_UI=0 ;; esac
case ",$PARTS," in *,usbx,*) DO_USBX=1 ;; *) DO_USBX=0 ;; esac
USBX=n/a                      # USB channel outcome (part 1c), for the result line
BK=/usr/bin/bk.elf            # stock Backup tool: 01 Auto, 02 Mass Storage, 03 MTP, 04 PC Remote
UIWAIT=${A5K_UI_WAIT:-180}  # Include the worker's 150-second panel OSD wait.
RSWAIT=${A5K_RESYNC_WAIT:-15}
RSYNC=n/a                     # engine resync outcome (part 1b), for the result line
DLOPEN=c37cc                  # __libc_dlopen_mode in the firmware 1.10 libc-2.11.2 (Thumb)
EMU=skipped                   # part 1 outcome, for the result line
STEP=1                        # progress step (prog)
WHY=card                      # what a failure is about, for status readers: card usb guard power

log() {
    up=; read up _x < /proc/uptime
    echo "a5k-launch: $*"
    echo "$($B date '+%Y-%m-%d %H:%M:%S' 2>/dev/null) up=$up $*" >> "$LOG" 2>/dev/null
}
prog() { [ -n "$2" ] && STEP=$1 && shift; echo "$STEP/4 $1" > "$RUN/launch.stage" 2>/dev/null; return 0; }   # [step] key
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
    prog "fail-$WHY"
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
    prog fail-power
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
usbmode() {
    # Firmware 1.10 returns 255 even after printing a successful read.
    v=$($BK r 0107001F 2>/dev/null); status=$?
    case "$status" in 0|255) ;; *) return 1 ;; esac
    header='id:0107001f size:1 data:
'
    case "$v" in "$header"[0-9][0-9],) ;; *) return 1 ;; esac
    v=${v#"$header"}
    echo "${v%,}"
}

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

# ---- 5a. ownership checker (docs/RE/boot/0028); needs $T and the extents in $RUN/extents -------
watcher() {
    [ -f /proc/a5k_emunand ] || { log "*** WATCH: /proc/a5k_emunand absent (module without the state node): card returns cannot be verified, a card removal ends in DETACHED ***"; return 0; }
    for p in $($B pidof a5kstore 2>/dev/null); do
        # argv is NUL-separated; busybox grep matches inside it (the camera's busybox has no tr)
        if $B grep -q "watch" "/proc/$p/cmdline" 2>/dev/null; then
            echo "$p" > "$RUN/watch.pid"
            log "WATCH: ownership checker already running (pid $p)"
            return 0
        fi
    done
    set -- $(cat "$RUN/extents" 2>/dev/null)
    [ $# = 4 ] || { log "*** WATCH: no extents recorded in $RUN/extents: ownership checker NOT started (a card removal ends in DETACHED) ***"; return 0; }
    o=$("$RUN/a5kstore" watch "$DISK" $1 $2 $3 $4 "$CARD" 2>&1)
    case "$o" in watch=started\ pid=*)
            echo "${o#watch=started pid=}" > "$RUN/watch.pid"
            log "WATCH: ownership checker started ($o; log $RUN/watch.log)" ;;
        *) log "*** WATCH: ownership checker did not start ($o): a card removal ends in DETACHED ***" ;; esac
    $B sleep 1
    l=; read l < /proc/a5k_emunand; log "  guard: ${l%% why=*}"
}

# ---- 1b. resident USB storage gate (docs/RE/usb/0005 §9), still in the checks phase ---------
# a5kresync.so stays mapped in im.elf for the boot. Its constructor installs a refuse-all Auto /
# Mass Storage start gate that passes while no guard is loaded and refuses while the guard owns
# the card. It is injected here, before the guard, so there is no window without the gate, and
# the guard is not loaded without it (a card export under the guard is never possible). Its
# engine resync waits for the reload marker written at the end of part 1 (step 5b collects it).
# Failure here is before any change: the camera stays stock.
EARLY=0
gate() {
    o=$(stage A5KRSYNC.SO a5kresync.so) || fail "USB storage gate payload unusable: $o -- the guard is not loaded without its gate"
    o=$(stage A5KINJ a5kinject) || fail "USB storage gate payload unusable: $o -- the guard is not loaded without its gate"
    WHY=guard
    if [ "$A5K_FAULT" = resync ]; then echo hold > "$RUN/resync.hold"; log "TEST FAULT: engine resync held (the gate is still installed)"
    else $B rm -f "$RUN/resync.hold"; fi
    if $B grep -q a5kresync "/proc/$PID/maps" 2>/dev/null; then
        log "GATE: a5kresync.so already mapped in im.elf (earlier run in this boot)"
    else
        log "GATE: injecting $RUN/a5kresync.so into im.elf pid $PID (before the guard)"
        "$RUN/a5kinject" $PID "$RUN/a5kresync.so" $DLOPEN > "$RUN/inject.out" 2>&1; rc=$?
        while read x; do log "  $x"; done < "$RUN/inject.out"
        n=; read n < "/proc/$PID/comm" 2>/dev/null
        [ "$n" = im.elf ] || fail "im.elf pid $PID is gone after the gate inject (now: $(imelf || echo none)); nothing else was changed"
        $B grep -q 'handle=0x0*[1-9a-f]' "$RUN/inject.out" || fail "gate inject failed (a5kinject rc $rc, no dlopen handle) -- the guard is not loaded without its gate"
    fi
    i=0; g=
    while [ $i -lt 10 ]; do
        g=; [ -f "$RUN/resync.log" ] && while read x; do case "$x" in *"usb-gate: "*) g=$x ;; esac; done < "$RUN/resync.log"
        case "$g" in *"usb-gate: resident storage start gate installed"*) break ;; esac
        $B sleep 1; i=$((i + 1))
    done
    case "$g" in *"usb-gate: resident storage start gate installed"*) log "GATE: ${g#*usb-gate: }" ;;
        *) fail "resident USB storage gate not installed (${g:-no usb-gate line in $RUN/resync.log}) -- the guard is not loaded without it" ;; esac
    EARLY=1
}

emunand_up() {
# ---- 1. checks (camera untouched) ---------------------------------------------------------
PID=$(imelf) || { WHY=power; fail "im.elf is not running"; }
$B grep -q '^/dev/nflasha2 /setting vfat ' /proc/mounts || { WHY=power; fail "/setting is not the stock nflasha2 vfat mount"; }
[ -d "$DIR" ] || fail "$DIR missing"
set -- $($B ls -l "$DISK" 2>/dev/null)
[ "${1#b}" != "$1" ] && [ "$5" = "250," ] && [ "$6" = 10 ] || fail "$DISK is not block device 250,10 (got: $*)"
WHY=usb
case "$(usbmode)" in       # docs/RE/usb/0002: Mass Storage / Auto hand the card to a computer under the guard
    03|04) ;;
    01) fail "USB Connection is set to Auto: it can export the card as a block device. Select MTP or PC Remote, then start again" ;;
    02) fail "USB Connection is set to Mass Storage: it exports the card as a block device. Select MTP or PC Remote, then start again" ;;
    *)  fail "USB Connection mode could not be verified. Select MTP or PC Remote, then start again" ;;
esac
WHY=card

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
# the store keeps no data across sessions (rows are per session), only this header: if a power cut
# tore it (the module rewrites it once at load, with the session nonce), re-creating it loses nothing
[ $rc = 0 ] || fail "store header at lba $E invalid (rc $rc): $o$(terr) -- if the card was not changed, re-create it (no data is lost): $T hdr $DIR/EMUNAND.BIN $E"
o=$(tool vhdr "$DISK" $L lovl $ST $NS); rc=$?
case $rc in
    0) ENROLL=0; log "overlay image enrolled (header ok at lba $L)" ;;
    3) ENROLL=1; log "overlay image has no header -> first run, will enroll" ;;
    *) if [ "$A5K_REENROLL" = 1 ]; then ENROLL=1; log "overlay header at lba $L invalid (rc $rc) -- A5K_REENROLL=1: re-enrolling"
       else fail "overlay header at lba $L invalid (rc $rc): $o$(terr) -- refusing (file moved or damaged, or a power cut while the module rewrote the header). To discard the card's /setting image and re-enroll it from the camera's /setting, run: A5K_REENROLL=1 sh $DIR/LAUNCH.SH"; fi ;;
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
prog 2 guard
gate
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
# boot/0031: a load refused while a card bio was still in flight leaves the module resident but
# INERT (insmod rc 0, nothing patched, NAND path stock). Only "SHADOW active" means the guard is on.
if ! $B dmesg | $B grep -q 'a5k_nandguard: SHADOW active'; then
    log "  dmesg: $($B dmesg | $B grep -E 'a5k_nandguard: .*(INERT|TIMED OUT|not loading|REFUSED|abort|failed)' | last)"
    WHY=power
    fail "guard module resident but NOT engaged (load refused with a card I/O in flight): camera stays stock; power-cycle before the next launch"
fi
UMOUNTED=0
prog 3 settings
$B dmesg | $B grep -E 'a5k_nandguard: (SDSTORE ready|LOVL on|SHADOW active|NOHOT armed)' | while read l; do log "  $l"; done
# boot/0025: the module refuses to load unless a power-off can be made to end the session (no HOT
# resume of a guarded session); a module without that line is not this build -- say so loudly
$B dmesg | $B grep -q 'a5k_nandguard: NOHOT armed' || loud "guard loaded WITHOUT the no-HOT-resume mechanism (no 'NOHOT armed' line): do NOT switch the camera off; end the session with a battery pull"
log "NOTE: switching the camera off ENDS this session (the settings are saved to the card); the next power-on is stock -- run the launcher again"

# ---- 5. mount /setting from the overlay, reload the settings RAM image --------------------
$B mount -t vfat -o $MOPT /dev/nflasha2 /setting || loud "mount /setting over the overlay failed (rc $?)"
$B insmod "$RUN/bkreload.ko" 2>/dev/null    # init always returns an error by design
l=$($B dmesg | $B grep 'a5k_bkreload: ' | last)
case "$l" in *"a5k_bkreload: reloaded from file"*"baseline used"*) log "  $l" ;;
    *"a5k_bkreload: reloaded from file"*) log "  $l"; log "*** settings reload ran WITHOUT the boot-time baseline ***" ;; *) loud "settings reload failed: ${l:-no a5k_bkreload line}" ;; esac
u=$(usbmode)        # Keep restored MTP or PC Remote during the card session.
case "$u" in
03|04) ;;
*)
    # Stock bk.elf can return 255 after applying the write. Verify the resulting mode.
    $BK w 0107001F 03 >/dev/null 2>&1
    if [ "$(usbmode)" = 03 ]; then log "USB Connection was '$u' in the card's settings: set to MTP for this session (card copy only)"
    else loud "Reloaded USB mode is unsafe or unverified and could not be set to MTP. Disconnect USB and power-cycle"; fi
    ;;
esac
PID2=$(imelf) || loud "im.elf vanished"
log "emuNAND UP (enroll=$ENROLL store=$E image=$L im.elf=$PID2)"
EMU=up
echo "$E $ES $L $LS" > "$RUN/extents"
watcher
$B rm -f "$RUN/resync.done" "$RUN/resync.res"
echo "$l" > "$RUN/bkreload.done"          # tmpfs marker: the store was reloaded in this boot
}

# copy a card payload file to tmpfs and check it against MD5SUMS; $1=card name $2=tmpfs name
# prints the reason and returns 1 on failure (never exits)
stage() {
    [ -f "$DIR/$1" ] || { echo "$REL/$1 missing on the card"; return 1; }
    $B rm -f "$RUN/$2"; $B cp "$DIR/$1" "$RUN/$2" || { echo "copy $1 to $RUN failed"; return 1; }
    $B chmod 755 "$RUN/$2" || { echo "chmod $RUN/$2 failed"; return 1; }
    w=$(want_md5 "$1") || { echo "no md5 for $1 in $REL/MD5SUMS"; return 1; }
    g=$(md5of "$RUN/$2")
    [ "$g" = "$w" ] || { $B rm -f "$RUN/$2"; echo "$1 md5 $g != $w (MD5SUMS)"; return 1; }
    return 0
}

# ---- 5b. engine resync (settings/0005): re-read the reloaded store into the camera's models ----
resync() {
    RSYNC=failed
    if [ "$A5K_FAULT" = resync ]; then log "TEST FAULT: resync skipped"; RSYNC=skipped; return 0; fi
    if [ $EARLY = 1 ]; then         # injected in step 1b; it starts now that bkreload.done exists
        PID=$(imelf) || { log "RESYNC FAIL: im.elf is not running"; return 0; }
        resync_wait; return 0
    fi
    if [ ! -f "$DIR/A5KRSYNC.SO" ]; then
        log "*** RESYNC: $REL/A5KRSYNC.SO absent -- the camera keeps the internal-NAND values until a mode is selected ***"
        RSYNC=absent; return 0
    fi
    o=$(stage A5KRSYNC.SO a5kresync.so) || { log "RESYNC FAIL: $o"; return 0; }
    o=$(stage A5KINJ a5kinject) || { log "RESYNC FAIL: $o"; return 0; }
    PID=$(imelf) || { log "RESYNC FAIL: im.elf is not running"; return 0; }
    if $B grep -q a5kresync "/proc/$PID/maps" 2>/dev/null; then   # dlopen would not run it again
        if [ -f "$RUN/resync.hold" ]; then     # an earlier A5K_FAULT=resync run held it: release
            $B rm -f "$RUN/resync.hold"; log "RESYNC: releasing the resync held by an earlier A5K_FAULT=resync run"
            resync_wait; return 0
        fi
        r=; [ -f "$RUN/resync.res" ] && read r < "$RUN/resync.res"
        st=; [ -f "$RUN/resync.state" ] && read st < "$RUN/resync.state"
        case "$r:$st" in
            OK*) RSYNC=ok; log "RESYNC OK (earlier run in this boot): ${r#OK }" ;;
            :WAIT*) RSYNC=pending; log "RESYNC PENDING: a5kresync.so (injected earlier in this boot) still waits: ${st#WAIT }" ;;
            *) log "RESYNC FAIL: a5kresync.so already injected in this boot (its result: ${r:-none}); power-cycle to retry" ;;
        esac
        return 0
    fi
    log "RESYNC: injecting $RUN/a5kresync.so into im.elf pid $PID"
    "$RUN/a5kinject" $PID "$RUN/a5kresync.so" $DLOPEN > "$RUN/inject.out" 2>&1; rc=$?
    while read x; do log "  $x"; done < "$RUN/inject.out"
    n=; read n < "/proc/$PID/comm" 2>/dev/null
    [ "$n" = im.elf ] || loud "im.elf pid $PID is gone after the resync inject (now: $(imelf || echo none))"
    $B grep -q 'handle=0x0*[1-9a-f]' "$RUN/inject.out" || { log "RESYNC FAIL: a5kinject rc $rc: no dlopen handle"; return 0; }
    resync_wait
}
resync_wait() {     # collect the outcome of the injected a5kresync.so ($PID = im.elf)
    i=0; r=
    while [ $i -lt $RSWAIT ]; do
        [ -f "$RUN/resync.res" ] && { read r < "$RUN/resync.res"; [ -n "$r" ] && break; }
        $B sleep 1; i=$((i + 1))
        if [ $i = 4 ] && [ -f "$RUN/resync.state" ]; then st=; read st < "$RUN/resync.state"; case "$st" in WAIT*) prog 3 wait ;; esac; fi
    done
    [ -f "$RUN/resync.log" ] && while read x; do log "  resync.log: $x"; done < "$RUN/resync.log"
    n=; read n < "/proc/$PID/comm" 2>/dev/null
    [ "$n" = im.elf ] || loud "im.elf pid $PID died during the resync"
    st=; [ -f "$RUN/resync.state" ] && read st < "$RUN/resync.state"
    case "$r" in
        OK*) RSYNC=ok; log "RESYNC OK: ${r#OK }" ;;
        "")  case "$st" in
                 WAIT*) RSYNC=pending; log "RESYNC PENDING: ${st#WAIT } -- a5kresync.so keeps waiting for a shooting screen and finishes on its own (resync.res)" ;;
                 *)     log "RESYNC FAIL: no result in $RUN/resync.res after $RSWAIT s (state: ${st:-none})" ;;
             esac ;;
        *)   log "RESYNC FAIL: $r" ;;
    esac
    return 0
}

# ---- 5d. Wi-Fi access points: card copy <-> /android/data under the guard (connectivity/0009) ----
WPA=/android/data/misc/wifi/wpa_supplicant.conf
guard_up() {    # the guard is resident and UP: a write to /android/data lands in its shadow
    $B grep -q "^$MOD " /proc/modules 2>/dev/null && [ -f /proc/a5k_emunand ] || return 1
    l=; read l < /proc/a5k_emunand
    case "$l" in "state=UP "*) return 0 ;; esac
    return 1
}
wpa_ok() {      # plausible supplicant file: 1..65536 bytes with the stock ctrl_interface= line
    set -- "$1" $($B ls -l "$1" 2>/dev/null)
    [ "${6:-0}" -gt 0 ] 2>/dev/null && [ "$6" -le 65536 ] && $B grep -q '^ctrl_interface=' "$1"
}
wpa() {
    p=; [ -f "$RUN/wpa.pid" ] && read p < "$RUN/wpa.pid"
    if [ -n "$p" ] && $B grep -q wpasync "/proc/$p/cmdline" 2>/dev/null; then
        log "WPA: card sync already running (pid $p)"; return 0
    fi
    guard_up || { log "*** WPA: guard not UP -- Wi-Fi access points neither restored nor saved to the card ***"; return 0; }
    if [ ! -f "$RUN/wpa.restored" ]; then      # once per boot: a later run must not undo this session's changes
        if [ ! -f "$DIR/WPA.CNF" ]; then
            log "WPA: no $REL/WPA.CNF yet -- the camera's own access point list is used"
        else
            $B rm -f "$RUN/wpa.new"
            $B cp "$DIR/WPA.CNF" "$RUN/wpa.new" && wpa_ok "$RUN/wpa.new" ||
                { log "*** WPA: $REL/WPA.CNF unreadable or not a supplicant file -- not restored, not synced ***"; $B rm -f "$RUN/wpa.new"; return 0; }
            m=$(md5of "$RUN/wpa.new")
            if [ "$m" = "$(md5of "$WPA")" ]; then
                log "WPA: $REL/WPA.CNF already matches the camera's file"
            elif [ -f "$WPA" ] && guard_up && cat "$RUN/wpa.new" > "$WPA" && $B sync && [ "$(md5of "$WPA")" = "$m" ]; then
                # in place: keeps the stock owner (1000:1010) and mode (0660) of the file
                log "WPA: restored $REL/WPA.CNF ($($B grep -c 'network={' "$WPA") networks) over $WPA (guard shadow)"
            else
                log "*** WPA: restoring $REL/WPA.CNF failed (camera file missing or not written) -- not synced this session ***"
                $B rm -f "$RUN/wpa.new"; return 0
            fi
            $B rm -f "$RUN/wpa.new"
        fi
        echo restored > "$RUN/wpa.restored"
        md5of "$WPA" > "$RUN/wpa.md5"          # baseline: only a change in this session is copied
    fi
    # The loop runs from tmpfs (no open file on the card) and writes the card only while the guard is
    # UP, i.e. while the card is in and owned by this session. It copies a changed file once it is
    # unchanged for one more interval, to WPA.TMP first, then renames it over WPA.CNF.
    cat > "$RUN/wpasync.sh" <<'EOF'
B=busybox; WPA=$1; DIR=$2; RUN=$3; LOG=$4
log() { up=; read up _x < /proc/uptime; echo "$($B date '+%Y-%m-%d %H:%M:%S' 2>/dev/null) up=$up WPA: $*" >> "$LOG" 2>/dev/null; }
md5of() { set -- $($B md5sum "$1" 2>/dev/null); echo "$1"; }
saved=; [ -f "$RUN/wpa.md5" ] && read saved < "$RUN/wpa.md5"
prev=
while :; do
    $B sleep 2
    l=; read l < /proc/a5k_emunand 2>/dev/null
    case "$l" in "state=UP "*) ;; *) prev=; continue ;; esac
    m=$(md5of "$WPA")
    if [ -z "$m" ] || [ "$m" = "$saved" ]; then prev=; continue; fi
    [ "$m" = "$prev" ] || { prev=$m; continue; }
    $B rm -f "$RUN/wpa.cap"
    $B cp "$WPA" "$RUN/wpa.cap" 2>/dev/null && [ "$(md5of "$RUN/wpa.cap")" = "$m" ] || continue
    if ! $B grep -q '^ctrl_interface=' "$RUN/wpa.cap"; then
        log "not copied: the camera's file has no ctrl_interface= line"; saved=$m; continue
    fi
    $B rm -f "$DIR/WPA.TMP"
    if $B cp "$RUN/wpa.cap" "$DIR/WPA.TMP" && [ "$(md5of "$DIR/WPA.TMP")" = "$m" ] && $B mv -f "$DIR/WPA.TMP" "$DIR/WPA.CNF"; then
        saved=$m; echo "$m" > "$RUN/wpa.md5"
        log "saved to the card ($($B grep -c 'network={' "$RUN/wpa.cap") networks)"
    else
        log "card write failed; retrying"; prev=
    fi
    $B rm -f "$RUN/wpa.cap"
done
EOF
    sh "$RUN/wpasync.sh" "$WPA" "$DIR" "$RUN" "$LOG" < /dev/null > /dev/null 2>&1 &
    echo $! > "$RUN/wpa.pid"
    log "WPA: card sync started (pid $!)"
}

prog 1 card
if [ $DO_EMU = 1 ]; then
    if $B grep -q "^$MOD " /proc/modules 2>/dev/null; then
        # an engaged guard has its state node (or, if that failed, its "SHADOW active" line); an
        # INERT one (boot/0031) has neither: the camera is stock, so no UI on top of it
        [ -f /proc/a5k_emunand ] || $B dmesg | $B grep -q 'a5k_nandguard: SHADOW active' ||
            { WHY=power; fail "guard module resident but NOT engaged (an earlier load was refused with a card I/O in flight): camera is stock; power-cycle before the next launch"; }
        case "$(usbmode)" in
            03|04) ;;
            *) loud "Resident guard USB mode is unsafe or unverified. Disconnect USB and power-cycle" ;;
        esac
        log "emuNAND: guard already loaded -- part 1 skipped"; EMU=already
        [ -f "$RUN/bkreload.done" ] && { [ -f "$RUN/resync.done" ] && RSYNC=ok || resync; }
        T=$RUN/a5kstore; [ -x "$T" ] && watcher
        wpa
    else
        emunand_up
        wpa
        resync
    fi
else
    log "emuNAND: not requested (A5K_PARTS=$PARTS)"
fi

# ---- 5c. USB channel: inject a5kusbx.so into im.elf (docs/RE/usb/0002) --------------------
usbx() {
    if [ ! -f "$DIR/A5KUSBX.SO" ]; then USBX=absent; return 0; fi
    PID=$(imelf) || { USBX=failed; log "USBX FAIL: im.elf is not running"; return 0; }
    if $B grep -q a5kusbx "/proc/$PID/maps" 2>/dev/null; then USBX=already; return 0; fi
    o=$(stage A5KUSBX.SO a5kusbx.so) || { USBX=failed; log "USBX FAIL: $o"; return 0; }
    o=$(stage A5KINJ a5kinject) || { USBX=failed; log "USBX FAIL: $o"; return 0; }
    log "USBX: injecting $RUN/a5kusbx.so into im.elf pid $PID"
    # usbx is optional: a failed or timed-out inject is logged and the launcher goes on to the UI.
    # a5kinject bounds the call (A5K_INJ_TIMEOUT s) and on a timeout puts im.elf's thread back where
    # it was (docs/RE/usb/0004); the library starts its channel on a thread of its own, so the
    # 'a5kusbx proto' line can follow the inject by a moment.
    A5K_INJ_TIMEOUT=${A5K_USBX_INJ_TIMEOUT:-20} "$RUN/a5kinject" $PID "$RUN/a5kusbx.so" $DLOPEN > "$RUN/inject.out" 2>&1; rc=$?
    while read x; do log "  $x"; done < "$RUN/inject.out"
    n=; read n < "/proc/$PID/comm" 2>/dev/null
    [ "$n" = im.elf ] || loud "im.elf pid $PID is gone after the USB channel inject (now: $(imelf || echo none))"
    case $rc in
        0) ;;
        3) log "USBX FAIL: a5kinject rc 3: fault inside dlopen, call aborted, im.elf continues -- USB channel not available" ;;
        4) log "USBX FAIL: a5kinject rc 4: dlopen did not return in time, call aborted, im.elf continues -- USB channel not available" ;;
        5) log "USBX FAIL: a5kinject rc 5: im.elf could not be stopped to abort the call; the injector releases it in the background" ;;
        6) log "USBX FAIL: a5kinject rc 6: im.elf did not stop for the attach; nothing injected" ;;
        *) log "USBX FAIL: a5kinject rc $rc" ;;
    esac
    if [ $rc != 0 ]; then USBX=failed; return 0; fi
    i=0
    while [ $i -lt 20 ]; do
        $B grep -q 'a5kusbx proto' "$RUN/usbx.log" 2>/dev/null && break
        $B sleep 1; i=$((i + 1))
    done
    if $B grep -q a5kusbx "/proc/$PID/maps" && $B grep -q 'a5kusbx proto' "$RUN/usbx.log" 2>/dev/null; then
        USBX=up; l=; while read x; do case "$x" in *"a5kusbx proto"*) l=$x ;; esac; done < "$RUN/usbx.log"; log "  usbx.log: $l"
    else USBX=failed; log "USBX FAIL: a5kinject rc $rc, not mapped or no 'a5kusbx proto' line in $RUN/usbx.log after 20 s"; fi
    return 0
}
if [ $DO_USBX = 1 ]; then usbx; else USBX="not requested"; fi

# ---- 6. custom UI: inject a5kinproc.so into im.elf -----------------------------------------
done_ok() {
    # a resync the launcher could not do may still have been done by the UI (a5kinproc retries at start)
    if [ "$RSYNC" != ok ] && [ "$RSYNC" != n/a ] && [ -f "$RUN/resync.done" ]; then RSYNC="ok (by the UI)"; fi
    case "$RSYNC" in
        ok*|n/a) prog 4 done; log "result: emuNAND $EMU, resync $RSYNC, usbx $USBX, UI $1 (exit 0)"; $B rm -rf "$RUN/launch.lock"; exit 0 ;;
        pending)
            prog 4 pending
            log "engine re-sync pending: it runs by itself when a shooting screen opens; a stock menu change before that is repaired for image size / aspect / quality and logged for the rest"
            log "result: emuNAND $EMU, resync pending, usbx $USBX, UI $1 (exit 5)"; $B rm -rf "$RUN/launch.lock"; exit 5 ;;
    esac
    prog 4 nosync
    log "*** engine NOT re-synced after the settings reload: the camera shows the internal-NAND values; do not change settings in the stock menu this session (or select a shooting mode first) ***"
    log "result: emuNAND $EMU, resync $RSYNC, usbx $USBX, UI $1 (exit 4)"
    $B rm -rf "$RUN/launch.lock"
    exit 4
}
uifail() {  # UI not up; im.elf alive; part 1 untouched
    prog fail-ui
    log "UI FAIL: $*"
    log "result: emuNAND $EMU, resync $RSYNC, usbx $USBX, UI NOT UP (exit 3)"
    $B rm -rf "$RUN/launch.lock"
    exit 3
}
uilog() {   # copy the UI's own tmpfs log into the card log (it lives in RAM only)
    [ -f "$RUN/ui.log" ] || return 0
    n=0
    while read l; do n=$((n + 1)); [ $n -le 40 ] && log "  ui.log: $l"; done < "$RUN/ui.log"
}

if [ "$RSYNC" = pending ]; then prog 4 wait; else prog 4 ui; fi
[ $DO_UI = 1 ] || done_ok "not requested (A5K_PARTS=$PARTS)"
PID=$(imelf) || uifail "im.elf is not running"
if $B grep -q a5kinproc "/proc/$PID/maps" 2>/dev/null; then
    done_ok "already injected (im.elf pid $PID)"
fi
if [ ! -f "$DIR/A5KUI.SO" ] && [ ! -f "$DIR/A5KINJ" ]; then
    done_ok "payload absent on the card ($REL/A5KUI.SO, $REL/A5KINJ) -> emuNAND only"
fi
o=$(stage A5KUI.SO a5kinproc.so) || uifail "$o"
o=$(stage A5KINJ a5kinject) || uifail "$o"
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
