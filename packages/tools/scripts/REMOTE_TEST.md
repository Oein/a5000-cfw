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

## Wired CFW panel navigation

Build the matching release `A5KUI.SO` and `A5KUSBX.SO` and include
both in the card package with its regenerated `MD5SUMS`. Start the
guarded CFW normally with USB Connection set to MTP. Connect a data
cable to the Linux host. The host uses PyUSB and the provisioned
USBX key. This path uses the cable and can run with Wi-Fi off.

```sh
python3 -I packages/tools/scripts/a5k_usbx.py --key /path/to/usbx.key \
  panel show current.ppm
python3 -I packages/tools/scripts/a5k_usbx.py --key /path/to/usbx.key \
  panel-walk walkthrough show menu down center down center back back menu
```

For the automated hardware check, the runner performs guarded STATUS
before and after the same walk on a single authenticated USB session.
Use a fresh CFW session at its shooting screen. This command records
the frame SHA-256 values and checks that the menu steps differ and that
Back returns to the previous group view.

```sh
python3 -I packages/tools/scripts/a5k_remote_test.py \
  --usb 001:004 --key /path/to/usbx.key --walk evidence/wired-run
```

The walkthrough opens the CFW menu, navigates its columns and returns
in one authenticated session, saving a numbered PPM after each input.
The panel is the CFW drawing surface with RGB pixels. It excludes the
sensor image and native Sony screens. The allowed actions cover opening
the CFW menu, moving through categories, groups and rows, and going back.
Remote confirmation in the item column is refused before starting an
action or changing a setting.

This path uses the existing MTP transport and checks for an UP
guard on the camera's UI thread before each action. Sony's USB view
can still occupy the physical LCD. While that view owns the LCD, the
CFW draws the menu for the remote host without presenting it on the
physical panel. When CFW owns the LCD, the same action can present there
too. After a failed or interrupted request, request `panel show` before
deciding to send another key.

For the first owner-approved hardware check, confirm that the returned
screens change in the expected order during one attachment, and check
that the guard remains UP. Record what the physical LCD shows and
whether the normal local UI returns after disconnect. Keeping the
physical LCD in its CFW view throughout a USB attachment needs a
separate transport or a separately verified change to Sony's USB view.

[CEC playback test](../../../docs/RE/emulator/RE_HDMI.md#virtual-tv-right-test)
