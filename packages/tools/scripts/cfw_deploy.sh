#!/bin/bash
# cfw_deploy.sh — route-b "완성본" 원커맨드 배포 (호스트에서 실행, adb+telnet 오케스트레이션).
#
# 하는 일: a5kinproc.so(+a5kinject)를 기기 RAM tmpfs(/android/a5k)에 올리고 im.elf에 ptrace 주입,
# 직후 oom 보호(카메라가 OOM 1순위 희생되는 구조 방지) + 선택 패치(WiFi/Recipe A) 적용.
# 전부 휘발(재부팅 원복, 플래시 미기록) = 벽돌위험 0.
#
# 자동실행 주의(docs/RE/boot/0005, network/0001): LD_PRELOAD(dmode+env.txt)는 **콜드 부팅만** 걸림.
# 실기는 전원레버 OFF/ON이 warm 재개라 자동실행 미발동 → 이 수동 배포가 기본 경로.
# (--autostart는 콜드부팅 보조로만 /setting에 dmode+env.txt 설치.)
#
# 사용:
#   cfw_deploy.sh <ip> [--so <path>] [--wifi] [--recipe-a] [--autostart] [--no-oom]
#   예) cfw_deploy.sh 192.168.10.181 --recipe-a
#   teardown: cfw_teardown.sh <ip>
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
IP="${1:?usage: cfw_deploy.sh <ip> [opts]}"; shift || true
SO_DEFAULT="$ROOT/packages/custom-binary-app/platform/a5000-inproc/build/a5kinproc.so"
INJECT="$ROOT/packages/emulator/tools/a5kinject"
ASSETS="$ROOT/packages/custom-binary-app/uicore"   # (assets staged separately if present)
SO="$SO_DEFAULT"; DO_WIFI=0; DO_RECIPE=0; DO_AUTOSTART=0; DO_OOM=1
while [ $# -gt 0 ]; do case "$1" in
  --so) SO="$2"; shift 2;; --wifi) DO_WIFI=1; shift;; --recipe-a) DO_RECIPE=1; shift;;
  --autostart) DO_AUTOSTART=1; shift;; --no-oom) DO_OOM=0; shift;;
  *) echo "unknown opt: $1"; exit 2;; esac; done

ADB="$(ls "$HOME"/Library/Android/sdk/platform-tools/adb 2>/dev/null || command -v adb)"
CAM() { CAM_HOST="$IP" python3 -I "$ROOT/packages/tools/scripts/cam.py" -t "${2:-20}" "$1" 2>&1 | grep -ivE '__END|exit='; }
PUSH() { "$ADB" -s "$IP:5555" push "$1" "/data/local/tmp/$2" >/dev/null 2>&1; }

[ -f "$SO" ] || { echo "ERR: a5kinproc.so 없음: $SO (먼저 ./build.sh a5000-inproc)"; exit 1; }
[ -f "$INJECT" ] || { echo "ERR: a5kinject 없음: $INJECT"; exit 1; }

echo "== cfw_deploy -> $IP =="
echo "   so=$SO"
nc -z -G 3 "$IP" 23 >/dev/null 2>&1 || { echo "ERR: telnet:23 미도달 (기기 wifi/전원 확인)"; exit 1; }
"$ADB" connect "$IP:5555" >/dev/null 2>&1

echo "-- 1) 스테이징 (tmpfs) --"
PUSH "$SO" a5kinproc.so
PUSH "$INJECT" a5kinject
[ -f "$ROOT/packages/tools/scripts/wifi_survive.sh" ] && PUSH "$ROOT/packages/tools/scripts/wifi_survive.sh" wifi_survive.sh
CAM 'busybox mkdir -p /android/a5k; cd /android/a5k; for x in a5kinproc.so a5kinject wifi_survive.sh; do busybox cp /android/data/local/tmp/$x ./ 2>/dev/null; done; busybox chmod 755 a5kinject; busybox echo staged'

PID="$(CAM 'busybox pidof im.elf' | tr -dc '0-9')"
[ -n "$PID" ] || { echo "ERR: im.elf pid 못 구함"; exit 1; }
echo "   im.elf pid=$PID"

if [ "$DO_RECIPE" = 1 ]; then echo "-- Recipe A 마커 on (present=/dev/stream) --"; CAM 'busybox touch /android/a5k/vdf_stream; busybox echo recipeA-on'; fi

echo "-- 2) 주입 (a5kinject $PID c37cc) --"
CAM "cd /android/a5k && ./a5kinject $PID /android/a5k/a5kinproc.so c37cc 2>&1 | busybox tail -4" 30
sleep 1
MAPPED="$(CAM "busybox grep -c a5kinproc /proc/$PID/maps")"
echo "   a5kinproc mapped segments=$MAPPED"

if [ "$DO_OOM" = 1 ]; then echo "-- 3) oom 보호 (im.elf oom_adj=-17) + a5kinject 제거 --"; CAM "busybox echo -17 > /proc/$PID/oom_adj; busybox rm -f /android/a5k/a5kinject; busybox echo oom-protected"; fi
if [ "$DO_WIFI" = 1 ]; then echo "-- 4) WiFi survive 패치 (CPU3 예약) --"; CAM 'busybox sh /android/a5k/wifi_survive.sh 2>&1 | busybox tail -3' 40; fi

if [ "$DO_AUTOSTART" = 1 ]; then
  echo "-- 5) 자동실행 설치 (콜드부팅 전용 보조: /setting dmode+env.txt) --"
  CAM 'busybox mkdir -p /setting/a5k /setting/mode; busybox cp /android/a5k/a5kinproc.so /setting/a5k/a5kinproc.so 2>/dev/null; busybox echo "LD_PRELOAD=/setting/a5k/a5kinproc.so" > /setting/env.txt; : > /setting/mode/dmode; busybox sync; busybox echo "autostart(cold-boot) installed"'
  echo "   ※ warm 재개(전원레버)엔 미발동 — 콜드부팅(배터리탈거/업데이트)에서만."
fi

echo "== 배포 완료. teardown: cfw_teardown.sh $IP =="
