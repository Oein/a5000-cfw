#!/bin/bash
# a5k_regress.sh - emulator regression run (stock firmware, fresh NAND clone).
#
# Checks, in order, on ONE VM:
#   1. boot: guest shell answers, the panel shows a non-black frame (shooting screen)
#   2. jiffies rate: jiffies_64 advance vs host time over 10 s
#   3. key map: MENU opens the menu (frame changes), MENU closes it again
#   4. APO: sets Setup > Power Save Start Time = 10 s through the stock menu, then N x
#      (idle -> suspend -> system_wakeup -> shell answers, uptime continues = HOT)
#   5. USB: `pmca-console info -d socket` over the virtual cable reports ILCE-5000
#   6. SD card: card out / card in at run time (needs -s <image>), shell alive after
#   and that the guest shell is alive at the end.
#
# Usage: tools/a5k_regress.sh [-n CYCLES] [-m mttcg|det] [-q QEMU] [-s SD.img] [-k]
#   -m det   = deterministic SMP mode, A5K_DET=1 (default; docs/RE/emulator/RE_EMULATOR_FIDELITY.md
#              section 4); -m mttcg = the multi-threaded TCG mode
#   -k       = keep the work dir (NAND clone, logs, screendumps)
# Env: MONP / SHP / USBP ports (default 55780 / 55781 / 55782), A5K_FW (firmware dir),
#      NAND (clean NAND, default state/a5000_clean.nand), PMCA (Sony-PMCA-RE checkout),
#      PMCA_PY (a python3 with pycryptodome for pmca-console; default python3).
# With -s the card is in the slot drive but the slot switch is open at power-on
# (-M sd-card=off): a card without an image database would otherwise open the
# stock "create database?" dialog at boot and block the menu checks.
# Exit status: number of failed checks. Never touches a real camera.
set -u
E="$(cd "$(dirname "$0")/.." && pwd)"; R="$(cd "$E/../.." && pwd)"
N=5; MODE=det; QEMU="${A5K_QEMU:-$E/qemu/build-linux-fid/qemu-system-arm}"; SD=""; KEEP=0
while getopts "n:m:q:s:k" o; do case $o in
  n) N=$OPTARG;; m) MODE=$OPTARG;; q) QEMU=$OPTARG;; s) SD=$OPTARG;; k) KEEP=1;; *) exit 64;; esac; done
MONP=${MONP:-55780}; SHP=${SHP:-55781}; USBP=${USBP:-55782}
CLEAN=${NAND:-$E/state/a5000_clean.nand}; PMCA=${PMCA:-$R/packages/tools/Sony-PMCA-RE}
W=$(mktemp -d "${TMPDIR:-/tmp}/a5k_regress.XXXXXX"); T0=$(date +%s); FAIL=0
case $MODE in
  mttcg) XA=(); export A5K_DET=0;;
  det) XA=(); export A5K_DET=1;;       # flag bundle lives in run.sh (DET_ARGS)
  *) echo "mode mttcg|det"; exit 64;;
esac
mon(){ timeout 20 python3 -I "$E/tools/mon.py" $MONP "$1" 2>&1; }
gsh(){ timeout ${T:-30} python3 -I "$E/tools/a5kshell.py" --port $SHP run "$1" 2>&1; }
key(){ python3 -I "$E/tools/a5kkey.py" --mon $MONP key "$1" "${2:-300}"; sleep "${3:-4}"; }
el(){ echo $(( $(date +%s) - T0 )); }
ok(){ echo "[$(el)s] PASS $*"; }
bad(){ echo "[$(el)s] FAIL $*"; FAIL=$((FAIL+1)); }
shell_up(){ local to=$1 t=$(date +%s); while [ $(( $(date +%s) - t )) -lt $to ]; do
  T=8 gsh 'echo SHOK' | grep -q '^SHOK' && return 0; sleep 2; done; return 1; }
frame(){ mon "screendump $W/$1.ppm" >/dev/null; sleep 0.5
  python3 -I - "$W/$1.ppm" <<'PY'
import hashlib, sys
d = open(sys.argv[1], 'rb').read()
p = d.split(b'\n', 3)[3] if d.startswith(b'P6') else d
nz = sum(1 for b in p[::97] if b > 16) / max(1, len(p[::97]))
print("%s %.3f" % (hashlib.md5(p).hexdigest()[:12], nz))
PY
}
# shell-dead auto-diagnosis (RE_EMULATOR_FIDELITY.md section 7): what is down -- the VM,
# the host socket, the guest UART (PL011 UART2 0xF2002000: FR/CR/IMSC/RIS, side-effect free
# reads; DR is never read), or the guest itself (kernel log tail via the monitor)
shell_diag(){
  echo "  --- shell diagnosis ($1)"
  echo "  vm: $(mon 'info status' | tr -d '\r' | grep -o 'VM status: .*')"
  echo "  chardev: $(mon 'info chardev' | tr -d '\r' | grep -i "$SHP" | head -1)"
  echo "  host socket: $(ss -tnH state all "( sport = :$SHP )" 2>/dev/null | awk '{printf "%s ", $1}')"
  local fr cr im ri
  fr=$(mon 'xp /1wx 0xF2002018' | awk '/:/{print $2}'); cr=$(mon 'xp /1wx 0xF2002030' | awk '/:/{print $2}')
  im=$(mon 'xp /1wx 0xF2002038' | awk '/:/{print $2}'); ri=$(mon 'xp /1wx 0xF200203C' | awk '/:/{print $2}')
  echo "  uart2: FR=$fr (TXFF bit5, RXFE bit4, BUSY bit3) CR=$cr IMSC=$im RIS=$ri"
  # bash arithmetic, not awk and() (gawk only; mawk has no bit functions)
  local F=$((fr)) C=$((cr)) M=$((im))
  if (( !(C & 1) )); then echo "  => UART disabled (CR.UARTEN=0): the guest closed or never opened ttyAM1"
  elif (( !(C & 0x200) )); then echo "  => receiver disabled (CR.RXE=0)"
  elif (( !(M & 0x10) )); then echo "  => RX interrupt masked (IMSC.RXIM=0): no getty/shell reading ttyAM1"
  elif (( !(F & 0x10) )); then echo "  => RX FIFO holds unread data: the reader is not scheduled (guest hang?)"
  elif (( F & 0x20 )); then echo "  => TX FIFO full: output stalled (printk under port lock?)"
  else echo "  => UART looks open and idle"; fi
  python3 -I "$E/tools/klog.py" $MONP 2>/dev/null | tail -6 | sed 's/^/  klog: /'
}
jif(){ local w; w=$(mon 'xp /1wx 0x80360240' | awk '/:/{print $2}'); echo $((w)); }
cleanup(){ mon quit >/dev/null 2>&1; sleep 1; [ $KEEP = 1 ] && echo "work dir: $W" || rm -rf "$W"; }
trap cleanup EXIT

if timeout 2 bash -c "echo > /dev/tcp/127.0.0.1/$MONP" 2>/dev/null; then
  echo "monitor port $MONP already answers: another VM is running"; trap - EXIT; exit 64; fi
cp "$CLEAN" "$W/run.nand"
[ -n "$SD" ] && cp "$SD" "$W/sd.img"
( cd "$R"; export A5K_QEMU="$QEMU" A5K_FW="${A5K_FW:-$R/packages/data/firmware}" A5K_NAND="$W/run.nand" A5K_SHELL=$SHP
  if [ -n "$SD" ]; then export A5K_SD="$W/sd.img"; else unset A5K_SD; fi
  SDM=(); [ -n "$SD" ] && SDM=(-M sd-card=off)
  nohup "$E/run.sh" -M usb-socket=127.0.0.1:$USBP "${SDM[@]}" -monitor tcp:127.0.0.1:$MONP,server,nowait -display none \
    "${XA[@]}" > "$W/qemu.log" 2>&1 & )
echo "a5k_regress: mode $MODE, $N APO cycles, qemu $QEMU, work $W"

# 1. boot
if shell_up 300; then ok "boot: shell answers at $(el)s"; else bad "boot: no shell in 300 s"; shell_diag boot; exit $FAIL; fi
# the shooting screen comes up 50-60 s after the shell (det); before it, 0.3-1.6 % lit boot screens.
# Poll instead of sampling once at a fixed time (a single sample at +45 s hit the boot screen).
sleep 40; t=$(date +%s)
while :; do read -r h0 nz0 <<<"$(frame shoot)"
  awk -v n=$nz0 'BEGIN{exit !(n > 0.02)}' && break; [ $(( $(date +%s) - t )) -ge 60 ] && break; sleep 2; done
awk -v n=$nz0 'BEGIN{exit !(n > 0.02)}' && ok "boot: panel not black ($nz0 lit)" || bad "boot: panel black ($nz0 lit)"
sleep 5; read -r h0 nz0 <<<"$(frame shoot)"   # settled shooting-screen frame for the MENU check

# 2. jiffies rate
j0=$(jif); t0=$(date +%s.%N); sleep 10; j1=$(jif); t1=$(date +%s.%N)
r=$(awk -v a=$j0 -v b=$j1 -v c=$t0 -v d=$t1 'BEGIN{printf "%.3f", (b-a)/100/(d-c)}')
lim=0.99; [ $MODE = det ] && lim=0.80
awk -v r=$r -v l=$lim 'BEGIN{exit !(r >= l && r <= 1.02)}' && ok "jiffies/real $r" || bad "jiffies/real $r (want $lim..1.02)"

# 3. key map: MENU opens, MENU closes
key menu 300 8; read -r h1 _ <<<"$(frame menu)"
key menu 300 8; read -r h2 _ <<<"$(frame back)"
[ "$h1" != "$h0" ] && [ "$h2" != "$h1" ] && ok "keys: MENU open/close changes the frame" || bad "keys: MENU frames $h0 $h1 $h2"

# 4. APO cycles (stock menu: Setup > page 2 > Power Save Start Time > 10 s; from a clean NAND
#    MENU opens on the Setup tile, page 4)
if [ "$N" -gt 0 ]; then
  key menu 300 10; key ok 300 10; key left 300 6; key left 300 6; key ok 300 6
  key down 300 5; key down 300 5; key down 300 5; key ok 300 6; key menu 300 6; key menu 300 6
  pu=0; c=0; f0=$FAIL
  for c in $(seq 1 "$N"); do
    t=$(date +%s); st=""
    while [ $(( $(date +%s) - t )) -lt 600 ]; do st=$(mon 'info status'); case "$st" in *suspended*) break;; esac; sleep 2; done
    case "$st" in *suspended*) ;; *) bad "apo: cycle $c did not suspend in 600 s"; break;; esac
    sleep 2; mon system_wakeup >/dev/null
    if ! shell_up 180; then bad "apo: cycle $c no shell after wake"; shell_diag "apo $c"; break; fi
    u=$(T=10 gsh 'cat /proc/uptime' | cut -d. -f1)
    if [ "${u:-0}" -lt "$pu" ]; then bad "apo: cycle $c uptime went back (cold boot)"; break; fi
    pu=${u:-0}; echo "[$(el)s] apo cycle $c: suspended after $(( $(date +%s) - t ))s, HOT resume, uptime $u"
  done
  [ $FAIL = $f0 ] && ok "apo: $N/$N suspend/wake cycles"
fi

# 5. USB MTP query (after the APO cycles: a USB session changes the UI state) over the virtual cable
if [ -d "$PMCA" ]; then
  cp -r "$PMCA" "$W/pmca"; cp "$E/tools/pmca-socket/socket.py" "$W/pmca/pmca/usb/driver/generic/socket.py"
  ( cd "$W/pmca" && patch -s -p1 < "$E/tools/pmca-socket/sony-pmca-re-socket.patch" ) >/dev/null 2>&1
  out=$(cd "$W/pmca" && A5K_USB=127.0.0.1:$USBP timeout 180 ${PMCA_PY:-python3} pmca-console.py info -d socket 2>&1)
  echo "$out" | grep -q "ILCE-5000" && ok "usb: MTP info reports ILCE-5000" || { bad "usb: no ILCE-5000"; echo "$out" | tail -5; }
else echo "[$(el)s] SKIP usb: no Sony-PMCA-RE checkout ($PMCA)"; fi

# 6. SD card in / out (last: an inserted card opens the stock "create image
#    database?" dialog, as on the camera)
if [ -n "$SD" ]; then
  python3 -I "$E/tools/a5kkey.py" --mon $MONP card in "$W/sd.img" >/dev/null; sleep 10; read -r hi _ <<<"$(frame cardin)"
  python3 -I "$E/tools/a5kkey.py" --mon $MONP card out >/dev/null; sleep 10; read -r hc _ <<<"$(frame cardout)"
  [ "$hc" != "$hi" ] || echo "[$(el)s] note: card out/in frames identical"
  mon 'qom-get /machine sd-card' | grep -q false && T=10 gsh 'echo SHOK' | grep -q SHOK \
    && ok "sd: card in/out, shell alive (frames $hi $hc)" || bad "sd: card in/out"
else echo "[$(el)s] SKIP sd: no -s image"; fi

T=15 gsh 'echo SHOK' | grep -q SHOK && ok "end: shell alive" || { bad "end: shell dead"; shell_diag end; }
grep -q "Unhandled fault\|Internal error" "$W/qemu.log" && bad "kernel fault in the board log"
echo "a5k_regress: $FAIL failed check(s), runtime $(el) s"
exit $FAIL
