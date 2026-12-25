#!/bin/sh
# Run a5k_usbx.py over the real USB cable on macOS.
# macOS ptpcamerad re-claims the camera's PTP interface on demand (even after
# launchctl disable), so libusb_claim_interface gets EACCES. Defeat it by killing
# ptpcamerad in a tight background loop while retrying the claim; libusb wins during
# a kill window. (Same trick gphoto2 needs on modern macOS.)
cd "$(dirname "$0")" || exit 2
# background killer: hammer ptpcamerad for ~20 s
( end=$(( $(date +%s) + 20 ))
  while [ "$(date +%s)" -lt "$end" ]; do
    killall ptpcamerad 2>/dev/null
    killall PTPCamera 2>/dev/null
    sleep 0.02
  done ) &
KL=$!
rc=1
i=0
while [ "$i" -lt 12 ]; do
  if python3 a5k_usbx.py "$@"; then rc=0; break; fi
  i=$((i+1))
  sleep 0.25
done
kill "$KL" 2>/dev/null
exit "$rc"
