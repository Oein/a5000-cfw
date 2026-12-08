#!/bin/bash
# cfw_teardown.sh — cfw_deploy.sh 원복 (route-b UI 내리기 + 패치 revert). 벽돌0.
# a5kinproc는 /android/a5k/stop 파일로 UI 훅을 내린다(.so는 매핑 유지, 재부팅 시 소멸).
# WiFi 패치는 affinity 원복. 자동실행(dmode/env.txt)도 제거. 완전 초기화는 재부팅.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"; ROOT="$(cd "$HERE/../../.." && pwd)"
IP="${1:?usage: cfw_teardown.sh <ip>}"
CAM() { CAM_HOST="$IP" python3 -I "$ROOT/packages/tools/scripts/cam.py" -t "${2:-20}" "$1" 2>&1 | grep -ivE '__END|exit='; }

echo "== cfw_teardown -> $IP =="
nc -z -G 3 "$IP" 23 >/dev/null 2>&1 || { echo "telnet 미도달 — 재부팅하면 전부 원복됨(tmpfs)"; exit 0; }
echo "-- 1) UI 훅 내리기 (stop 파일) --"
CAM 'busybox touch /android/a5k/stop; busybox echo stop-placed'
echo "-- 2) WiFi affinity 원복 --"
CAM 'busybox sh /android/a5k/wifi_revert.sh 2>/dev/null | busybox tail -1 || busybox echo "wifi_revert 없음(미적용)"' 30
echo "-- 3) Recipe A 마커/자동실행 제거 --"
CAM 'busybox rm -f /android/a5k/vdf_stream /setting/env.txt /setting/mode/dmode; busybox sync; busybox echo cleared'
PID="$(CAM 'busybox pidof im.elf' | tr -dc '0-9')"
[ -n "$PID" ] && CAM "busybox echo 0 > /proc/$PID/oom_adj; busybox echo oom-restored"
echo "== teardown 완료 (완전 초기화는 전원 재부팅) =="
