// a5k_usbx_mac.swift — macOS front-end for the a5kusbx channel.
//
// On macOS the SIP-protected ptpcamerad holds the camera's PTP interface, so
// libusb can't claim it (a5k_usbx.py's PyusbCable fails with EACCES). This tool
// instead tunnels the a5kusbx protocol THROUGH macOS's own PTP connection, via
// ImageCaptureCore's requestSendPTPCommand, so no interface claim is needed.
//
// Wire protocol (mirrors packages/tools/scripts/a5k_usbx.py):
//   PTP op 0x9280 (SonyDiExtCmd_write), param [0xA5], data-out = A5KX request
//   PTP op 0x9281 (SonyDiExtCmd_read),  param [0xA5], data-in  = A5KX response
//   A5KX request : <u32 MAGIC><u16 op><u16 flags=0><u32 seq><u32 len><body>
//   A5KX response: <u32 MAGIC><u16 op><i16 status><u32 seq><u32 len><payload>
//
// Build: swiftc -O a5k_usbx_mac.swift -o a5k_usbx_mac \
//          -framework ImageCaptureCore -framework Foundation
// Usage: a5k_usbx_mac [-v] <probe|ping TEXT|info|status|auth> [--key FILE]

import Foundation
import ImageCaptureCore
import CryptoKit

// ---------------------------------------------------------------- constants
let EXT_CMD: UInt32 = 0xA5
let MAGIC:   UInt32 = 0x584B3541          // 'A5KX'
let OP_PING: UInt16 = 1, OP_READ: UInt16 = 2, OP_EXEC: UInt16 = 3, OP_INFO: UInt16 = 4
let OP_CHALLENGE: UInt16 = 5, OP_AUTH: UInt16 = 6, OP_STATUS: UInt16 = 7
let OP_LAUNCH: UInt16 = 8, OP_RESULT: UInt16 = 9, OP_PANEL: UInt16 = 10
let PANEL_ACTIONS = ["show", "menu", "up", "down", "left", "right", "center", "back"]
let PANEL_FRAME = "/android/a5k/remote-panel.ppm".data(using: .ascii)! + Data([0])
let ST_PENDING: Int16 = -115, ST_BUSY: Int16 = -16, ST_SLOWDOWN: Int16 = -11
let AUTH_TAG = "a5kusbx-auth-v2".data(using: .ascii)!
let PTP_RC_OK: UInt16 = 0x2001, PTP_RC_BUSY: UInt16 = 0x2019

var VERBOSE = false

// ---------------------------------------------------------------- helpers
func le<T: FixedWidthInteger>(_ v: T) -> Data { withUnsafeBytes(of: v.littleEndian) { Data($0) } }
func u16(_ b: [UInt8], _ o: Int) -> UInt16 { UInt16(b[o]) | (UInt16(b[o+1]) << 8) }
func u32(_ b: [UInt8], _ o: Int) -> UInt32 {
    UInt32(b[o]) | (UInt32(b[o+1]) << 8) | (UInt32(b[o+2]) << 16) | (UInt32(b[o+3]) << 24)
}
func hex(_ d: Data, _ max: Int = 48) -> String {
    let b = [UInt8](d.prefix(max)); return b.map { String(format: "%02x", $0) }.joined()
        + (d.count > max ? "… (\(d.count)B)" : "")
}
func die(_ m: String) -> Never { FileHandle.standardError.write((m + "\n").data(using: .utf8)!); exit(4) }

// ---------------------------------------------------------------- PTP via ICA
final class Runner: NSObject, ICDeviceBrowserDelegate, ICCameraDeviceDelegate {
    var cam: ICCameraDevice?
    var seq: UInt32 = 0
    var exitCode: Int32 = 0

    // one PTP command through ICA; returns (responseCode, dataPhase)
    func ptp(_ code: UInt16, _ params: [UInt32], _ outData: Data?) -> (UInt16, Data) {
        var cmd = Data()
        cmd.append(le(UInt32(12 + params.count * 4)))   // container length
        cmd.append(le(UInt16(1)))                        // type = command
        cmd.append(le(code))                             // op code
        cmd.append(le(UInt32(0)))                        // transaction id (ICA manages)
        for p in params { cmd.append(le(p)) }

        let sem = DispatchSemaphore(value: 0)
        var rc: UInt16 = 0
        var dataPhase = Data()
        DispatchQueue.main.async {
            self.cam!.requestSendPTPCommand(cmd, outData: outData) { responseData, ptpResponseData, error in
                if VERBOSE {
                    FileHandle.standardError.write(("  ptp 0x\(String(code,radix:16)) resp=[\(hex(responseData))] data=[\(hex(ptpResponseData))] err=\(String(describing: error))\n").data(using: .utf8)!)
                }
                if let e = error {
                    FileHandle.standardError.write(("ptp 0x\(String(code,radix:16)) error: \(e)\n").data(using: .utf8)!)
                }
                // Identify which buffer is the PTP response container (type==3) and
                // which is the data phase. Fall back to naming order if ambiguous.
                var respBuf = [UInt8](responseData)
                var dataBuf = [UInt8](ptpResponseData)
                func isResp(_ b: [UInt8]) -> Bool { b.count >= 8 && u16(b, 4) == 3 }
                if !isResp(respBuf) && isResp(dataBuf) { swap(&respBuf, &dataBuf) }
                if respBuf.count >= 8 && u16(respBuf, 4) == 3 {
                    rc = u16(respBuf, 6)
                } else if respBuf.count >= 2 {
                    rc = u16(respBuf, 0)                 // some builds hand back just the code
                }
                dataPhase = Data(dataBuf)
                sem.signal()
            }
        }
        sem.wait()
        return (rc, dataPhase)
    }

    // 0x9280 write request + 0x9281 read response (retry PTP BUSY)
    func extCommand(_ payload: Data) -> Data {
        var rc: UInt16 = 0
        for _ in 0..<200 { let r = ptp(0x9280, [EXT_CMD], payload); rc = r.0; if rc != PTP_RC_BUSY { break }; usleep(50_000) }
        if rc != PTP_RC_OK { die("0x9280 SonyDiExtCmd_write [0xA5] -> 0x\(String(rc, radix: 16))") }
        var data = Data()
        for _ in 0..<200 { let r = ptp(0x9281, [EXT_CMD], nil); rc = r.0; data = r.1; if rc != PTP_RC_BUSY { break }; usleep(50_000) }
        if rc != PTP_RC_OK { die("0x9281 SonyDiExtCmd_read [0xA5] -> 0x\(String(rc, radix: 16))") }
        return data
    }

    func roundTrip(_ op: UInt16, _ body: Data, expect: UInt32? = nil) -> (UInt32, Int16, Data) {
        seq += 1
        var req = Data()
        req.append(le(MAGIC)); req.append(le(op)); req.append(le(UInt16(0)))
        req.append(le(seq)); req.append(le(UInt32(body.count))); req.append(body)
        let resp = extCommand(req)
        let b = [UInt8](resp)
        if b.count < 16 { die("short response (\(b.count) bytes)") }
        let magic = u32(b, 0), rseq = u32(b, 8), ln = u32(b, 12)
        let status = Int16(bitPattern: u16(b, 6))
        if magic != MAGIC || (rseq != seq && rseq != expect) {
            die("bad response header magic=\(String(format: "%08x", magic)) seq=\(rseq)")
        }
        let end = min(b.count, 16 + Int(ln))
        return (seq, status, Data(b[16..<max(16, end)]))
    }

    func a5kx(_ op: UInt16, _ body: Data = Data(), wait: Double = 60) -> (Int16, Data) {
        let t0 = Date()
        var r = roundTrip(op, body)
        var n = 0
        while r.1 == ST_BUSY && n < 100 { usleep(200_000); r = roundTrip(op, body); n += 1 }
        while r.1 == ST_PENDING && Date().timeIntervalSince(t0) < wait {
            usleep(200_000)
            r = roundTrip(OP_RESULT, le(r.0), expect: r.0)
        }
        return (r.1, r.2)
    }

    func authenticate(_ key: Data) {
        var r = a5kx(OP_CHALLENGE)
        var n = 0
        while r.0 == ST_SLOWDOWN && n < 20 { usleep(500_000); r = a5kx(OP_CHALLENGE); n += 1 }
        if r.0 != 0 || r.1.count != 16 {
            die("CHALLENGE refused (status \(r.0)): \(String(decoding: r.1, as: UTF8.self))")
        }
        let mac = HMAC<SHA256>.authenticationCode(for: AUTH_TAG + r.1, using: SymmetricKey(data: key))
        let r2 = a5kx(OP_AUTH, Data(mac))
        print("AUTH status \(r2.0): \(String(decoding: r2.1, as: UTF8.self))")
        if r2.0 != 0 { die("authentication failed") }
    }

    // OP_PANEL action, then stream the PPM frame back over OP_READ.
    func downloadPanel(_ action: String) -> Data {
        guard let idx = PANEL_ACTIONS.firstIndex(of: action) else { die("unknown panel action: \(action)") }
        let r = a5kx(OP_PANEL, Data([UInt8(idx)]))
        if r.0 != 0 { die("PANEL \(action) refused (status \(r.0)): \(String(decoding: r.1, as: UTF8.self))") }
        var frame = Data()
        let limit: UInt32 = 0xFFF0
        while frame.count < 2 * 1024 * 1024 {
            var body = Data(); body.append(le(UInt32(frame.count))); body.append(le(limit)); body.append(PANEL_FRAME)
            let rr = a5kx(OP_READ, body)
            if rr.0 != 0 { die("PANEL frame read failed (status \(rr.0)): \(String(decoding: rr.1, as: UTF8.self))") }
            frame.append(rr.1)
            if rr.1.count < Int(limit) { break }
        }
        let b = [UInt8](frame.prefix(32))
        if b.count < 2 || b[0] != 0x50 || b[1] != 0x36 {   // "P6"
            FileHandle.standardError.write("warning: frame is not a P6 PPM\n".data(using: .utf8)!)
        }
        return frame
    }

    // ------------------------------------------------------------ command dispatch
    func run(_ cam: ICCameraDevice) {
        let args = Array(CommandLine.arguments.dropFirst()).filter { $0 != "-v" }
        var keyPath: String?
        if let i = args.firstIndex(of: "--key"), i + 1 < args.count { keyPath = args[i + 1] }
        let positional = args.filter { $0 != "--key" && $0 != keyPath }
        let cmd = positional.first ?? "probe"

        func loadKey() -> Data {
            guard let p = keyPath, let raw = try? Data(contentsOf: URL(fileURLWithPath: p)) else {
                die("\(cmd) needs --key FILE (the secret in A5K/USBX.KEY)")
            }
            var k = raw
            while let last = k.last, last == 0x0a || last == 0x0d { k.removeLast() }
            if k.count < 16 || k.count > 64 { die("key file \(p): need 16..64 bytes, got \(k.count)") }
            return k
        }

        switch cmd {
        case "probe":
            let r = ptp(0x1001, [], nil)                 // GetDeviceInfo
            let d = r.1
            let hasExt = d.range(of: le(UInt16(0x9280))) != nil && d.range(of: le(UInt16(0x9281))) != nil
            print("GetDeviceInfo -> 0x\(String(r.0, radix: 16)), \(d.count) bytes; vendor ops 0x9280/0x9281 present: \(hasExt)")
        case "ping":
            let text = (positional.count > 1 ? positional[1] : "hello").data(using: .utf8)!
            let r = a5kx(OP_PING, text)
            print("PING status \(r.0): \(String(decoding: r.1, as: UTF8.self))")
        case "info":
            let r = a5kx(OP_INFO)
            print("INFO status \(r.0): \(String(decoding: r.1, as: UTF8.self))")
        case "auth":
            authenticate(loadKey())
        case "status":
            authenticate(loadKey())
            let r = a5kx(OP_STATUS)
            print("STATUS status \(r.0):")
            FileHandle.standardOutput.write(r.1)
        case "launch":
            var parts = "emunand,ui"
            if let i = args.firstIndex(of: "--parts"), i + 1 < args.count { parts = args[i + 1] }
            let r = a5kx(OP_LAUNCH, parts.data(using: .utf8)!)
            print("LAUNCH status \(r.0): \(String(decoding: r.1, as: UTF8.self))")
        case "panel":
            authenticate(loadKey())
            guard positional.count >= 3 else { die("usage: panel ACTION OUTFILE") }
            let frame = downloadPanel(positional[1])
            try? frame.write(to: URL(fileURLWithPath: positional[2]))
            print("PANEL \(positional[1]) -> \(positional[2]) (\(frame.count) bytes)")
        case "panel-walk":
            authenticate(loadKey())
            guard positional.count >= 3 else { die("usage: panel-walk DIR ACTION...") }
            let dir = positional[1]
            try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
            for (i, act) in positional[2...].enumerated() {
                let frame = downloadPanel(act)
                let p = "\(dir)/\(String(format: "%02d", i))-\(act).ppm"
                try? frame.write(to: URL(fileURLWithPath: p))
                print("  \(p) (\(frame.count) bytes)")
            }
        default:
            die("unknown command: \(cmd)")
        }
    }

    // ------------------------------------------------------------ ICA delegate
    func deviceBrowser(_ browser: ICDeviceBrowser, didAdd device: ICDevice, moreComing: Bool) {
        guard cam == nil, let c = device as? ICCameraDevice else { return }
        let name = c.name ?? "?"
        FileHandle.standardError.write(("found camera: \(name)\n").data(using: .utf8)!)
        cam = c
        c.delegate = self
        DispatchQueue.global().async {
            let sem = DispatchSemaphore(value: 0)
            var openErr: Error?
            DispatchQueue.main.async {
                c.requestOpenSession(options: [:]) { err in openErr = err; sem.signal() }
            }
            sem.wait()
            if let e = openErr { self.exitCode = 3; die("open session failed: \(e)") }
            self.run(c)
            let s2 = DispatchSemaphore(value: 0)
            DispatchQueue.main.async { c.requestCloseSession(options: [:]) { _ in s2.signal() } }
            _ = s2.wait(timeout: .now() + 5)
            CFRunLoopStop(CFRunLoopGetMain())
        }
    }

    // required no-op delegate methods
    func deviceBrowser(_ browser: ICDeviceBrowser, didRemove device: ICDevice, moreGoing: Bool) {}
    func didRemove(_ device: ICDevice) {}
    func device(_ device: ICDevice, didOpenSessionWithError error: Error?) {}
    func device(_ device: ICDevice, didCloseSessionWithError error: Error?) {}
    func deviceDidBecomeReady(_ device: ICDevice) {}
    func cameraDevice(_ camera: ICCameraDevice, didAdd items: [ICCameraItem]) {}
    func cameraDevice(_ camera: ICCameraDevice, didRemove items: [ICCameraItem]) {}
    func cameraDeviceDidChangeCapability(_ camera: ICCameraDevice) {}
    func cameraDevice(_ camera: ICCameraDevice, didReceiveThumbnail thumbnail: CGImage?, for item: ICCameraItem, error: Error?) {}
    func cameraDevice(_ camera: ICCameraDevice, didReceiveMetadata metadata: [AnyHashable: Any]?, for item: ICCameraItem, error: Error?) {}
    func cameraDevice(_ camera: ICCameraDevice, didRenameItems items: [ICCameraItem]) {}
    func cameraDeviceDidEnableAccessRestriction(_ device: ICDevice) {}
    func cameraDeviceDidRemoveAccessRestriction(_ device: ICDevice) {}
    func cameraDevice(_ camera: ICCameraDevice, didReceivePTPEvent eventData: Data) {}
    func deviceDidBecomeReady(withCompleteContentCatalog device: ICCameraDevice) {}
    func device(_ device: ICDevice, didEncounterError error: Error?) {}
}

// ---------------------------------------------------------------- main
VERBOSE = CommandLine.arguments.contains("-v")
let runner = Runner()
let browser = ICDeviceBrowser()
browser.delegate = runner
browser.browsedDeviceTypeMask = ICDeviceTypeMask(rawValue:
    ICDeviceTypeMask.camera.rawValue | ICDeviceLocationTypeMask.local.rawValue)!
browser.start()

DispatchQueue.global().asyncAfter(deadline: .now() + 90) {
    FileHandle.standardError.write("timeout: no camera / no response in 90 s\n".data(using: .utf8)!)
    exit(2)
}
CFRunLoopRun()
exit(runner.exitCode)
