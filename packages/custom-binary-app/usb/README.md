# usb/ - a5kusbx: a custom USB command channel (ext-cmd plug-in)

`a5kusbx.so` is injected into `im.elf` (by the card launcher, part `usbx`, or by hand with
`a5kinject`). It registers ext-cmd number **0xA5** with the camera's own ext-cmd service
(`libInfraExtCmdSvc`), exactly as the stock plug-ins do. The stock USB transports then carry it:
no gadget change, no re-enumeration, no flash write. Without the library the command number does not
exist (stock behaviour).

- RE of the plug-in interface: `docs/RE/usb/0001. custom-usb-protocol-registration.md`
- Hardening, emuNAND interplay, USB modes during a guarded session: `docs/RE/usb/0002. usb-modes-in-emunand-sessions-and-channel-hardening.md`
- The protocol-2 hang (deadlock with the PTP transport thread), its fix, soak results: `docs/RE/usb/0003. usb-channel-hang-root-cause.md`
- The second-session inject hang (constructor waited for the card while holding the loader lock), its fix, the bounded injector: `docs/RE/usb/0004. usbx-inject-hang-second-session.md`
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
offers that as "[down] load only the USB channel"). Absent file = part skipped. The part is optional:
a failed or timed-out inject is logged (`USBX FAIL: a5kinject rc N ...`, result line `usbx failed`)
and the launcher goes on to the UI. The inject is bounded by `A5K_USBX_INJ_TIMEOUT` (default 20 s,
passed to `a5kinject` as `A5K_INJ_TIMEOUT`); the launcher then waits up to 20 s for the
`a5kusbx proto` line, because the channel starts on a thread of its own (below).

**Constructor rule (usb/0004).** The constructor runs inside `a5kinject`'s `dlopen` on `im.elf`'s
main thread, with glibc's loader lock held. It only starts a thread; everything else (OSAL symbols,
self-test, buffers, queue, registration, the key-file check on the card) runs there. Before this,
the constructor's `stat()` of `A5K/USBX.KEY` was a FUSE request to `im.elf`'s own `FuFsys` thread,
and when that was the boot's first failed lookup on the card (no key file, second session),
`FuFsys` first had to bind its logging function lazily, which needs the loader lock: deadlock,
`im.elf`'s main thread stuck for good (measured, emulator). Any library injected with `a5kinject`
must follow the same rule (no file access on the card, no OSAL call, no wait for another thread in
a constructor).

Tmpfs files (`/android/a5k/`): `usbx.log` (log; moved to `usbx.log.old` at 256 KiB, so at most
~512 KiB of RAM), `usbx.online` (exists during a USB session), `usbx.exec` (create it to allow EXEC;
off by default), `usbx.stop` (watcher goes idle: no attach from the next plug on; the number then
does not exist, `0x2006`), `usbx.dump` (create it: a thread / lock dump goes to the log, file
removed), `usbx.dumpregs` (with it, dumps also signal every `im.elf` thread for pc / lr / a stack
scan; diagnostics only), `usbx_launch.armed` / `usbx.shooting` / `usbx_launch.out` (LAUNCH).

In the im.elf-free CFW (`REPLACE.SH`) nothing is injected: `engine_host` loads the same card file after the UI when
`A5K/REPLACE.MD5` lists it (`mkcard.py --replacement` does that). LAUNCH is refused there.
[boot/0039](<../../../docs/RE/boot/0039. replacement-native-services-usb-and-wireless.md>) section 6.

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

## Protocol 3

Transport: PTP vendor ops `0x9280` (SonyDiExtCmd_write, param = 0xA5, data host->camera) and
`0x9281` (SonyDiExtCmd_read, param = 0xA5, data camera->host; `0x2019 DeviceBusy` until the response
is posted). Mass-storage transport (SCSI CDB `0x7A`) exists too but is not a supported mode
(see the USB rule).

```
request : u32 'A5KX' (0x584B3541), u16 op, u16 flags (0), u32 seq, u32 len, payload[len]
response: u32 'A5KX',              u16 op, s16 status,   u32 seq, u32 len, payload[len]
```
One request, one response. Request at most 8 KiB (incl. the header), response at most 64 KiB - 16 of
payload. Status 0 = ok, negative errno otherwise. Protocol 3 = protocol 2 + flow control (below);
the request / response format and the ops 1-8 are unchanged.

| op | name | auth | request payload | response payload |
|---|---|---|---|---|
| 1 | PING | open | any bytes | `a5kusbx proto=3 key=present\|absent auth=0\|1 attach=N start=N echo=` + the bytes |
| 4 | INFO | open | - | attach / session counters, `late=` / `busy=` / `watchdog=` counters |
| 5 | CHALLENGE | open | - | 16 random bytes (`/dev/urandom`); single use, valid 60 s. `-2` no key file, `-1` locked |
| 6 | AUTH | open | 32 bytes `HMAC-SHA256(key, "a5kusbx-auth-v2" \|\| challenge)` | text; status 0 = authenticated, `-13` = wrong |
| 2 | READ | yes | u32 offset, u32 max, path `\0` | file bytes; `-13` path not on the allow-list |
| 3 | EXEC | yes | shell command | stdout+stderr; killed after 8 s (`-62`, output so far); `-1` when `/android/a5k/usbx.exec` is absent |
| 7 | STATUS | yes | - | text: uptime, MemFree, guard loaded / last heartbeat card state / NOHOT, markers, injected .so's, UI log, launcher result + last FAIL, app start, MD5SUMS |
| 8 | LAUNCH | yes | parts (`[a-z,]*`, empty = launcher default) | text; arms a launcher run that starts after the unplug, once the shooting screen is in front (below). `-16` busy, `-2` no launcher, `-22` bad parts |
| 9 | RESULT | open | u32 seq of a request answered `-115` | that request's response, with its own op / seq header (single fetch); `-115` still running; `-2` nothing stored (fetched already, another request was sent since, or a new USB session) |
| 10 | PANEL | yes | one action byte, 0 show, 1 MENU, 2–5 up/down/left/right, 6 centre, 7 back | status 0 publishes `/android/a5k/remote-panel.ppm` for READ, `-1` if guard or navigation policy refuses, `-19` without the UI, `-38` for an older UI |

### Flow control and timeouts (protocol 3)

| status | meaning | host action |
|---|---|---|
| `-115` (EINPROGRESS) | the request was not finished within **2 s** (`BUDGET_MS`); it keeps running on the camera | poll op 9 RESULT with its seq (`a5k_usbx.py` does it, up to 60 s) |
| `-16` (EBUSY) | an earlier request (answered `-115`) still runs; nothing was done | retry later (`a5k_usbx.py` retries every 0.2 s) |
| `-11` (EAGAIN) on CHALLENGE / AUTH | a failed AUTH a moment ago: refused for 0.5 s x failures | wait and retry |
| `-5` (EIO) | the watchdog fired: a request ran for more than **30 s** (`WATCHDOG_MS`); the log holds a thread dump | the channel refuses everything until that request returns; reboot the camera if it never does |

Why: the receive callback runs in the PTP transport's own thread ("PtpExtCmd"), and every response
must be posted from there (usb/0003: posting from another thread deadlocks the transport, and the
camera then neither answers USB, nor auto-powers-off, nor obeys the power lever). The callback hands
the request to the plug-in's worker thread and waits at most 2 s for it, so the transport thread is
never held longer than that. Other bounds: a response not read by the host within 10 s is dropped
by the transport (`XFER_CMP tx` with an error status) and the plug-in goes back to receiving; EXEC
children are killed after 8 s; nothing in the plug-in waits without a time limit on a lock that
Sony's code holds.

### Cable unplug

An unplug at any point is a normal event. The transport cancels the armed receive or the pending
response (stock log lines `usbg_ext_cmn.c(290): [E]` and `usbg_ext_data.c(151): [E]`, harmless) and
the ext-cmd service is destroyed. The plug-in sees the service go away (50 ms poll) and then: ends
the authentication, drops a stored RESULT (a request still running finishes, but its result
cannot be fetched in a later session), removes `usbx.online`, and attaches again on the next plug. Nothing of ours
holds a USB resource across the unplug. A LAUNCH armed before the unplug is not affected (it waits
for exactly this).

Attach timing: the service exists only during a USB session; the plug-in must attach after the PTP
transport has registered (its queue `0xE38273` has a receiver) and before the transport is activated
(`START_EVT`). The watcher waits for the transport, attaches within 1.5 s of the session start or
not at all for that plug (a late attach is inactive anyway), and logs when the attach reached no
transport (`0x2006` for this plug). The plug-in being injected while a cable is in: the channel
works from the next plug.

### Power management

The plug-in changes no power-management state (no APO inhibit, no wake lock, nothing in Backup).
Auto power-off and the power lever are stock: the camera does not auto-power-off while a cable is
in (stock), and does after the unplug (usb/0003: measured with and without the plug-in, after
the soak). What used to break them was the protocol-2 deadlock: the PTP transport thread never
returned, so the USB session could not be torn down, which blocked both the stock auto power-off and
the lever's power-off sequence (usb/0003).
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
- `a5kinject` can abort a call that hangs in an interruptible wait (registers back, loader lock
  released), but not one whose thread sits in an uninterruptible wait such as a FUSE request already
  taken by `FuFsys`: it then returns exit 5 and stays the thread's tracer in the background, and
  `im.elf` stays broken until a power cycle (usb/0004 §4.3). The constructor rule above is what
  prevents that.
- One request at a time. A request longer than 2 s (EXEC, a large READ on a slow card) is answered
  `-115` and fetched with RESULT; the host must not assume the response arrives with the request.
- A handler that never returns (none is known to) cannot be killed: the watchdog only disables the
  channel and logs. The stock ext-cmd service has no detach for a plug-in like this one, so the
  number stays attached until the cable is unplugged; the plug-in does not attach again while
  disabled.
- The plug-in never holds the USB transport thread for more than ~2 s per request (twice in the
  soaks the whole of `im.elf` stalled for 12-16 s, our threads included; the transfer then
  completed), and stock ext-cmd numbers keep working beside it (usb/0003).
- The power lever and auto power-off were measured after unplugs, not with a cable in. USB after a
  HOT resume was not working in the emulator in the two tries with the plug-in loaded; no stock
  control could be taken (usb/0003 §6).
- Rarely (1 of 133 plugs in the usb/0003 soaks, emulator) the camera's PTP transport does not take the number although
  the attach succeeded: the first receive is refused and the host gets `0x2006` for 0xA5 on that
  plug (stock numbers unaffected; `usbx.log`: `START_EVT: the transport refused the receive`;
  INFO `not-taken=`). Unplug and plug again. Cause in the stock attach / transport registration
  path, not isolated (usb/0003).
- Emulator-measured. The real camera has not run protocol 3 [dev].
