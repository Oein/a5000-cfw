# connectivity — Wireless/USB/app "feature flows" (per user-facing feature)

> Documents how the stock connectivity features (send to smartphone, smartphone control/Smart Remote, view on TV/DLNA, NFC one-touch, PlayMemories apps, USB MTP/PC Remote) work as
> **entry point → which daemon/service → transport protocol**, and whether route-b (the injected UI) **can drive each of them or should leave them to stock/Android**. The stacks themselves (AR6003/wpa_supplicant/USB controller) and the Wi-Fi drop during AF are covered by the prior documents below.

| No. | Report | Status |
|---|---|---|
| 0001 | [Wi-Fi/NFC/USB/app feature flows + route-b verdict](0001.%20wifi-nfc-usb-apps.md) | derived (static) + emulator-observed. Full mapping of the 6 feature flows. Includes new RE of orb-server (WebAPI :10000) |
| 0002 | [native/Android boundary per protocol](<0002. native-android-boundary-per-protocol.md>) | **D3.** Wi-Fi/USB/PTP/PTP-IP/NFC are all **native** (im.elf infra libs + WS_SubProcess.elf wpa_supplicant + orb-server), kernel `.ko` via `syscall(128)`; Android NOT in the control path. Correction: a **native PTP-IP responder** (`PtptIp`, port 15740) exists. `mtpd` = Android VPN, not camera MTP. UI triggers/subscribes; only orb-server is "run-it-ourselves" |
| 0003 | [Wi-Fi/streaming infra trio: mDNS, streaming server, NetContUtil](<0003. wifi-streaming-mdns-server-netcontutil.md>) | derived (static Ghidra). mDNS responder + SSHLA streaming server + NetContUtil DB bridge |
| 0004 | [Wi-Fi remote control + net connection/device-info libs](<0004. wifi-remote-control-net-connection-deviceinfo.md>) | derived (static Ghidra). libInfraRemoteControlNet / NetConnectionManager / NetDeviceInfo — relevant to the mobile-remote protocol |
| 0005 | [Wi-Fi Direct GO manager + USB host storage](<0005. wifi-direct-go-usb-host-storage.md>) | derived (static Ghidra). libGOConnectionManager (Wi-Fi Direct Group-Owner, AP side of send-to-smartphone) + libInfraUsbHostStorage (USB host mass-storage) |
| 0006 | [Native open AP registration and renderer discovery](0006.%20native-open-ap-registration-and-discovery.md) | Stock and guarded Card CFW registered a virtual AP and delivered matching decoded JPEG pixels to a virtual TV. The guarded cold profile lacked the Android supplicant entry even though its native Backup record reloaded. |
| 0007 | [View on TV second photo and AP profile split](<0007. view-on-tv-second-photo-and-ap-profile-split.md>) | Multi-photo DLNA delivery verified on stock and guarded CFW: the 0006 single-photo limit came from a renderer fixture missing `s:encodingStyle`. The guarded cold AP loss happens because the native list is rebuilt from the `/android/data` supplicant file, which the guard does not persist (`/setting` only). |
| 0008 | [Smart Remote Camera API capture, orb-server IPC, PC Remote PTP](<0008. smart-remote-camera-api-and-pc-remote-ptp.md>) | Emulator-verified (stock 567fceb). Smart Remote Embedded = Android srctrl on :8080 + DD on :61000 (not orb-server); DD, API list, getEvent (15 s long poll), liveview framing and actTakePicture captured. orb-server↔im.elf IPC (TCP 60884 + localloopback + shm pools) mapped statically. PC Remote PTP 9201/9202/9205/9207/9209, events C201/C202/C203 and 0xFFFFC001 JPEG/ARW transfer verified. An ar6003 model defect (22-byte own-BSS CONNECT event) blocks host Wi-Fi clients. |
| 0009 | [Guarded Wi-Fi access point persistence](<0009. guarded-wifi-access-point-persistence.md>) | Emulator-verified. The launcher (step 5d) restores the card copy `A5K/WPA.CNF` over `wpa_supplicant.conf` while the guard is UP and a tmpfs loop saves changes back. A WPA2 AP registered in one guarded session stayed registered and connected after the next guarded cold boot; NAND unchanged within each session; no-card boot stock. |

## Current summary (one line each)
- **Smartphone control / Smart Remote** = Sony **Camera Remote API** (`orb-server` standalone daemon, TCP **:10000**, endpoints `/sony/camera|guide|system`, live view MJPEG **:60152**, served by im.elf). The im.elf WebApiAddon handles the actual camera commands; orb-server is an HTTP↔im.elf bridge. **Correction ([0008](<0008. smart-remote-camera-api-and-pc-remote-ptp.md>)):** the built-in *Smart Remote Embedded* app does not use orb-server. The Android app `com.sony.imaging.app.srctrl` serves the API on :8080 (device description on :61000) and drives the engine through the camera HAL and SDCom. route-b **can launch it directly** (RAM binary).
- **View on TV** = UPnP/**DLNA DMS** (MediaServer:1, ContentDirectory+ConnectionManager) + the Sony **XPushList** service pushing to a DMR (TV). The server is **inside im.elf** (`libInfraDlnaControl`), not a standalone daemon.
- **Send to smartphone / send to computer** = behind the Wi-Fi Direct GO (camera = AP 10.0.0.1), a transfer server inside im.elf serves images to PlayMemories Mobile/PlayMemories Home. Transfer wire details are device-only.
- **NFC one-touch** = FeliCa Plug dynamic tag (read-only NDEF: Wi-Fi Direct SSID/PW + PlayMemories AAR). Details in `emulator/docs/RE_NFC.md`. route-b can only subscribe to on/off and handover; the tag response is fixed inside im.elf InfraNfc.
- **PlayMemories apps (PMCA)** = Android 2.3.7 activities inside the `/android` chroot. Launching = ABT world switch (`menu/0003`). Installation = USB app-download gadget (`emulator/docs/RE_USB_APP_INSTALL.md`). OpenMemories is discontinued → replaced by our own design.
- **USB MTP vs PC Remote** = the same F_USB20HDC gadget, only the PID differs (MTP 0x047D family / PC-Remote **0x094F**, measured in [0008](<0008. smart-remote-camera-api-and-pc-remote-ptp.md>)). Mode selection = `view/USBAUTO|USBMASSSTORAGE|USBMTP|USBREMOTEPC`. The controller is in `emulator/docs/RE_USB*`.

## Prior/adjacent documents (do not duplicate)
- `../emulator/RE_WIFI.md` — AR6003 stack, wpa_supplicant, CT services, emulator model spec.
- `../emulator/RE_NFC.md` — full NFC chip/driver/NDEF/handover coverage.
- `../emulator/RE_USB.md` · `RE_USB_DEVICE_CONTROLLER.md` · `RE_STORAGE_USB.md` · `RE_USB_APP_INSTALL.md` — USB gadget/controller/app install.
- `docs/RE/network/0001` — Wi-Fi drop during AF (scheduling starvation). **This category does not cover it again.**
- `docs/RE/menu/0003` — app launching (ABT world switch), action items, wireless menu triggers.
- `packages/android-app/docs/NATIVE_PORT_PLAN.md §5` — our own Wi-Fi design (W1~W6).

## Open items
- ~~getEvent/liveview bytes~~: captured on the Smart Remote Embedded path ([0008](<0008. smart-remote-camera-api-and-pc-remote-ptp.md>)). Remaining: the native orb-server path at runtime (which stock feature raises SID 361/373 through WebApiLauncher.sh) and an EVT/CMD/CMP capture on 127.0.0.1:60884 and :10000 localloopback (static layout in 0008 §4).
- ~~ar6003 own-BSS CONNECT~~: fixed (0008 §10) together with a second defect (AP_SET_MLME authorize/unauthorize was treated as deauth). A host-namespace station now joins the camera's AP with WPA2 and DHCP and reaches Smart Remote (:8080, liveview) and Send to Smartphone (:64321). Remaining: the first-attempt "Cannot find access point" in View on TV.
- Smart Remote Embedded: why Get/SetExposureCompensation and getShutterSpeed return 403, and the NwFatalErrorState after stopRecMode (0008 §2).
- The wire protocol for "send to smartphone" image transfer (DLNA pull or Sony-specific push) — real device/phone-app capture.
- The numeric values of the ABT `ANDROID_*` cmds and the production call sequence (`menu/0003` unresolved).
- ~~PC Remote PTP vendor operation set~~: enumerated and verified (0008). Remaining: the response code after the bulk-IN stall for unadvertised ops, the meaning of D2C5 (getset 0x83), and liveview object 0xFFFFC002 with D221 on.
