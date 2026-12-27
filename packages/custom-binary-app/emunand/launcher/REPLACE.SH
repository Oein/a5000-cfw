#!/bin/sh
# REPLACE.SH - start the im.elf-free firmware (engine_host + SD guard + watcher + UI) from the
# files in the card's A5K/ folder. NOT RUN ON HARDWARE YET. See launcher/README.md and
# packages/custom-firmware/docs/CARD_START.md.
#
#   sh /android/a5k/replace.sh           full start
#   sh /android/a5k/replace.sh --check   all checks up to the first persistent change, then stop
#
# Entry precondition (a separate step, not done here): im.elf is not running, nothing has mounted
# the card, /android is a tmpfs, and two files were copied from the card:
#   A5K/REPLACE.SH -> /android/a5k/replace.sh      A5K/A5KBOOT -> /android/a5k/a5kstore (mode 755)
#
# Order: every check, then /setting read-only, then (blank card only) the overlay copy, then the
# engine up to its SD gate, the guard, the overlay /setting, and only then appFw and the UI.
# Physical NAND /setting is never mounted or remounted read-write here. Any failure stops the start;
# recover with a power cycle.
set -u
D=/android/a5k
DISK=/dev/mmca
CARD=/android/mnt/sdcard
SETTING_DEV=/dev/nflasha2
LOG=$D/replace.log
EH=$D/engine.log
STORE_MIN=1179656       # 8 + 131072 x 9 sectors
OVERLAY_MIN=26632       # 8 + 26624 sectors
START=12800             # /setting (nflasha2) on the flash, in sectors
COUNT=26624
MODULES='osal_utm osal_uipc utimer backup osal_ulogio input udate indctr i2c sircs stream stream2 usb_portMonitor usbg_sen usb_extcmd kikilog dmm upm nfc grm_ma grm_gles hdmi cec accel mag compass mcmn_drv ms_drv mmc_drv sprop'

STEP=entry
HOLDER=                 # pid of the process that keeps the card powered
RAWLOG=0                # 1: the card is ours, unmounted, and its log file may be written raw
GUARD=none              # none | loading | up
CHECK=0

log() {
    read up _ < /proc/uptime
    echo "$up [$STEP] $*" >> "$LOG"
    echo "$up [$STEP] $*"
}
# Copy the log to the card. Raw while FuFsys has not mounted it, through FuFsys afterwards.
# (With the guard up this runs only on failure: the raw open would look like a USB hand-over.)
# Only a preallocated A5K/REPLACE.LOG is written. Errors never change the result.
save_log() {
    {
        busybox cat "$LOG"
        if [ -f "$EH" ]; then echo "--- engine.log"; busybox tail -n 60 "$EH"; fi
        if [ -f "$D/ui.log" ]; then echo "--- ui.log"; busybox tail -n 30 "$D/ui.log"; fi
        echo "--- dmesg"; busybox dmesg | busybox grep 'a5k_' | busybox tail -n 60
    } > "$D/log.all" 2>/dev/null
    ./a5kstore logpad log.all log.pad 65536 2>/dev/null || return 0
    if busybox grep -q "^[^ ]* $CARD fuse.FuFsys " /proc/mounts; then
        [ -f "$CARD/A5K/REPLACE.LOG" ] && ./a5kstore fput "$CARD/A5K/REPLACE.LOG" 0 log.pad 65536 >/dev/null 2>&1
    elif [ "$RAWLOG" = 1 ]; then
        ./a5kstore rawput "$DISK" A5K/REPLACE.LOG log.pad >/dev/null 2>&1
    fi
    return 0
}
holder_alive() { [ -d "/proc/$HOLDER" ] && ! busybox grep -q '^State:.Z' "/proc/$HOLDER/status"; }
release_card() {
    [ -n "$HOLDER" ] || return 0
    kill "$HOLDER" 2>/dev/null
    i=0
    while holder_alive; do
        if [ "$i" -ge 10 ]; then       # still inside a native open (no card): it holds no handle
            [ "$(busybox cat card.state 2>/dev/null)" = open ] || kill -9 "$HOLDER" 2>/dev/null
            HOLDER=
            return 1
        fi
        i=$((i+1)); busybox sleep 1
    done
    wait "$HOLDER"
    rc=$?
    HOLDER=
    return $rc
}
fail() {
    log "STOP: $*"
    # Before the guard is proven, no writable /setting may stay mounted.
    if [ "$GUARD" != up ] && busybox grep -q "^$SETTING_DEV /setting vfat rw" /proc/mounts; then
        busybox mount -o remount,ro /setting || busybox umount /setting || log "/setting is still writable"
    fi
    save_log
    release_card
    log "start abandoned; power-cycle before anything else"
    exit 1
}

is_tmpfs() { busybox grep "^[^ ]* $1 " /proc/mounts | busybox tail -n 1 | busybox grep -q "^[^ ]* $1 tmpfs "; }
no_stock() { [ -z "$(pidof im.elf)" ] || fail "im.elf is running"; }
engine_ok() {
    no_stock
    [ -n "$(pidof engine_host)" ] || fail "engine_host exited"
}
appfw_not_started() { ! busybox grep -q 'returned; appFw' "$EH" || fail "appFw started before the guard"; }
card_unmounted() {
    busybox grep -q -e "^/dev/mmc" -e "^[^ ]* $CARD " /proc/mounts && fail "the card is mounted"
    return 0
}
number() { case "$1" in ''|*[!0123456789]*) return 1 ;; esac; }
hexdigits() { case "$1" in *[!0123456789abcdef]*) return 1 ;; esac; [ "${#1}" = "$2" ]; }
kv() {  # kv KEY WORDS... -> value of KEY=
    key=$1; shift
    for word in $*; do
        case "$word" in "$key"=*) echo "${word#*=}"; return 0 ;; esac
    done
    return 1
}
card_node() {
    [ -b "$DISK" ] || fail "$DISK missing"
    set -- $(busybox ls -l "$DISK")
    [ "$5" = '250,' ] && [ "$6" = 10 ] || fail "$DISK is not the SD disk node"
}
extent() {  # extent NAME MIN -> "FS LBA SECTORS"
    line=$(./a5kstore resolve "$DISK" "A5K/$1" 2>&1) || { echo "$1: $line"; return 1; }
    f=$(kv fs $line) && l=$(kv lba $line) && s=$(kv sectors $line) && b=$(kv bytes $line) || return 1
    number "$l" && number "$s" && number "$b" || return 1
    [ "$(kv contiguous $line)" = 1 ] && [ "$(kv extents $line)" = 1 ] || { echo "$1: fragmented"; return 1; }
    case "$f" in fat32|exfat) ;; *) return 1 ;; esac
    [ "$l" -gt 0 ] && [ "$s" -ge "$2" ] && [ $((l + s)) -gt "$l" ] || { echo "$1: too small"; return 1; }
    echo "$f $l $s"
}
card_mode() {  # strict USB Connection read of the overlay for nonce $1; only 03 (MTP) and 04 (PC Remote)
    result=$(./a5kstore usb-backup "$DISK" "$1" "$E" "$ES" "$L" "$LS" 2>&1) || { echo "$result"; return 1; }
    case "$result" in
        "usb_mode=03 nonce=$1") echo 03 ;;
        "usb_mode=04 nonce=$1") echo 04 ;;
        *) echo "$result"; return 1 ;;
    esac
}
guard_state() {
    opn= base= nonce= watch=
    line=$(busybox cat /proc/a5k_emunand 2>/dev/null) || return 1
    state=${line%% why=*}
    case " $state " in ' state=UP sub=- '*' usb=idle '*' format=idle '*) ;; *) return 1 ;; esac
    opn=$(kv opn $state) && base=$(kv base $state) && nonce=$(kv nonce $state) || return 1
    watch=$(kv watch $state) || watch=
    hexdigits "$nonce" 16 && number "$opn" && number "$base" && [ "$opn" = "$base" ]
}
guard_same() { guard_state && [ "$nonce" = "$GUARD_NONCE" ]; }
# The watcher opens the card for its own check every 10 s, and the guard samples openers with a delay.
guard_settled() {
    n=0
    until guard_same; do
        [ "$n" -lt 20 ] || return 1
        n=$((n+1)); busybox sleep 1
    done
}

start_of_new_log() {
    if [ ! -e "$1" ]; then
        echo 1
        return 0
    fi
    [ -f "$1" ] || return 1
    bytes=$(busybox wc -c < "$1") && number "$bytes" || return 1
    echo "$((bytes+1))"
}

new_log_lines() { busybox tail -c "+$2" "$1" 2>/dev/null; }

wait_for_ui() {
    n=0
    until busybox grep -q '^  \[ui\] start returned 0$' "$EH"; do
        busybox grep -q 'native shooting view unavailable' "$EH" &&
            fail "native shooting view unavailable; guard stays active"
        busybox grep -Eq '^  \[ui\] (dlopen failed:|start export unavailable|start returned -?[1-9])' "$EH" &&
            fail "UI worker could not start; guard stays active"
        [ "$n" -lt 60 ] || fail "native shooting did not admit the UI; guard stays active"
        n=$((n+1)); busybox sleep 1
        engine_ok
    done

    # The constructor trace brackets the existing panel OSD wait. Allow
    # extra time only while a fresh worker is in that wait.
    n=0
    setup_polls=0
    until new_log_lines ui.log "$ui_log_start" |
          busybox grep -Eq '^[0-9]+:[0-9]+:[0-9]+\.[0-9]+ inproc: uicore UI running \(frameMs='; do
        new_log_lines ui.log "$ui_log_start" |
            busybox grep -Eq 'inproc: .*-> abort|inproc: app init FAILED' &&
            fail "UI worker aborted; guard stays active"
        phase=
        if [ -n "$ctor_log_start" ]; then
            phase=$(new_log_lines ctor_ran "$ctor_log_start" |
                    busybox grep -E '^(worker enter|past wait_osd_on)$') || phase=
        fi
        if [ "$phase" = 'worker enter' ]; then
            [ "$n" -lt 210 ] || fail "UI worker panel wait did not finish; guard stays active"
        else
            [ "$setup_polls" -lt 60 ] || fail "UI worker did not become ready; guard stays active"
            setup_polls=$((setup_polls+1))
        fi
        n=$((n+1)); busybox sleep 1
        engine_ok
    done
    engine_ok
}

# ---------------------------------------------------------------- entry
if [ -n "$(pidof im.elf)" ]; then echo "REPLACE.SH: im.elf is running; nothing done" >&2; exit 10; fi
case "$#:${1-}" in 0:) ;; 1:--check) CHECK=1 ;; *) echo "usage: replace.sh [--check]" >&2; exit 64 ;; esac
is_tmpfs /android && cd "$D" 2>/dev/null || { echo "REPLACE.SH: $D is not in a tmpfs; nothing done" >&2; exit 11; }
if busybox grep -q "^[^ ]* $D " /proc/mounts; then echo "REPLACE.SH: $D is a mount point" >&2; exit 11; fi
if [ -n "$(pidof engine_host)$(pidof a5kstore)" ] || [ -e /proc/a5k_emunand ] || [ -e early-sd.ready ] ||
   [ -e stop ] || [ -e stop-engine-host ] ||
   busybox grep -q '^liro ' /proc/modules; then
    echo "REPLACE.SH: an earlier start is active or incomplete; power-cycle first" >&2; exit 12
fi
: > "$LOG"
log "start (check=$CHECK)"
[ -x a5kstore ] || fail "/android/a5k/a5kstore missing"
card_unmounted
[ "$(busybox grep -c ' /setting ' /proc/mounts)" = 1 ] &&
    busybox grep -q "^$SETTING_DEV /setting vfat " /proc/mounts || fail "/setting is not the plain NAND partition"
[ -f /setting/Backup.bin ] || fail "/setting/Backup.bin missing"
[ -x /usr/bin/bk.elf ] && [ -f /system/av-cam.bin ] || fail "firmware files missing"
for m in $MODULES liro; do [ -f "/usr/kmod/$m.ko" ] || fail "/usr/kmod/$m.ko missing"; done
busybox dmesg | busybox grep -q 'a5k_nandguard: SHADOW active' && fail "a guard was loaded in this boot"

# ---------------------------------------------------------------- card power (RAM only)
STEP=card
for m in $MODULES; do
    busybox grep -q "^$m " /proc/modules && continue
    set --
    if [ "$m" = osal_ulogio ] && [ -f /setting/ulogio.bin ]; then set -- ulogio_initfile=/setting/ulogio.bin
    elif [ "$m" = dmm ] && [ -f /setting/DmmConfig.bin ]; then set -- DmmConfig=/setting/DmmConfig.bin; fi
    busybox insmod "/usr/kmod/$m.ko" "$@" 2>>"$LOG" || fail "insmod $m"
done
busybox rm -f card.state
LD_LIBRARY_PATH=/usr/lib:/lib ./a5kstore card-open card.state 600 </dev/null >card.log 2>&1 &
HOLDER=$!
n=0
until [ "$(busybox cat card.state 2>/dev/null)" = open ]; do
    kill -0 "$HOLDER" 2>/dev/null || { HOLDER=; fail "no usable card: $(busybox grep -m 1 failed card.log || echo 'no answer in 15 s')"; }
    [ "$n" -lt 30 ] || fail "card power timed out"
    n=$((n+1)); busybox sleep 1
done
card_node
card_unmounted
RAWLOG=1
log "card open"

# ---------------------------------------------------------------- payload
STEP=payload
fetch() { busybox rm -f "$2"; ./a5kstore cat "$DISK" "A5K/$1" "$2" "$3" >>"$LOG" 2>&1; }
fetch REPLACE.MD5 replace.md5 4096 || fail "A5K/REPLACE.MD5 unreadable"
sum_of() { busybox sed -n "s/^\([0-9a-f]\{32\}\)  $1\$/\1/p" replace.md5; }
same_sum() {
    want=$(sum_of "$1"); hexdigits "$want" 32 || fail "$1 is not listed once in REPLACE.MD5"
    set -- "$1" $(busybox md5sum "$2")
    [ "$2" = "$want" ] || fail "$1: md5 $2, want $want"
}
same_sum REPLACE.SH replace.sh
same_sum A5KBOOT a5kstore
for pair in ENGHOST:engine_host EMUNAND.KO:emunand.ko BKRELOAD.KO:bkreload.ko A5KUI.SO:ui.so; do
    fetch "${pair%:*}" "${pair#*:}" 4194304 || fail "A5K/${pair%:*} unreadable"
    same_sum "${pair%:*}" "${pair#*:}"
done
CHANNEL=                # our USB command channel, only when the card has it
if [ -n "$(sum_of A5KUSBX.SO)" ]; then
    fetch A5KUSBX.SO a5kusbx.so 1048576 || fail "A5K/A5KUSBX.SO unreadable"
    same_sum A5KUSBX.SO a5kusbx.so
    CHANNEL=$D/a5kusbx.so
fi
busybox chmod 755 engine_host
log "payload verified"

# ---------------------------------------------------------------- layout
STEP=layout
store=$(extent EMUNAND.BIN $STORE_MIN) || fail "EMUNAND.BIN extent: $store"
overlay=$(extent SETTING.IMG $OVERLAY_MIN) || fail "SETTING.IMG extent: $overlay"
set -- $store $overlay
[ "$1" = "$4" ] || fail "file system changed while reading"
FS=$1; E=$2; ES=$3; L=$5; LS=$6
[ $((E + ES)) -le "$L" ] || [ $((L + LS)) -le "$E" ] || fail "store and overlay overlap"
log "fs=$FS store=$E+$ES overlay=$L+$LS"
result=$(./a5kstore vhdr "$DISK" "$E" emu "$ES" 2>&1) || fail "store header: $result"
PRIOR=$(./a5kstore nonce "$DISK" "$E") && hexdigits "$PRIOR" 16 || fail "store nonce unreadable"
result=$(./a5kstore vhdr "$DISK" "$L" lovl $START $COUNT 2>&1); rc=$?
case "$rc" in
    0)  ENROLL=0
        busybox rm -f lovl-header
        ./a5kstore dump-direct "$DISK" "$L" 512 > lovl-header || fail "overlay header unreadable"
        [ "$(busybox dd if=lovl-header bs=1 skip=32 count=8 2>/dev/null)" != A5KFLUSH ] ||
            fail "the overlay carries a flush marker (unfinished shutdown); use the stock launcher first"
        MODE=$(card_mode "$PRIOR") || fail "saved USB mode: $MODE" ;;
    3)  ENROLL=1
        MODE=$(./a5kstore usb-source "$SETTING_DEV" 2>&1) || fail "NAND USB mode: $MODE"
        case "$MODE" in
            usb_mode=03|usb_mode=04) MODE=${MODE#usb_mode=} ;;
            *) fail "USB Connection must be MTP or PC Remote before enrollment ($MODE)" ;;
        esac ;;
    *)  fail "overlay header: $result" ;;
esac
result=$(./a5kstore patch emunand.ko "$E" "$L" $START $COUNT 2>&1) || fail "guard patch: $result"
log "enroll=$ENROLL usb_mode=$MODE nonce=$PRIOR"
no_stock
if [ "$CHECK" = 1 ]; then
    log "CHECK OK: no setting, NAND or card data was changed (only the log file)"
    save_log
    release_card || { log "card close failed"; exit 1; }
    exit 0
fi

# ---------------------------------------------------------------- /setting read-only
STEP=setting
busybox cp /setting/Backup.bin bkphys.bin && busybox cmp -s /setting/Backup.bin bkphys.bin || fail "Backup.bin copy"
busybox sync
busybox mount -o remount,ro /setting || fail "cannot make /setting read-only"
busybox grep -q "^$SETTING_DEV /setting vfat ro," /proc/mounts || fail "/setting is still writable"
if [ "$ENROLL" = 1 ]; then
    STEP=enroll
    busybox sync
    echo 3 > /proc/sys/vm/drop_caches
    result=$(./a5kstore enroll "$DISK" A5K/SETTING.IMG "$SETTING_DEV" 2>&1) || fail "$result"
    log "$result"
    result=$(./a5kstore vhdr "$DISK" "$L" lovl $START $COUNT 2>&1) || fail "$result"
    result=$(./a5kstore vimg "$DISK" $((L + 8)) "$SETTING_DEV" $COUNT 2>&1) || fail "$result"
    result=$(card_mode "$PRIOR") && [ "$result" = "$MODE" ] || fail "enrolled USB mode: $result"
fi
STEP=engine
save_log
release_card || fail "card close failed: $(busybox tail -n 1 card.log)"
no_stock

# ---------------------------------------------------------------- engine up to its SD gate
is_tmpfs /tmp || busybox mount -t tmpfs -o size=16m tmpfs /tmp || fail "/tmp tmpfs"
busybox mkdir -p "$CARD" || fail "$CARD"
busybox insmod /usr/kmod/liro.ko adr=0x83541000 fn=/system/av-cam.bin load=1 debug=1 delay=1 2>>"$LOG" || fail "insmod liro"
[ -e /proc/liro/start ] || fail "liro start node missing"
ui_log_start=$(start_of_new_log ui.log) || fail "UI log offset"
ctor_log_start=$(start_of_new_log ctor_ran) || ctor_log_start=
A5K_REPLACEMENT_UI=$D/ui.so A5K_USB_CHANNEL=$CHANNEL LD_LIBRARY_PATH=/usr/lib:/lib ./engine_host --go </dev/null >"$EH" 2>&1 &
n=0
until busybox grep -q 'native SD ready' "$EH"; do
    busybox grep -q 'native SD open failed' "$EH" && fail "engine could not open the card"
    [ "$n" -lt 100 ] || fail "engine did not reach the SD gate"
    n=$((n+1)); busybox sleep 1
    engine_ok
done
log "engine is waiting at the SD gate"

# ---------------------------------------------------------------- guard
STEP=guard
engine_ok; appfw_not_started; card_node; card_unmounted
[ "$(extent EMUNAND.BIN $STORE_MIN)" = "$FS $E $ES" ] && [ "$(extent SETTING.IMG $OVERLAY_MIN)" = "$FS $L $LS" ] ||
    fail "the card changed after the checks"
result=$(card_mode "$PRIOR") && [ "$result" = "$MODE" ] || fail "the card changed after the checks: $result"
save_log
busybox sync
busybox umount /setting || fail "umount /setting"
busybox grep -q ' /setting ' /proc/mounts && fail "/setting is still mounted"
GUARD=loading
busybox insmod emunand.ko 2>>"$LOG" || fail "guard module refused"
busybox dmesg > guard.dmesg
for marker in 'SDSTORE ready' 'LOVL on' 'NOHOT armed' 'SHADOW active, 18 leaves hooked'; do
    busybox grep -q "a5k_nandguard: $marker" guard.dmesg || fail "guard marker missing: $marker"
done
guard_state || fail "guard state: $line"
GUARD_NONCE=$nonce
[ "$GUARD_NONCE" != "$PRIOR" ] || fail "guard did not start a new session"
GUARD=up
echo "$E $ES $L $LS" > extents      # with watch.pid and resync.done: what the UI checks before it lends the card to USB
log "guard up, nonce=$GUARD_NONCE"

STEP=overlay
busybox mount -t vfat -o rw,sync,dirsync,noatime "$SETTING_DEV" /setting || fail "overlay mount"
busybox dmesg | busybox grep -q 'a5k_bkreload: reloaded from file' && fail "stale reload marker"
busybox insmod bkreload.ko 2>/dev/null      # always returns an error by design
busybox dmesg | busybox grep -q 'a5k_bkreload: reloaded from file: .*baseline used' || fail "Backup reload"
usb=$(/usr/bin/bk.elf r 0107001F 2>/dev/null); rc=$?
case "$rc" in 0|255) ;; *) fail "bk.elf status $rc" ;; esac
[ "$usb" = "id:0107001f size:1 data:
$MODE," ] || fail "live USB mode differs from $MODE"
guard_same || fail "guard state: $line"
engine_ok; appfw_not_started
echo "$GUARD_NONCE" > early-sd.next && busybox mv early-sd.next early-sd.ready || fail "gate file"
log "gate released"

# ---------------------------------------------------------------- appFw, watcher, UI
STEP=watch
n=0
until busybox grep -q "^[^ ]* $CARD fuse.FuFsys " /proc/mounts &&
      busybox grep -q 'release startup media handle: 0' "$EH" &&
      [ -f "$CARD/A5K/EMUNAND.BIN" ] && [ -f "$CARD/A5K/SETTING.IMG" ]; do
    [ "$n" -lt 60 ] || fail "native card mount timed out"
    n=$((n+1)); busybox sleep 1
    engine_ok
done
guard_same || fail "guard state: $line"
busybox rm -f watch.pid
result=$(./a5kstore watch "$DISK" "$E" "$ES" "$L" "$LS" "$CARD" 2>>"$LOG") || fail "watcher start: $result"
log "$result"
WATCH_PID=${result#watch=started pid=}
number "$WATCH_PID" && echo "$WATCH_PID" > watch.pid || fail "watcher pid: $result"     # the UI checks it before Format
: > resync.done                      # nothing to re-sync: this engine read its settings through the guard from the start
n=0
until guard_same && [ -n "$(pidof a5kstore)" ] && number "$watch"; do
    [ "$n" -lt 10 ] && [ -n "$(pidof a5kstore)" ] || fail "watcher not reporting: $line"
    n=$((n+1)); busybox sleep 1
done
result=$(card_mode "$GUARD_NONCE"); rc=$?      # tells the guard about its open itself
[ "$rc" = 0 ] && [ "$result" = "$MODE" ] || fail "guarded USB mode: $result"
guard_settled || fail "guard did not settle: $line"
log "watcher running"
STEP=ui
wait_for_ui
guard_settled || fail "guard state: $line"
log "RUNNING: $line"
save_log
exit 0
