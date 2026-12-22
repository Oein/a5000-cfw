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

## Current summary (one line each)
- **Smartphone control / Smart Remote** = Sony **Camera Remote API** (`orb-server` standalone daemon, TCP **:10000**, endpoints `/sony/camera|guide|system`, live view MJPEG **:60152**). The im.elf WebApiAddon handles the actual camera commands; orb-server is an HTTP↔im.elf bridge. route-b **can launch it directly** (RAM binary).
- **View on TV** = UPnP/**DLNA DMS** (MediaServer:1, ContentDirectory+ConnectionManager) + the Sony **XPushList** service pushing to a DMR (TV). The server is **inside im.elf** (`libInfraDlnaControl`), not a standalone daemon.
- **Send to smartphone / send to computer** = behind the Wi-Fi Direct GO (camera = AP 10.0.0.1), a transfer server inside im.elf serves images to PlayMemories Mobile/PlayMemories Home. Transfer wire details are device-only.
- **NFC one-touch** = FeliCa Plug dynamic tag (read-only NDEF: Wi-Fi Direct SSID/PW + PlayMemories AAR). Details in `emulator/docs/RE_NFC.md`. route-b can only subscribe to on/off and handover; the tag response is fixed inside im.elf InfraNfc.
- **PlayMemories apps (PMCA)** = Android 2.3.7 activities inside the `/android` chroot. Launching = ABT world switch (`menu/0003`). Installation = USB app-download gadget (`emulator/docs/RE_USB_APP_INSTALL.md`). OpenMemories is discontinued → replaced by our own design.
- **USB MTP vs PC Remote** = the same F_USB20HDC gadget, only the PID differs (MTP 0x047D family / PC-Remote 0x0641). Mode selection = `view/USBAUTO|USBMASSSTORAGE|USBMTP|USBREMOTEPC`. The controller is in `emulator/docs/RE_USB*`.

## Prior/adjacent documents (do not duplicate)
- `../emulator/RE_WIFI.md` — AR6003 stack, wpa_supplicant, CT services, emulator model spec.
- `../emulator/RE_NFC.md` — full NFC chip/driver/NDEF/handover coverage.
- `../emulator/RE_USB.md` · `RE_USB_DEVICE_CONTROLLER.md` · `RE_STORAGE_USB.md` · `RE_USB_APP_INSTALL.md` — USB gadget/controller/app install.
- `docs/RE/network/0001` — Wi-Fi drop during AF (scheduling starvation). **This category does not cover it again.**
- `docs/RE/menu/0003` — app launching (ABT world switch), action items, wireless menu triggers.
- `packages/android-app/docs/NATIVE_PORT_PLAN.md §5` — our own Wi-Fi design (W1~W6).

## Open items (device-only)
- The actual getEvent/liveview bytes of the Camera Remote API, and the orb-server↔im.elf IPC message format (static symbols obtained; runtime capture needed).
- The wire protocol for "send to smartphone" image transfer (DLNA pull or Sony-specific push) — real device/phone-app capture.
- The numeric values of the ABT `ANDROID_*` cmds and the production call sequence (`menu/0003` unresolved).
- The PC Remote (USBREMOTEPC) PTP vendor operation set.
