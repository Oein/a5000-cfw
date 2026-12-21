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
#   7. capture -> file -> playback (-c, needs -s; defaults to the kit lens and boots in M mode):
#      card in (a card without an image database: the stock "create?" dialog is confirmed),
#      full press, a new JPG on the card (size a multiple of 32 KiB, FFD8 at the start),
#      PLAY shows a picture (the display buffer VPH ch51 reads is lit), half press = shooting
#   and that the guest shell is alive at the end.
#
# Usage: tools/a5k_regress.sh [-n CYCLES] [-m mttcg|det] [-q QEMU] [-s SD.img] [-b SECONDS] [-c] [-k]
#   -m det   = deterministic SMP mode, A5K_DET=1 (default; docs/RE/emulator/RE_EMULATOR_FIDELITY.md
#              section 4); -m mttcg = the multi-threaded TCG mode
#   -b       = seconds to wait for panel readiness after the first shell response.
#              Overrides A5K_PANEL_TIMEOUT (default 180). Use a positive
#              decimal integer up to 999999999.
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
N=5; MODE=det; QEMU="${A5K_QEMU:-$E/qemu/build-linux-fid/qemu-system-arm}"; SD=""; KEEP=0; CAP=0
PANEL_TIMEOUT=${A5K_PANEL_TIMEOUT-180}
while getopts "n:m:q:s:b:ck" o; do case $o in
  n) N=$OPTARG;; m) MODE=$OPTARG;; q) QEMU=$OPTARG;; s) SD=$OPTARG;; b) PANEL_TIMEOUT=$OPTARG;;
  c) CAP=1;; k) KEEP=1;; *) exit 64;; esac; done
if [[ ! "$PANEL_TIMEOUT" =~ ^[0-9]{1,9}$ ]] || (( 10#$PANEL_TIMEOUT == 0 )); then
  echo "panel timeout (-b or A5K_PANEL_TIMEOUT) must be a positive decimal integer up to 999999999" >&2
  exit 64
fi
PANEL_TIMEOUT=$((10#$PANEL_TIMEOUT))
[ $CAP = 1 ] && [ -z "$SD" ] && { echo "-c needs -s SD.img"; exit 64; }
if [ $CAP = 1 ]; then
  export A5K_LENS="${A5K_LENS:-ekit}"
fi
QEMU=$(realpath "$QEMU"); [ -n "$SD" ] && SD=$(realpath "$SD")   # the VM starts from the repo root
MONP=${MONP:-55780}; SHP=${SHP:-55781}; USBP=${USBP:-55782}
CLEAN=${NAND:-$E/state/a5000_clean.nand}; PMCA=${PMCA:-$R/packages/tools/Sony-PMCA-RE}
W=$(mktemp -d "${TMPDIR:-/tmp}/a5k_regress.XXXXXX"); T0=$(date +%s); FAIL=0
case $MODE in
  mttcg) XA=(); export A5K_DET=0;;
  det) XA=(); export A5K_DET=1;;       # flag bundle lives in run.sh (DET_ARGS)
  *) echo "mode mttcg|det"; exit 64;;
esac
# A5K_XA: extra QEMU arguments (debug, e.g. a trace plugin), split on blanks
[ -n "${A5K_XA:-}" ] && read -r -a _xa <<<"$A5K_XA" && XA+=("${_xa[@]}")
mon(){ timeout "${MON_TIMEOUT:-20}" python3 -I "$E/tools/mon.py" "$MONP" "$@" 2>&1; }
phys(){ mon "xp /$1 $2" | awk -F': ' '/^[[:xdigit:]]+: /{printf "%s ", $2}'; }
sequencer(){
  # RE_PLAYBACK_SWITCH.md §8. Keep both target and actual arrays for a stalled transition.
  printf 'selector %s seq %s targets %s actuals %s' \
    "$(phys 8xw 0x83DC70E0)" "$(phys 8xw 0x83DC7100)" \
    "$(phys 16xh 0x83DC7120)" "$(phys 16xh 0x83DC7160)"
}
gsh(){ timeout ${T:-30} python3 -I "$E/tools/a5kshell.py" --port $SHP run "$1" 2>&1; }
key(){ python3 -I "$E/tools/a5kkey.py" --mon $MONP key "$1" "${2:-300}" && sleep "${3:-4}"; }
el(){ echo $(( $(date +%s) - T0 )); }
ok(){ echo "[$(el)s] PASS $*"; }
bad(){ echo "[$(el)s] FAIL $*"; FAIL=$((FAIL+1)); }
shell_up(){ local to=$1 t=$(date +%s); while [ $(( $(date +%s) - t )) -lt $to ]; do
  T=8 gsh 'echo SHOK' | grep -q '^SHOK' && return 0; sleep 2; done; return 1; }
apo_timeout_bytes(){
  T=8 gsh '/usr/bin/bk.elf r 01070030' |
    awk '/^[[:xdigit:]][[:xdigit:]],/ && NF == 1 {
      if (split($1, bytes, ",") != 5 || bytes[5] != "") next
      for (i = 1; i <= 4; i++) {
        if (bytes[i] !~ /^[[:xdigit:]][[:xdigit:]]$/) next
      }
      gsub(/[[:space:],]/, ""); print tolower($0); exit
    }'
}
wake_request(){
  local context=$1 response rc
  response=$(mon 'system_wakeup' 'info status')
  rc=$?
  printf '[%ss] wake %s: HMP exit %s\n%s\n' "$(el)" "$context" "$rc" "$response"
}
# Classify only a complete cold-loader sequence within one observed phase.
apo_boot_event(){
  awk -v first="$1" -v last="$2" '
    NR > last { exit }
    NR <= first { next }
    /cxd4115-wdt: watchdog expired, SoC reset/ { watchdog = 1 }
    /sony-a5000: stage 1 \(loader\)/ { loader = 1; watchdog_loader = watchdog; watchdog = 0 }
    /sony-a5000: stage 2 .*kernel [0-9]+ B.*from NAND/ && loader {
      print (watchdog_loader ? "watchdog reset and cold loader boot" : "cold loader boot")
      exit
    }
  ' "$W/qemu.log"
}
awake(){
  case "$(mon 'info status')" in
    *suspended*)
      wake_request "$1"
      shell_up 180 || { bad "$1: no shell after wake"; return 1; }
      sleep 5
      ;;
  esac
}
frame(){
  local path="$W/$1.ppm" tries=${2:-3} attempt result
  for ((attempt=1; attempt<=tries; attempt++)); do
    rm -f -- "$path"
    mon "screendump $path" >/dev/null || continue
    if result=$(python3 -I - "$path" <<'PYFRAME'
import hashlib, pathlib, sys

try:
    header, dimensions, maxval, pixels = pathlib.Path(sys.argv[1]).read_bytes().split(b"\n", 3)
    width, height = map(int, dimensions.split())
except (OSError, ValueError):
    raise SystemExit(1)
if header != b"P6" or maxval != b"255" or width <= 0 or height <= 0:
    raise SystemExit(1)
if len(pixels) != width * height * 3:
    raise SystemExit(1)
samples = pixels[::97]
lit = sum(value > 16 for value in samples) / len(samples)
print(f"{hashlib.md5(pixels).hexdigest()[:12]} {lit:.3f}")
PYFRAME
    ); then
      printf '%s\n' "$result"
      return 0
    fi
    (( attempt < tries )) && sleep 1
  done
  printf '[%ss] note: %s screen dump unavailable after %d attempt(s)\n' "$(el)" "$1" "$tries" >&2
  return 1
}
finish(){
  grep -q "Unhandled fault\|Internal error" "$W/qemu.log" && bad "kernel fault in the board log"
  echo "a5k_regress: $FAIL failed check(s), runtime $(el) s"
  exit "$FAIL"
}
# Require two settled shooting frames with a remaining-shots counter and exposure row.
# A lit PLAY frame can put white pixels in the counter area too.
card_ready(){
  local t=$(date +%s) path="$W/card_ready.ppm" panel now last_good=0
  while :; do
    rm -f -- "$path"
    if panel=$(mon 'info status' 'xp /1wx 0x83dc70fc' 'xp /1wx 0xf3440144' \
                   'xp /1wx 0xf344122c' "screendump \"$path\"") &&
       python3 -I - "$path" "$panel" 2>/dev/null <<'PYCARD'
import pathlib, re, sys
monitor = sys.argv[2].replace("\r", "")
words = {int(addr, 16): int(value, 16) for addr, value in
         re.findall(r"^([0-9a-f]+):\s+(0x[0-9a-f]+)\b", monitor, re.M | re.I)}
mode = words.get(0xF3440144, 0)
assert "VM status: running" in monitor and words.get(0x83DC70FC) == 2
assert mode >> 24 == 1 and mode & 1 and words.get(0xF344122C) == 515
head, size, _, px = pathlib.Path(sys.argv[1]).read_bytes().split(b"\n", 3)
w, h = map(int, size.split())
assert head == b"P6" and (w, h) == (640, 480) and len(px) == w * h * 3

def white(x0, x1, y0, y1):
    return sum(min(px[(y * w + x) * 3:(y * w + x) * 3 + 3]) > 200
               for y in range(y0, y1) for x in range(x0, x1))

raise SystemExit(white(60, 240, 0, 36) <= 500 or white(40, 600, 425, 479) <= 500)
PYCARD
    then
      now=$(date +%s)
      if (( last_good && now - last_good >= 5 )); then echo $((now - t)); return 0; fi
      (( last_good )) || last_good=$now
    else
      last_good=0
    fi
    now=$(date +%s)
    [ $((now - t)) -ge "$1" ] && { echo $((now - t)); return 1; }
    sleep 1
  done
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
check_end_shell(){
  T=15 gsh 'echo SHOK' | grep -q SHOK && ok "end: shell alive" || { bad "end: shell dead"; shell_diag end; }
}
# JPGs in DCIM/*MSDCF of the SD image (host side; QEMU writes the image file through):
# Prints counts, JPEG details, and (with a baseline) the new pair counts.
jpgs(){ python3 -I - "$@" <<'PY'
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
f = open(sys.argv[1], 'rb'); mbr = f.read(512)
base = struct.unpack_from('<I', mbr, 454)[0] * 512 if mbr[510:512] == b'\x55\xaa' and mbr[450] in (0xb, 0xc) else 0
f.seek(base); bs = f.read(512)
bps, spc = struct.unpack_from('<HB', bs, 11); rsv = struct.unpack_from('<H', bs, 14)[0]
nf = bs[16]; fsz = struct.unpack_from('<I', bs, 36)[0]; root = struct.unpack_from('<I', bs, 44)[0]
cs = bps * spc; data = base + (rsv + nf * fsz) * bps
def nxt(c):
    f.seek(base + rsv * bps + c * 4); return struct.unpack('<I', f.read(4))[0] & 0xfffffff
def rd(c, lim=1 << 22):
    b = b''
    while 2 <= c < 0xffffff8 and len(b) < lim:
        f.seek(data + (c - 2) * cs); b += f.read(cs); c = nxt(c)
    return b
def ls(c):
    d = rd(c); r = []
    for i in range(0, len(d), 32):
        e = d[i:i + 32]
        if e[0] == 0: break
        if e[0] == 0xe5 or e[11] == 0xf: continue
        r.append((e[0:8].decode('latin1').strip(), e[8:11].decode('latin1').strip(),
                  struct.unpack_from('<H', e, 20)[0] << 16 | struct.unpack_from('<H', e, 26)[0],
                  struct.unpack_from('<I', e, 28)[0], e[11]))
    return r
js = []; avf = 0; arw = 0
media = {}
for n, x, c, sz, at in ls(root):
    avf |= n == 'AVF_INFO' and at & 0x10
    if n == 'DCIM' and at & 0x10:
        for n2, x2, c2, _, at2 in ls(c):
            if at2 & 0x10 and re.fullmatch(r'[1-9][0-9]{2}[A-Z0-9_]{5}', n2):
                e2 = ls(c2)
                js += [(n3, c3, sz3, f'{n2}/{n3}.JPG')
                       for n3, x3, c3, sz3, _ in e2 if x3 == 'JPG']
                arw += sum(1 for e in e2 if e[1] == 'ARW')
                for name, ext, _, size, attrs in e2:
                    if ext in {'JPG', 'ARW'} and not attrs & 0x18:
                        media[f'{n2}/{name}.{ext}'] = size
new = None
if len(sys.argv) > 2:
    baseline = Path(sys.argv[2])
    if len(sys.argv) > 3 and sys.argv[3] == 'save':
        baseline.write_text(json.dumps(media))
    else:
        original = json.loads(baseline.read_text())
        new = {name: size for name, size in media.items() if name not in original}
selected = js if new is None else [entry for entry in js if entry[3] in new]
if selected:
    n, c, sz, _ = max(selected)
    fields = [len(js), n, sz, int(rd(c, 1)[:2] == b'\xff\xd8')]
else:
    fields = [len(js), '-', 0, 0]
fields += [int(bool(avf)), arw]
if new is not None:
    pairs = sum(
        name.endswith('.JPG') and size > 0 and new.get(name[:-3] + 'ARW', 0) > 0
        for name, size in new.items()
    )
    signature = hashlib.sha256(json.dumps(new, sort_keys=True).encode()).hexdigest()
    fields += [pairs, len(new) - 2 * pairs, signature]
print(*fields)
PY
}
jiffies_sample(){
  local before after word
  before=$(date +%s.%N)
  word=$(mon 'xp /1wx 0x80360240' | awk '/^[[:xdigit:]]+: 0x[[:xdigit:]]+$/ {print $2; exit}')
  after=$(date +%s.%N)
  [[ "$word" =~ ^0x[[:xdigit:]]+$ ]] || return 1
  printf '%s %s %u\n' "$before" "$after" "$((word))"
}
cleanup(){ mon quit >/dev/null 2>&1; sleep 1; [ $KEEP = 1 ] && echo "work dir: $W" || rm -rf "$W"; }
trap cleanup EXIT

if timeout 2 bash -c "echo > /dev/tcp/127.0.0.1/$MONP" 2>/dev/null; then
  echo "monitor port $MONP already answers: another VM is running"; trap - EXIT; exit 64; fi
cp "$CLEAN" "$W/run.nand"
[ -n "$SD" ] && cp "$SD" "$W/sd.img"
( cd "$R"; export A5K_QEMU="$QEMU" A5K_FW="${A5K_FW:-$R/packages/data/firmware}" A5K_NAND="$W/run.nand" A5K_SHELL=$SHP
  if [ -n "$SD" ]; then export A5K_SD="$W/sd.img"; else unset A5K_SD; fi
  SDM=(); [ -n "$SD" ] && SDM=(-M sd-card=off)
  # -c: M mode.  AE metering is not modelled, so the auto modes settle on 30" (plus long
  # exposure NR): one still then takes minutes; M keeps the NAND's manual shutter
  [ $CAP = 1 ] && SDM+=(-M shoot-mode=m)
  nohup "$E/run.sh" -M usb-socket=127.0.0.1:$USBP "${SDM[@]}" -monitor tcp:127.0.0.1:$MONP,server,nowait -display none \
    "${XA[@]}" > "$W/qemu.log" 2>&1 & )
echo "a5k_regress: mode $MODE, $N APO cycles, qemu $QEMU, work $W"

# 1. boot
if shell_up 300; then ok "boot: shell answers at $(el)s"; else bad "boot: no shell in 300 s"; shell_diag boot; finish; fi
# Stock boot screens are 0.3–1.6% lit. Require two readable, lit samples
# five seconds apart before driving keys, with time for a loaded host.
panel_deadline=$((SECONDS + PANEL_TIMEOUT)); panel_ready=0; lit_samples=0
last_panel=unavailable
panel_grace=$((PANEL_TIMEOUT / 2))
(( panel_grace > 40 )) && panel_grace=40
sleep "$panel_grace"
while (( SECONDS < panel_deadline )); do
  remaining=$((panel_deadline - SECONDS))
  (( remaining > 0 )) || break
  (( remaining > 8 )) && remaining=8
  read -r h0 nz0 <<<"$(MON_TIMEOUT=$remaining frame boot-probe 1)"
  if [ -n "$h0" ]; then
    mv -- "$W/boot-probe.ppm" "$W/shoot.ppm"
    last_panel="$nz0 lit"
  fi
  if [ -n "$h0" ] && awk -v n="$nz0" 'BEGIN{exit !(n > 0.02)}'; then
    lit_samples=$((lit_samples + 1))
    if [ "$lit_samples" = 2 ]; then
      panel_ready=1
      break
    fi
  else
    lit_samples=0
  fi
  remaining=$((panel_deadline - SECONDS))
  (( remaining > 5 )) && remaining=5
  (( remaining > 0 )) && sleep "$remaining"
done
if [ "$panel_ready" = 0 ]; then
  bad "boot: panel not ready in $PANEL_TIMEOUT s after shell (last readable frame: $last_panel)"
  finish
fi
ok "boot: panel not black ($nz0 lit)"

# 2. jiffies rate: bracket each HMP read so command latency cannot
# silently bias the measured guest/host ratio in either direction.
read -r t0_begin t0_end j0 <<<"$(jiffies_sample)"
sleep 10
read -r t1_begin t1_end j1 <<<"$(jiffies_sample)"
lim=0.99; [ "$MODE" = det ] && lim=0.80
if [[ ! "$j0" =~ ^[0-9]+$ || ! "$j1" =~ ^[0-9]+$ ]] ||
   (( j1 <= j0 )); then
  bad "jiffies: HMP counter samples unavailable or did not advance"
  finish
else
  read -r lower upper <<<"$(awk -v a="$t0_begin" -v b="$t0_end" \
    -v c="$t1_begin" -v d="$t1_end" -v ticks="$((j1 - j0))" \
    'BEGIN { if (c > b && d > a) printf "%.6f %.6f", ticks / 100 / (d - a), ticks / 100 / (c - b) }')"
  if [ -n "$lower" ] && awk -v lo="$lower" -v hi="$upper" -v min="$lim" \
      'BEGIN { exit !(lo >= min && hi <= 1.02) }'; then
    ok "jiffies/real $lower..$upper"
  else
    bad "jiffies/real ${lower:-unavailable}..${upper:-unavailable} (want $lim..1.02)"
  fi
fi

# 3. key map: MENU opens, MENU closes
for state in menu back; do
  if ! key menu 300 8; then
    bad "keys: MENU could not be sent ($state)"
    finish
  fi
  read -r current _ <<<"$(frame "$state")"
  if [ -z "$current" ] || [ "$current" = "$h0" ]; then
    bad "keys: MENU did not change the frame ($state, $h0 -> ${current:-unavailable})"
    finish
  fi
  h0=$current
done
ok "keys: MENU open/close changes the frame"

# 4. APO cycles (stock menu: Setup > page 2 > Power Save Start Time > 10 s; from a clean NAND
#    MENU opens on the Setup tile, page 4)
if [ "$N" -gt 0 ]; then
  before_apo_log=$(wc -l < "$W/qemu.log")
  pu=$(T=10 gsh 'cat /proc/uptime' | cut -d. -f1)
  key menu 300 10; key ok 300 10; key left 300 6; key left 300 6; key ok 300 6
  key down 300 5; key down 300 5; key down 300 5; key ok 300 3
  short_apo=$(apo_timeout_bytes)
  if [ "$short_apo" != 0a000000 ]; then
    bad "apo: expected ten-second power-save time, Backup 01070030=${short_apo:-unreadable}"
    frame apo_setup_failed >/dev/null
  fi
  key menu 300 3; key menu 300 3
fi
if [ "$N" -gt 0 ] && [ "$short_apo" = 0a000000 ]; then
  c=0; f0=$FAIL
  for c in $(seq 1 "$N"); do
    if [[ ! "$pu" =~ ^[0-9]+$ ]]; then bad "apo: cycle $c missing pre-suspend uptime"; break; fi
    t=$(date +%s); st=""; sampled=0
    while [ $(( $(date +%s) - t )) -lt 600 ]; do
      st=$(mon 'info status')
      case "$st" in *suspended*) break;; esac
      # RE_EMULATOR_FIDELITY.md §19.3: capture the live lens state before a late suspend.
      if [ "$sampled" = 0 ] && [ $(( $(date +%s) - t )) -ge 60 ]; then
        echo "[$(el)s] apo cycle $c still awake: lens BL $(phys 16xb 0x83D707C8); $(sequencer)"
        sampled=1
      fi
      sleep 2
    done
    before_wake_log=$(wc -l < "$W/qemu.log")
    pre_boot=$(apo_boot_event "$before_apo_log" "$before_wake_log")
    case "$st" in
      *suspended*)
        if [ -n "$pre_boot" ]; then bad "apo: cycle $c $pre_boot before observed suspend"; fi
        ;;
      *)
        bad "apo: cycle $c did not suspend in 600 s${pre_boot:+ ($pre_boot during wait)}"
        break
        ;;
    esac
    sleep 2; wake_request "APO cycle $c"
    if ! shell_up 180; then
      post_boot=$(apo_boot_event "$before_wake_log" "$(wc -l < "$W/qemu.log")")
      bad "apo: cycle $c no shell after wake${post_boot:+ ($post_boot after wake request)}"
      shell_diag "apo $c"
      break
    fi
    u=$(T=10 gsh 'cat /proc/uptime' | cut -d. -f1)
    before_apo_log=$(wc -l < "$W/qemu.log")
    post_boot=$(apo_boot_event "$before_wake_log" "$before_apo_log")
    if [ -n "$post_boot" ]; then bad "apo: cycle $c $post_boot after wake request"; break; fi
    # The old uptime belongs to a different boot when a reset preceded suspend.
    if [ -n "$pre_boot" ]; then break; fi
    if [[ ! "$u" =~ ^[0-9]+$ ]]; then bad "apo: cycle $c missing uptime after wake"; break; fi
    if [ "$u" -lt "$pu" ]; then bad "apo: cycle $c uptime went back after wake"; break; fi
    pu=$u; echo "[$(el)s] apo cycle $c: suspended after $(( $(date +%s) - t ))s, HOT resume, uptime $u"
  done
  [ $FAIL = $f0 ] && ok "apo: $N/$N suspend/wake cycles"
  # power-save time back to the NAND's 5 min: with 10 s the camera powers off in every
  # idle wait of the later checks and keys sent while it powers down are lost.  MENU
  # reopens on the Setup tile, OK reopens page 2 on the item, the list cursor is on 10 s
  awake "restoring power-save time"
  key menu 300 3; key ok 300 3; key ok 300 3
  key up 300 2; key up 300 2; key up 300 2
  key ok 300 2
  restored_apo=$(apo_timeout_bytes)
  if [ "$restored_apo" = 2c010000 ]; then
    ok "apo: restored five-minute power-save time"
  else
    bad "apo: expected five-minute power-save time, Backup 01070030=${restored_apo:-unreadable}"
  fi
  key menu 300 3; key menu 300 3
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
sd_checkpoint(){
  local stage=$1 expected=$2 slot block attempt readable=0
  # A busy monitor can time out without reporting either device state.
  for attempt in 1 2 3; do
    slot=$(mon 'qom-get /machine sd-card')
    if [[ "$slot" == true || "$slot" == false ]]; then
      block=$(mon 'info block sd0')
      if [[ "$block" == *sd0:* || "$block" == *'sd0 ('* ]]; then
        readable=1
        break
      fi
    fi
    [ "$attempt" = 3 ] || sleep 2
  done
  printf '[%ss] SD %s: slot=%s; %s\n' "$(el)" "$stage" "${slot:-unreadable}" "${block%%$'\n'*}"
  [ "$readable" = 1 ] && [ "$slot" = "$expected" ] || return 1
  if [ "$expected" = true ]; then
    grep -Fq -- "$W/sd.img" <<<"$block"
  else
    grep -Fq 'not inserted' <<<"$block"
  fi
}
if [ -n "$SD" ]; then
  python3 -I "$E/tools/a5kkey.py" --mon "$MONP" card in "$W/sd.img"
  sleep 10
  read -r hi _ <<<"$(frame cardin)"
  sd_checkpoint inserted true; inserted=$?
  python3 -I "$E/tools/a5kkey.py" --mon "$MONP" card out
  sleep 10
  read -r hc _ <<<"$(frame cardout)"
  sd_checkpoint removed false; removed=$?
  [ "$hc" != "$hi" ] || echo "[$(el)s] note: card out/in frames identical"
  if [ "$inserted" = 0 ] && [ "$removed" = 0 ] && shell_up 60; then
    ok "sd: card in/out, shell alive (frames $hi $hc)"
  else
    bad "sd: card in/out"
  fi
else echo "[$(el)s] SKIP sd: no -s image"; fi

# 7. capture -> file -> playback
if [ $CAP = 1 ]; then
  python3 -I "$E/tools/a5kkey.py" --mon "$MONP" card in "$W/sd.img"
  sleep 20
  sd_checkpoint reinserted true || bad "capture: SD image or slot switch missing"
  read -r j0 _ _ _ avf a0 <<<"$(jpgs "$W/sd.img")"
  # Send the two stock dialog confirmations. The firmware can
  # flush AVF_INFO after the dialog returns, so poll the card before
  # setting the capture baseline.
  if [ "$avf" = 0 ]; then
    awake "creating the image database"
    key ok 300 45
    awake "closing the image database dialog"
    key ok 300 10
    database_started=$(date +%s)
    while :; do
      read -r j0 _ _ _ avf a0 <<<"$(jpgs "$W/sd.img")"
      if [ "$avf" = 1 ] || [ $(( $(date +%s) - database_started )) -ge 120 ]; then
        break
      fi
      sleep 5
    done
    if [ "$avf" = 1 ]; then
      echo "[$(el)s] card: image database appeared after $(( $(date +%s) - database_started ))s"
    else
      echo "[$(el)s] note: no AVF_INFO within 120s of the final OK"
    fi
  fi
  baseline="$W/capture-baseline.json"
  if inventory=$(jpgs "$W/sd.img" "$baseline" save); then
    read -r j0 _ <<<"$inventory"
  else
    bad "capture: could not record the pre-shutter inventory"
    exit "$FAIL"
  fi
  awake "the shutter"
  if waited=$(card_ready 120); then
    echo "[$(el)s] capture: shooting ready ${waited}s after the last card step"
  else
    bad "capture readiness: no settled shooting frame in ${waited}s; shutter skipped"
    frame card_not_ready >/dev/null
    check_end_shell
    finish
  fi
  key half 300 6
  key full 800 2; t=$(date +%s); j1=$j0   # S1 then S2: a shorter press ends before AF releases
  jn=-
  while [ $(( $(date +%s) - t )) -lt 300 ]; do
    if inventory=$(jpgs "$W/sd.img" "$baseline"); then
      read -r j1 jn js jf _ <<<"$inventory"
      [ "$jn" != - ] && break
    fi
    sleep 5
  done
  if [ "$jn" != - ] && [ $((js % 32768)) = 0 ] && [ "$jf" = 1 ]; then
    ok "capture: $jn.JPG written after $(( $(date +%s) - t ))s ($js B, FFD8, 32 KiB multiple; $j1 JPGs)"
  else bad "capture: JPGs $j0 -> $j1 in $(( $(date +%s) - t ))s (${jn:-} ${js:-} ffd8=${jf:-})"; fi
  # PLAY is not taken while the camera still writes (the NAND's drive mode is continuous:
  # one press = 2-3 RAW+JPEG pairs, 20 MB per ARW). Require the new
  # filenames and sizes to stay stable over 20 s.
  t=$(date +%s); prev=""; n=0
  c1=0; a1=0; pairs=0; unpaired=0
  while [ "$jn" != - ] && [ $(( $(date +%s) - t )) -lt 240 ]; do
    if inventory=$(jpgs "$W/sd.img" "$baseline"); then
      read -r c1 _ _ _ _ a1 pairs unpaired signature <<<"$inventory"
      if [ "$pairs" -gt 0 ] && [ "$unpaired" = 0 ] && [ "$prev" = "$signature" ]; then
        n=$((n+1)); [ $n -ge 2 ] && break
      else
        n=0
      fi
      prev=$signature
    else
      prev=""; n=0
    fi
    sleep 10
  done
  if [ "$n" -ge 2 ]; then
    echo "[$(el)s] card settled: $c1 JPG, $a1 ARW ($pairs new pairs)"
  elif [ "$jn" != - ]; then
    bad "capture: new files did not settle as JPEG/ARW pairs ($pairs pairs, $unpaired unpaired)"
  fi
  # PLAY moves VPH ch51 from the live-view buffers (0x8Cxxxxxx-0x8Dxxxxxx, three in turn)
  # to the playback display buffers (0x9D400000/0x9D800000/0x9DC00000, RE_SA_JPEG.md 7);
  # a press taken during a late write is ignored, so try up to 3 times
  playback_addr=
  for k in 1 2 3; do
    awake PLAY
    key play 300 25
    a=$(mon 'xp /1wx 0xF3441220' | awk '/:/{print $2}')
    if [[ "$a" =~ ^0x9[dD][[:xdigit:]]{6}$ ]]; then
      playback_addr=$a
      break
    fi
    sq=$(sequencer)
    echo "[$(el)s] note: PLAY $k not taken (ch51 ${a:-unreadable}; $(mon 'info status' | tr -d '\r' | grep -o 'VM status.*'); selector $sq)"
    frame "play_fail$k" >/dev/null
  done
  if [ -z "$playback_addr" ]; then
    bad "playback: ch51 never selected a playback buffer"
  else
    read -r hp _ <<<"$(frame play)"
    mon "pmemsave $(( playback_addr + 540 * 3840 )) 3840 \"$W/line.bin\"" >/dev/null
    lit=$(python3 -I -c '
import sys
with open(sys.argv[1], "rb") as line:
    data = line.read()
if len(data) != 3840:
    raise SystemExit("incomplete playback luma line")
print(f"{sum(v > 8 for v in data[1::2]) / 1920:.2f}")
' "$W/line.bin" 2>/dev/null)
    awk -v l=${lit:-0} 'BEGIN{exit !(l > 0.5)}' && ok "playback: display buffer $playback_addr middle line $lit lit (frame $hp)" \
      || bad "playback: display buffer $playback_addr middle line ${lit:-unreadable} lit"
  fi
  key half 300 8
fi

check_end_shell
finish
