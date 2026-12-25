#!/bin/sh
# GUI-session runner for a5k_usbx_mac (ICA needs an Aqua session; SSH has none).
cd /Users/oein/oein/a5k || exit 1
ARGS=$(cat /Users/oein/oein/a5k/ica-args 2>/dev/null)
: > ica.out
./a5k_usbx_mac $ARGS >> ica.out 2>&1
echo "EXIT $?" >> ica.out
