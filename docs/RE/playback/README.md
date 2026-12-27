# docs/RE/playback

The replacement host now initializes the playback thumbnail cache. Native View Mode and Image Index, their return paths and lever-off passed on the populated emulator fixture. [Native playback thumbnail cache](<0012. native-playback-thumbnail-cache.md>)

Gallery indexing, preview loading, JPEG decoding, rendering, OSD transfer and idle sweeps, emulated panel timing and image memory are covered in the [gallery response measurements](<0011. gallery-response-measurements.md>).

The sequential stock and replacement runs record time to the first complete view, later panel regressions and a separate guest CPU trace. [Full-system panel response](<0011. gallery-response-measurements.md#6-full-system-response-on-the-emulated-panel>)

The [gallery worker and incremental grid](<0010. gallery-worker-and-incremental-grid.md>) record preview cancellation, shared zoom source and the QEMU playback checks.

Reverse engineering of the stock handling paths for playback (movie playback) and gallery/review (stored images, especially RAW .ARW). This is the evidence base for the route-b custom UI to drive/replace playback and the gallery directly. Status: 9 reports written, centered on static analysis (local Hex-Rays cache cross-checked against emulator RE docs). Items requiring device confirmation are listed in each document.

| No. | Title | One-line summary |
|---|---|---|
| 0001 | [video-playback](<0001. video-playback.md>) | Movie playback pipeline: container (AVCHD/MP4) → InfraMovieDecoder → SA ZIMA (AVC) → VDF YUV pin → VPH ch51, audio SA codecs, transport/control panel, route-b integration model |
| 0002 | [raw-gallery-thumbnail](<0002. raw-gallery-thumbnail.md>) | Gallery data model (MprIf/ObjMedia/AV index DB), funcMode-21 views (ViewIndexPb/ViewSinglePb), RAW thumbnail/preview = embedded ScreenNail (not a re-develop), InfraCacheMgr thumbnail cache, route-b integration model |
| 0003 | [stock-browser-position](<0003. stock-browser-position.md>) | Opening a stock playback screen at a chosen file: one synchronous call before opening sets the position (stills, MP4, AVCHD), with the path to index rules and the conditions. Includes the path-to-position rules used by the gallery, including days split across AVCHD index folders. After the stock screen closes, the gallery is back on the same file, and the first OK on an AVCHD clip works |
| 0004 | [end-of-stream-and-stop-contract](<0004. end-of-stream-and-stop-contract.md>) | What the DSPs owe the firmware at the end of a clip and after MENU: the video stop answer does not wait for queued pictures, audio replies `0x68`, `0x66`, `0x72`. Implemented as `-M movie-play=on`; natural end, MENU, pause and resume work for MP4. AVCHD does not play yet |
| 0005 | [avchd-playback-start](<0005. avchd-playback-start.md>) | Why AVCHD playback failed to start: the start code search unit at `0xF3490200` was missing, and the firmware refuses MBAFF. With both solved, a clip of field pictures plays to its end with AC-3 sound (`-M movie-play=on`). |
| 0006 | [trick-play-field-bit](<0006. trick-play-field-bit.md>) | Why fast forward ended in System Error: the display start is aligned to a field bit of SYSV that the emulator held at 0. With the bit toggling, fast forward, rewind, slow play and steps work |
| 0007 | [recorded-mp4-playback](<0007. recorded-mp4-playback.md>) | Native replay resumed after the recorder reported sync and predicted pictures. The same correlation held for the scene encoder at 30000/1001. |
| 0008 | [avchd-thumbnail-in-the-av-index](<0008. avchd-thumbnail-in-the-av-index.md>) | Read-only rule from `STREAM/nnnnn.MTS` to its JPEG in `AVIN0001.INT`: mark number in the playlist = position in the index list, then a slot of `0x3000` bytes. Checked on cards with up to 9 clips, after deletion and rebuild, and on the stock screen. MP4 does not use the file. Open: more than one playlist |
| 0009 | [guarded-recorded-mp4-menu](<0009. guarded-recorded-mp4-menu.md>) | Physical MENU during playback of a camera-recorded MP4 returns to the same native file. Center after a midpoint stop resumes at a nonzero position and reaches natural end under the Card CFW guard. |
| — | [movie/0003 §2](../movie/<0003. record-dataflow-and-playback-paths.md>) | **D3** two-path split: Path A on-camera gallery = `ObjPlayerMprAcsr::PlayMovie/PlayStillSingle`→libmpr/AviMMgr→ch51 (intra-im.elf, no SDCom); Path B = SDCom Player factory `Decode/Display/Record/DetectFace` (still-only, category 5). **Movie playback: zero SDCom surface** (precise negative) |

## Key conclusions (summary)
- **The playback video plane = VPH ch51 (panel YUV)** — the same plane as live view. Our OSD (ch53 panel OSD) stays separate as-is → the same structure as the route-b shooting passthrough allows an overlay on playback too.
- **Stock playback/gallery is a separate media subsystem** (engine ModelManager → ObjMedia/ObjCntMgr/MprIf → libmpr). In the emulator this PLAY path has historically been unstable because of its dependency on the EE_STOP handshake (it now completes with null-SA), and driving it on a real device is brick-sensitive.
- **RAW thumbnails/previews are not a re-develop; the embedded ScreenNail/thumbnail JPEG put into the ARW at capture time is decoded.** The engine RAW re-develop (InfDecoder ExecCmd_IMG_RawDevelop) is only a separate feature (RAW→JPEG/magnification), not the default gallery display path.
- **Recommended route-b model**: still-image gallery = we open DCIM directly and decode the embedded JPEG (already implemented as `playback_inproc.cpp`, brick-safe). Movies = driving the stock decoder is impractical → trigger stock playback and overlay only our OSD (same as the shooting passthrough).

The [pinned stock MP4 trace](<0001. video-playback.md#8-pinned-stock-mp4-playback-trace>) follows the registered synthetic clip through decoder open and picture-buffer exhaustion. The retained SA0 startup image confirms that the DSP loads its next branch target independently of the table-pointer mailbox. The stock resident relocates its second stage and configures separate windows for the following descriptor and code.

The [stock-recorded MP4 gallery replay](<0001. video-playback.md#816-stock-recorded-mp4-first-sample-admission>) identified an earlier issue in the recorder output: the empty video sync-sample table causes first-sample rejection despite decodable IDR access units.

The [JPEG and ARW orientation comparison](<0002. raw-gallery-thumbnail.md#9-jpeg-and-arw-thumbnail-orientation>) verifies which embedded rasters retain their stored pixels when native Rotate updates the orientation tags. The [replacement Gallery replay](<0002. raw-gallery-thumbnail.md#replacement-gallery-replay>) matched the Card CFW detail pixels for both file types and exercised native still zoom.

The [lone-ARW magnification check](<0002. raw-gallery-thumbnail.md#8-lone-arw-native-magnification-in-the-emulator>) matched the chosen native position and reproduced a green zoom image with a cold stock boot on the same media. Both single views displayed the embedded preview.

The [replacement Gallery zoom replay](<0003. stock-browser-position.md#replacement-gallery-and-selected-still-zoom>) verified selected-file handoff, native Tele and Wide zoom, horizontal and vertical pans, and MENU return to the same still.

The [movie-only card replay](<0003. stock-browser-position.md#host-decoder-controls>) verified selected-file handoff with visible video and PCM for MP4 and field-picture AVCHD without DCIM, after provisioning the host decoder tools. The current replacement UI also reproduced the archived mixed-card AVCHD waveform byte for byte after waiting for the native preview.

[YC compression on the panel path](<0001. video-playback.md#yc-compression-on-the-panel-path-why-movie-frames-looked-luma-only>) corrects the luma-only reading of movie frames: the one-byte-per-pixel panel format is hardware-compressed colour, written through `F3802000` (movie) or `F388E000` (live view) and expanded by the VPH reader at `F3442000`.

[End of a clip](<0001. video-playback.md#end-of-a-clip-the-stop-reply-contract-and-what-fails-after-it>) corrects attention `0x36` to DEC_FAIL (the AUD_STREAM name belongs to `0x35`), gives the D701 stop reply contract, and shows that natural end and early MENU both fail one step after a successful Stop, in codec operation `0x0D`. The failing event is the video decoder close: it returns -1 because the decoder has not completed its stop, whose acknowledgement the DSP writes at `+0x5C` of the completion ring. A [live check](<0001. video-playback.md#live-check-the-stop-acknowledgement-ends-the-clip-normally-and-movie-colour>) with that acknowledgement modelled ended the clip on the stock clip view with no System Error, in the private diagnostic build.

[Playback operation and caution calls](<0013. playback-operation-and-caution-calls.md>) lists the model calls for delete, protect, print marking, rotate, enlarge, slide show and movie playback, and how the stock raises caution dialogs (static, not run).

[Playback functions inside our gallery](<0014. playback-functions-inside-our-gallery.md>) records delete, protect, print marking, rotate and movie playback through hidden stock models, with our own screens on the panel: how the models answer, which requests they drop, and how each result is read from the card. Emulator only.
