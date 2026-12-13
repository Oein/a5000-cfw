# usb/ - a5kusbx: a custom USB command channel (ext-cmd plug-in)

`a5kusbx.so` is injected into `im.elf` (by the card launcher, part `usbx`, or by hand with
`a5kinject`). It registers ext-cmd number **0xA5** with the camera's own ext-cmd service
(`libInfraExtCmdSvc`), exactly as the stock plug-ins do. The stock USB transports then carry it:
no gadget change, no re-enumeration, no flash write. Without the library the command number does not
exist (stock behaviour).

- RE of the plug-in interface: `docs/RE/usb/0001. custom-usb-protocol-registration.md`
- Hardening, emuNAND interplay, USB modes during a guarded session: `docs/RE/usb/0002. usb-modes-in-emunand-sessions-and-channel-hardening.md`
- Host tool: `packages/tools/scripts/a5k_usbx.py`

## Build

```
make            # docker image a5k-cross (arm-linux-gnueabi); output build/a5kusbx.so
make NAME=x.so  # another file name + soname (a second copy in the same boot, see 0001)
```

## Deploy

On the card (`mkcard.py` places it by default when `usb/build/a5kusbx.so` exists):

| card file | what |
|---|---|
| `A5K/A5KUSBX.SO` | the plug-in (md5 in `A5K/MD5SUMS`) |
| `A5K/USBX.KEY` | the shared secret, 16..64 bytes (`a5k_usbx.py keygen FILE`, `mkcard.py --usbx-key FILE`). Never listed in MD5SUMS, never readable over USB |

The launcher (`emunand/launcher/LAUNCH.SH`) injects it as part `usbx` (default parts
`emunand,ui,usbx`; `A5K_PARTS=usbx` loads only the channel on a stock camera; the boot2emuNAND app
offers that as "[down] load only the USB channel"). Absent file = part skipped.

Tmpfs files (`/android/a5k/`): `usbx.log` (log), `usbx.online` (exists during a USB session),
`usbx.exec` (create it to allow EXEC; off by default), `usbx.stop` (watcher goes idle),
`usbx_launch.armed` / `usbx.shooting` / `usbx_launch.out` (LAUNCH).

## Use (host)

The camera must be in **USB Connection = MTP** (MENU > Setup > USB Connection). In MTP mode the
camera keeps the card; Mass Storage and Auto hand the whole card to the computer as a block device,
which is unsafe during an emuNAND session (0002).

```
a5k_usbx.py keygen usbx.key                                  # then copy to A5K/USBX.KEY
a5k_usbx.py ping                                             # open: proto, key present, auth state
a5k_usbx.py --key usbx.key status                            # guard / card / launcher / versions
a5k_usbx.py --key usbx.key read /android/a5k/usbx.log
a5k_usbx.py --key usbx.key read /android/mnt/sdcard/A5K/LAUNCH.LOG --out launch.log
a5k_usbx.py --key usbx.key launch [--parts emunand,ui]       # starts after the cable is unplugged
a5k_usbx.py --key usbx.key exec 'cat /proc/meminfo'          # only with /android/a5k/usbx.exec
a5k_usbx.py --socket 127.0.0.1:PORT ...                      # emulator virtual cable
```

## Protocol 2

Transport: PTP vendor ops `0x9280` (SonyDiExtCmd_write, param = 0xA5, data host->camera) and
`0x9281` (SonyDiExtCmd_read, param = 0xA5, data camera->host; `0x2019 DeviceBusy` until the response
is posted). Mass-storage transport (SCSI CDB `0x7A`) exists too but is not a supported mode
(see the USB rule).

```
request : u32 'A5KX' (0x584B3541), u16 op, u16 flags (0), u32 seq, u32 len, payload[len]
response: u32 'A5KX',              u16 op, s16 status,   u32 seq, u32 len, payload[len]
```
One request, one response; at most 64 KiB - 16 per payload. Status 0 = ok, negative errno otherwise.

| op | name | auth | request payload | response payload |
|---|---|---|---|---|
| 1 | PING | open | any bytes | `a5kusbx proto=2 key=present\|absent auth=0\|1 attach=N start=N echo=` + the bytes |
| 4 | INFO | open | - | attach / session counters |
| 5 | CHALLENGE | open | - | 16 random bytes (`/dev/urandom`); single use, valid 60 s. `-2` no key file, `-1` locked |
| 6 | AUTH | open | 32 bytes `HMAC-SHA256(key, "a5kusbx-auth-v2" \|\| challenge)` | text; status 0 = authenticated, `-13` = wrong |
| 2 | READ | yes | u32 offset, u32 max, path `\0` | file bytes; `-13` path not on the allow-list |
| 3 | EXEC | yes | shell command | stdout+stderr (8 s cap); `-1` when `/android/a5k/usbx.exec` is absent |
| 7 | STATUS | yes | - | text: uptime, MemFree, guard loaded / last heartbeat card state / NOHOT, markers, injected .so's, UI log, launcher result + last FAIL, app start, MD5SUMS |
| 8 | LAUNCH | yes | parts (`[a-z,]*`, empty = launcher default) | text; arms a launcher run that starts after the unplug, once the shooting screen is in front (below). `-16` busy, `-2` no launcher, `-22` bad parts |

Authentication is per USB session: it ends when the ext-cmd service goes away (cable out). Five
failed AUTHs lock CHALLENGE until the cable is re-plugged; each failure also delays the answer
(0.5 s x failures). The key is read from the card at each CHALLENGE / AUTH and is never sent; the
HMAC is checked in constant time. No key file = every authenticated op is refused.

**READ allow-list** (after `realpath`, so `..` and symlinks cannot escape): anything under
`/android/a5k/`, and files directly in the card's `A5K/` folder whose name ends in `.LOG` or `.OLD`
(launcher logs). `A5K/USBX.KEY` is never readable. Everything else: `-13`.

**LAUNCH ordering.** The launcher must run with the camera on its shooting screen (engine resync,
custom UI; `docs/RE/boot/0023` s3). While a cable is in, the camera shows its "USB mode" screen, and
after the unplug it shows **playback**, not the shooting screen (measured, usb/0002 §7.2). LAUNCH
therefore only arms the start: a detached shell (reparented to init) waits until
`/android/a5k/usbx.online` is gone (cable unplugged, max 600 s), then until
`/android/a5k/usbx.shooting` exists (the plug-in's watcher keeps it while the stock shooting screen is
in front: Sony UI in front and funcMode in the shooting set, read with the same stock getters the
Track B engine uses; max 600 s), then 2 s, then runs `A5K/LAUNCH.SH` (with `A5K_PARTS=<parts>` when
given). **The user brings the camera from playback to the shooting screen** (PLAY, or the shutter
half-press). Output and `exit=N`: `/android/a5k/usbx_launch.out`; the plug-in logs the funcMode it
sees (`usbx.log`); the launcher's log and result line: `A5K/LAUNCH.LOG`. STATUS also reports the
stock screen (`stock screen: funcMode N (shooting|playback|menu|...)`).

## Limits

- The camera side trusts whoever holds the card key; anyone with the card can read the key. The
  channel protects against other software on a computer the camera is plugged into, not against
  someone who has the card.
- The channel is only as safe as the USB mode: use MTP (0002).
- Re-injecting the same file name in one boot does not run the constructor again (glibc keyed on
  the soname; `docs/RE/display/0005`); build another `NAME=` for a second copy.
