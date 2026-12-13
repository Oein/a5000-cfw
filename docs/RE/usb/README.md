# usb — USB device stack and custom USB protocols

| No. | Report | Status |
|---|---|---|
| 0001 | [Registering a custom USB protocol on the camera](<0001. custom-usb-protocol-registration.md>) | **Possible, RAM-only, prototyped in the emulator.** Gadget control belongs to `im.elf` (exclusive `otgcore`/`gadgetcore`; no gadgetfs/functionfs/configfs, `usbg_adb.ko` absent). Best path: an **ext-cmd plug-in injected into `im.elf`** that attaches its own command number to `libInfraExtCmdSvc` (`0xE18246`). Stock MTP (`0x9280/0x9281`) and MSC (`0x7A`) carry it with no re-enumeration. `a5kusbx.so` + `a5k_usbx.py`: PING/READ (81 KiB byte-exact)/EXEC work, alongside stock ext-cmd 1. Absent/idle → stock `0x2006`. Six mechanisms ranked; real-camera timing and throughput open |
