# memory — Physical Memory Layout, RAM Usage, Trim

The [three-configuration RAM measurement](<0005. stock-card-cfw-and-im-elf-free-ram.md>) records 27 guest snapshots and the post-cache-drop comparison for stock, Card CFW and im.elf-free CFW.

Repeated UI checks and paired N20 runs cover released gallery allocations and native model-query ownership. [Synchronous native model-list lifetime](<0006. synchronous-native-model-list-lifetime.md>)

The gallery measurements cover the retained image pool, thumbnail admission, streamed JPEG fallbacks and the scope of the 3.4 MB target. [Gallery decode memory and large JPEGs](<0007. gallery-decode-memory.md>)

The V4 RAM comparison measures stock and protected Card CFW under matched ordinary Android boots and records a separate im.elf-free deployment and debug N20 observation. [V4 camera RAM](<0008. v4-matched-camera-ram.md>)

The compact font pack reduces copied allocations and measured camera PSS on the matching replacement fixture. [Compact font assets and copied memory](<0009. compact-font-asset-memory.md>)

| No. | Report | Status |
|---|---|---|
| 0001 | [RAM Usage and Safe Trim List](0001.%20ram-footprint-and-trim.md) | emulator observed (stock + route-b injection), not confirmed on device |
| 0004 | [DMM extra-map rules and the lifetime of our OSD plane](0004.%20dmm-extra-map-rules-and-osd-plane-lifetime.md) | derived + stock emulator observed. DmmConfigExtra = extra maps (ids 950–999) gated by a 64-column per-rule quota; loaded only through PMCA MemoryMapConfig → ScalarDaemon op 0x17 + rule 62, unload resets the rule only; stock rule 3 (shooting) / 0 (playback). No per-process ownership: `/dev/stream` 0777 maps any PA uncached. Own OSD plane (0x4092E) held init→shutdown, survives all modes, no leak via stop, not reusable by stock. §6 emulator results: plane lifetime confirmed in a guarded session; pool-exhaustion chain reproduced (late DMM reply → `dmm_if.c:281` BUG on Movie P entry); rule sender `AsyncAllocRule` `0x43895914`; extra-map load verified end to end |
| 0003 | [dmm.ko — Device Memory Manager (unit/extent carve-out allocator)](0003.%20dmm-ko-device-memory-manager.md) | derived (static analysis). No char/ioctl, OSAL op 0x00~0x1b, 3 exports (udif_dmm·dmm_pre_suspend·dmm_direct_call), 9 read-only /proc/udm/dmm_* files |

## Key Facts
- Linux MemTotal 175.8 MB / DDR 512 MiB. The remaining ~336 MB is the `memrsv` carve-out (av-cam·video·stream pool).
- The largest consumer of Linux RAM is Android (PSS ~51 MB), followed by im.elf (~31 MB, mostly shared code). There is ~48 MB of reclaimable cold cache.
- Our UI uses +9.8 MB (the tmpfs assets at 6.6 MB are the largest item).
- The carve-out (~336 MB) is managed by `dmm.ko` (DMM) as a **unit/extent 2-layer allocator** (not CMA/ION; Sony UDIF+OSAL). Display/video buffers are drawn as DMM units and handed to im.elf as a PA. Leave the DMM layer alone and overwrite only the unit **contents** (0003).
- im.elf has `oom_adj=0` and Android `-16`, so on OOM the camera dies first.

## Open Items
- Collect on-device meminfo/cgroup/allocstall time series in the warm-resume state (to determine the cause of "out-of-RAM crashes")
- Whether on-device telnet/adb survive in the `stop zygote` low-memory mode
- Our asset subset and shadow buffer removal (code work, separate agent)
- On-device verification of runtime tuning of oom_adj/min_free_kbytes
