# Remote camera tests

Run the tools on the Linux host connected to the camera or running QEMU.
An existing SSH session to that host can run the same commands and retrieve
the reports and panel images.

## USB status on the camera

With the USBX-enabled Card CFW running and USB Connection set to MTP, connect
the camera to the host. Install PyUSB and use the bus and device address
reported by `lsusb`. Keep the USBX key file on the host.

```sh
python3 -I packages/tools/scripts/a5k_remote_test.py \
  --usb 001:004 --key /path/to/usbx.key
```

The command authenticates and requests STATUS. It exits successfully when
the guard, NOHOT, resync and UI checks pass. It prints the guard's last
card heartbeat when available. The heartbeat is historical. A missing
heartbeat leaves card state unknown. The default target is a guarded
session. Use `--expect stock` for a session with only USBX loaded and
the guard absent. The same check accepts the QEMU virtual cable through
`--socket 127.0.0.1:PORT`.

The normal MTP path can switch the stock view and require a half-press to
return to shooting after disconnection. The physical power lever and the
stock NOHOT probe remain operator actions.

## QEMU screen and buttons

Bind the QEMU HMP monitor to loopback and run the tool on the QEMU host.
Omit `--key` for a snapshot only.

```sh
python3 -I packages/emulator/tools/panel.py --monitor 60291 shooting.ppm
python3 -I packages/emulator/tools/panel.py --monitor 60291 --key menu menu.ppm
```

The resulting PPM contains the emulated LCD image. The command accepts one
button per invocation, including the direction keys, centre, playback,
half-shutter and shutter.

## A wired session that preserves the shooting screen

A single-cable implementation needs a USB control path that keeps the stock
shooting view active. The current authenticated channel runs inside Sony's
MTP session. A dedicated camera-side transport needs a QEMU proof of
enumeration and disconnect handling alongside the live shooting pipeline.
The first end-to-end check should show the actual panel, deliver one button
event and save a picture while attached, with the SD guard remaining UP.
