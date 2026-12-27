// a5000 in-process engine glue (route (b), TRACKB_INPROCESS.md §10-§18).
//
// This header is the ONLY place that knows im.elf internals: the per-boot load
// bases of libObj.so / viewUnified2.so (resolved live from /proc/self/maps) and
// the fixed vaddr offsets of the stock in-process APIs we reuse. Every function
// is Thumb (libObj/viewUnified2 FUNC symbols have LSB=1), so a resolved call
// target is (base + vaddr) | 1.
//
// All addresses are empirically proven in the emulator (see the cited sections);
// this file re-derives nothing. No platform header leaks into uicore core.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <sys/mman.h>
#include <new>
#include "uicore/log.h"   // uicore::logf (SdcomClient diagnostics)

namespace a5kinproc {

// ---- fixed vaddr offsets (Thumb) -----------------------------------------
// libObj.so
enum {
    OFF_getModelInfo       = 0x39485C,  // §13.1 viewManagerIf::getModelInfo (global singleton)
    OFF_requestModelExecute= 0x3948E0,  // §13.1 viewManagerIf::requestModelExecute (global singleton)
    OFF_ParamList_ctor     = 0x70912E,  // §13.2 ParamList::ParamList (8 B object)
    OFF_ParamList_dtor     = 0x7091F8,
    OFF_ParamList_add      = 0x7095D6,  // ParamList::add(id, ParamBase*)
    OFF_NumberList_get     = 0x38CC3C,  // PrmNumberList::GET(list, id)
    OFF_NumberList_number  = 0x38CC5A,
    OFF_NumberList_length  = 0x38CC68,
    OFF_drawGate_66D442    = 0x66D442   // §14.3 hook 2b: dirty-count test -> return 0 suppresses stock draw
};
// libObj.so -- Rigel WindowClient + ws_hal (di_hal.cpp) in-process backend
// (display_rigel.cpp). All Thumb FUNCs -> call target = (libObj + off) | 1.
// Pinned from re/ida/libObj.so.c (markers "// ---- <addr> sub_X"); every entry
// cross-checked against the rigel.cpp / WindowClient.cpp / di_hal.cpp asserts.
// See display_rigel.cpp's header for the (important) in-proc feasibility finding.
enum {
    // ---- Rigel client (rigel.cpp / WindowClient.cpp) ----
    OFF_rglCreateWindow    = 0x67796C,  // (factory, name, w, h, a5, a6, nbuf:u8) -> WindowClient* (rigel.cpp:42/43)
    OFF_rglCreateWindow2   = 0x6778CC,  // (..., nbuf:u8, mode:int) via createNativeWindow2 (rigel.cpp:68/69)
    OFF_createWindowClient = 0x6780AC,  // WindowClientFactory::createWindowClient() -> op new(0x1C)+ctor
    OFF_WC_createNativeWin = 0x678358,  // WindowClient::createNativeWindow(this,factory,name,w,h,a5,a6,nbuf)
    OFF_WC_showWindow      = 0x677F3C,  // (client, status) : msg+8=status, sendMessage(1)
    OFF_WC_post            = 0x678120,  // (client, frontIdx) : dirty/front, sendMessage(6)
    OFF_WC_hideWindow      = 0x6781F0,  // (client, 0) : sendMessage(2)
    OFF_WC_destroyWindow   = 0x678290,  // (client) : sendMessage(32) + dtor
    // ---- ws_hal (di_hal.cpp) : server's OWN buffer HAL, statically in libObj ----
    OFF_hal_create         = 0x6D287C,  // hal_create() -> 0 ok (server already called it at GraphicsServer::Init)
    OFF_ws_hal_alloc       = 0x6D2AB4,  // (w,h,fmt,usage, WSImageBuffer* out[5], uint* out2) -> 0 ok
    OFF_ws_hal_lock        = 0x6D2D44,  // (buf, 256, 0, 0, w, h, void** outptr) -> 0 ok
    OFF_ws_hal_unlock      = 0x6D2DD4,  // (buf) -> 0 ok
    OFF_ws_hal_free        = 0x6D2C50,  // (buf)
    // ---- dmpNative FbContainer -> av-cam VDF OSD pin (the stock GPU/VDF present
    // path: GPU renders FbContainer buffer -> gen_struct_for_update builds a
    // 32-byte update_osd_record (buffer phys at rec+16) -> vdf_if_port_send_update
    // hands it to av-cam VDF, which DMAs it out as the panel OSD plane, AIF ch53.
    // Reusing this is the "present via VDF" path -- no new Rigel window needed).
    OFF_fbContainer_get    = 0x5DB1F4,  // dmpNative::FbContainer singleton getter -> FbContainer* (dword_EEEE00)
    OFF_fb_gen_update_rec  = 0x5DD190,  // gen_struct_for_update(ELEMENT=container+88, rec[32], int* n) ; rec+16=elem+104 phys, rec+12=bpp, rec+28=bmp
    OFF_vdf_send_update    = 0x5DC3D4,  // vdf_if_port_send_update(update_osd_record* recs, int count) -- RAW (no ack accounting)
    // ---- the GENERAL stock OSD present path (sub_5DD33C): for panel element
    // (container+88) and line element (container+200), gen_struct_for_update ->
    // UpdateManager::send (sub_5DCC1C, with the MSGID_PIN_SEND_COMP ack path, so
    // SAFER than raw vdf_if_port_send_update). This is how the stock UI actually
    // presents the GPU-composited OSD. We reuse it from FbcDisplay.
    OFF_fbc_mgr_get        = 0x5D695C,  // UpdateManager singleton getter -> mgr* (dword_EEE9E0)
    OFF_fbc_mgr_send       = 0x5DCC1C,  // UpdateManager::send(mgr, update_osd_record recs[], int count) ; count clamped to 2
    // Path A (display_rigel.cpp VdfDisplay): set UpdateManager +100 (mgr[25]) = 1 to
    // DISABLE the stock present ping-pong, so sub_5DCAB4's change-gate early-outs and
    // the stock never submits the panel OSD record (present_pipeline_full.md §2.2).
    // We drive vdf_if_port_send_update ourselves at render rate instead. Reversible
    // (save/restore the word on shutdown).
    UPDATEMGR_PRESENT_DISABLE_WORD = 100,
    // Force-submit-once flag (mgr[24]=+96): sub_5DCAB4's change-gate returns "submit"
    // when this is 1 (then clears it to 0), BEFORE the record +28 content compare. The
    // stock resend path (sub_5DD2E4 -> sub_5DC928) sets it the same way, so writing it
    // from our worker is stock-sanctioned (a plain dword flag). DOCUMENTED FINDING, NOT
    // USED: emulator 2026-11-19 showed the stock OSD walk fires only ~1/s when our draw
    // is suppressed, so poking this did NOT raise the submit rate ("Case B"). Full-rate
    // present instead comes from the continuous ch53 scanout of our single latched buffer
    // (display_rigel.cpp single-buffer in-place) -- no per-frame submit needed. Kept here
    // only as the RE record; a real-device session could retest if its GLES commit rate
    // is higher.
    UPDATEMGR_FORCE_SUBMIT_WORD = 96,
    OFF_fbc_elem_isdirty   = 0x5DCD80,  // bool element_has_update(element) ; stock flush gates gen on this
    FBC_ELEM_PANEL         = 88,        // container + 88 = panel OSD element (ch53)
    FBC_ELEM_PHYS          = 104,       // element + 104 = GPU-composited OSD buffer PHYSICAL addr (= rec+16)
    // ---- stock "[SenserIf]" OSD submit sub_5D99D0 decomposed (the exact, proven
    // recipe to push a 16bpp 640x480 buffer to the panel OSD plane via VDF):
    //   BMP_CreateFromPhys(640,480,fmt=2,yuv=0, phys, stride=640, &dest, &bmpOut,0,0)
    //   record{ dest[+0..15], flags=0x103(+16), addr=phys(+20), 4(+24), bmpOut(+28) }
    //   vdf_if_port_send_update(record, 1);  BMP_Release(bmpOut)
    // phys comes from the libObj global dword_EEED1C (stock OSD work buffer, 16bpp).
    OFF_BMP_CreateFromPhys = 0x589A00,  // (w16,h16,fmt,yuv,phys,stride16,&dest64,&bmpOut,0,0) -> 0 ok
    OFF_BMP_Release        = 0x589E18,  // (bmpHandle) -> 0 ok
    OFF_BMP_fmt2Bpp        = 0x589F48,  // BMP_PixelFormatToBytesPerPixel(fmt,&out)
    OFF_g_osdBufPhys       = 0xEEED1C,  // dword_EEED1C: stock OSD work buffer PHYSICAL address (global)
    // ---- own-buffer path: utilGetMemory allocates the stock "grm_sens_work" MA
    // buffer (640x480x16bpp) and stores its PHYSICAL addr in dword_EEED1C. Its a1
    // is unused (body: s[0]="grm_sens_work"; s[1]=a2=type; MA_CreateSpace ->
    // MA_Alloc -> MA_LogicalToPhysical(&dword_EEED1C)). Calling it ourselves binds
    // the buffer regardless of whether the SenserIf start path ran, so the
    // sub_5D99D0 VDF present works boot-state-independently (no reliance on an
    // unbound stock buffer). asserts on MA error -> we gate the call.
    OFF_utilGetMemory      = 0x5D9AEC,  // dmpNative::SenserCommunicatorBase::utilGetMemory(ignored, type) -> sets dword_EEED1C
    OFF_g_osdAllocFlag     = 0xEEED20,  // byte_EEED20: 1 after utilGetMemory succeeded
    // utilFreeMemory(): frees the "grm_sens_work" MA space (dword_EEED24/28) and clears byte_EEED20.
    // The stock Senser handlers call it before they bind the buffer again (sub_5D9EC8 / sub_5D9F50).
    // docs/RE/menu/0013 s3: while the buffer is bound, the Wi-Fi apps' image-DB check never ends.
    OFF_utilFreeMemory     = 0x5D9BF4,
    GRM_SENS_WORK_TYPE     = 268054     // the 'type' arg the stock passes (0x41716) -> 640x480x16bpp grm_sens_work
    ,
    // ---- MA (GRM memory-allocator) API, used for our OWN OSD plane (docs/RE/boot/0029 s5) ----
    // MA_CreateSpace(desc{name, unit_type, 0,0,0}, &space); MA_Alloc(space, 0, 0, &handle, -1, 0);
    // MA_LogicalToPhysical(space, handle, &phys); MA_Free(space, handle). Same calls utilGetMemory /
    // utilFreeMemory make; the stock screen table (libObj unk_E81864) creates its OSD planes with a NULL
    // name and unit_type 0x4092E. DMM serves that type from pool 0x0003 in fixed 0x96000 (640x480x2)
    // slots: 6 slots, 2 used by the stock OSD double buffer in shooting (emulator /proc/udm, 0029 s5).
    OFF_MA_CreateSpace     = 0x5E7274,
    OFF_MA_Alloc           = 0x5E7384,
    OFF_MA_Free            = 0x5E73B2,
    OFF_MA_LogicalToPhys   = 0x5E745C,
    OFF_MA_DeleteSpace     = 0x5E734C,   // (int param[3] = {0, -1, 0}, space)
    OSD_PLANE_UNIT_TYPE    = 0x4092E
};
// viewUnified2.so
enum {
    OFF_ParamList_get      = 0x0EA4B0,  // §16.2 ParamList::get(list, id) -> ParamBase*; value at +12
    OFF_BoolParam_get      = 0x0EA5A4,  // PrmBool::GET(list, id), byte value at +12
    OFF_IntParam_ctor      = 0x0EA468,  // §16.1 IntParam ctor(obj, value)
    OFF_CVPDM_guard        = 0x47FFF4,  // §18.1 CmnViewProcessDataMgr _cxa_guard
    OFF_CVPDM_obj          = 0x47FFF8,  // §18.1 CmnViewProcessDataMgr global singleton
    CVPDM_RD_VOFF          = 12,        // vtable[3]: read (m(obj,1,&out))
    CVPDM_WR_VOFF          = 56         // vtable[14]: write (m(obj,1,val))
};

// ---- OSD scanout (AIF ch53, §10.1) ---------------------------------------
static const unsigned long OSD_PHYS   = 0x8f758000UL; // double buffer base
static const unsigned      OSD_STRIDE = 0x500;        // 1280 bytes/line (640px * 2B)
static const unsigned      OSD_LINES  = 480;
static const unsigned      OSD_FB_BYTES = OSD_STRIDE * OSD_LINES; // 0x96000; buffers are back-to-back
static const unsigned      OSD_NBUF   = 2;
static const unsigned long AIF_PHYS   = 0xF3440000UL;
static const unsigned      AIF_OSD_ON = 0x144;        // bit1 = panel OSD on
static const unsigned      OSD_ON_BIT = 0x2;

// ---- base resolution ------------------------------------------------------
// Lowest r-xp mapping start of `name` in this process. Per-boot (ASLR-ish).
inline unsigned long find_base(const char *name, unsigned long *endOut = 0) {
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return 0;
    static pthread_mutex_t mapsLock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mapsLock);
    static char buf[1 << 20];
    int off = 0, r;
    while (off < (int)sizeof buf - 1 && (r = read(fd, buf + off, sizeof buf - 1 - off)) > 0) off += r;
    close(fd);
    if (off <= 0) {
        pthread_mutex_unlock(&mapsLock);
        return 0;
    }
    buf[off] = 0;
    unsigned long base = 0, end = 0;
    for (char *p = buf; p; ) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        if (strstr(p, name)) {
            if (strstr(p, "r-xp")) { unsigned long s = strtoul(p, 0, 16); if (!base || s < base) base = s; }
            char *d = strchr(p, '-'); unsigned long e = d ? strtoul(d + 1, 0, 16) : 0; if (e > end) end = e;
        }
        if (!nl) break;
        p = nl + 1;
    }
    if (endOut) *endOut = end;
    pthread_mutex_unlock(&mapsLock);
    return base;
}

// ---- Engine: resolved handles + typed trampolines -------------------------
class Engine {
    // A synchronous output list owns native allocations even when the read fails.
    class ModelOutputList {
    public:
        explicit ModelOutputList(unsigned long libObj) : libObj_(libObj) {
            ((Lifetime)((libObj_ + OFF_ParamList_ctor) | 1))(storage_);
        }

        ~ModelOutputList() {
            ((Lifetime)((libObj_ + OFF_ParamList_dtor) | 1))(storage_);
        }

        void *data() { return storage_; }

    private:
        typedef void (*Lifetime)(void *);
        unsigned long libObj_;
        uint32_t storage_[2];

        ModelOutputList(const ModelOutputList &);
        ModelOutputList &operator=(const ModelOutputList &);
    };

    // The native lists own their parameters for the duration of a synchronous query.
    class NumberModelQuery {
    public:
        NumberModelQuery(unsigned long libObj, unsigned long vu, const char *model,
                         unsigned long selector, unsigned long inputId, int input)
            : destroy_(0), ready_(false) {
            void *param = ::operator new(0x10, std::nothrow);
            if (!param) return;
            typedef void (*ip_ctor)(void *, int);
            typedef void (*pl_add)(void *, unsigned long, void *);
            typedef int (*gmi)(const char *, unsigned long, void *, void *, void *);
            pl_lifetime construct = (pl_lifetime)((libObj + OFF_ParamList_ctor) | 1);
            destroy_ = (pl_lifetime)((libObj + OFF_ParamList_dtor) | 1);
            ip_ctor intParam = (ip_ctor)((vu + OFF_IntParam_ctor) | 1);
            pl_add add = (pl_add)((libObj + OFF_ParamList_add) | 1);
            gmi query = (gmi)((libObj + OFF_getModelInfo) | 1);
            construct(in_);
            construct(out_);
            intParam(param, input);
            add(in_, inputId, param);
            ready_ = query(model, selector, out_, in_, 0) != 0;
        }

        ~NumberModelQuery() {
            if (!destroy_) return;
            destroy_(out_);
            destroy_(in_);
        }

        const void *output() const { return ready_ ? out_ : 0; }

    private:
        typedef void (*pl_lifetime)(void *);
        pl_lifetime destroy_;
        bool ready_;
        uint32_t in_[2], out_[2];

        NumberModelQuery(const NumberModelQuery &);
        NumberModelQuery &operator=(const NumberModelQuery &);
    };

public:
    Engine() : libObj_(0), vu_(0), vuEnd_(0), ok_(false),
               gatePatched_(false), gateTarget_(0) {}

    bool resolve() {
        libObj_ = find_base("libObj.so");
        vu_     = find_base("viewUnified2.so", &vuEnd_);
        ok_ = libObj_ && vu_;
        return ok_;
    }
    bool ok() const { return ok_; }
    unsigned long libObj() const { return libObj_; }
    unsigned long vu() const { return vu_; }

    // ---- READ (§13/§16) ---------------------------------------------------
    // getModelInfo("model/<name>", selector, out) then ParamList::get(out,id)->+12.
    // selector is a small int group number (§16.2). Returns false if unread.
    bool readModelParam(const char *model, unsigned long selector,
                        unsigned int paramId, int *valOut) {
        int value = 0;
        if (!readModelParams(model, selector, &paramId, &value, 1)) return false;
        if (valOut) *valOut = value;
        return true;
    }

    // The model answers this selector without the parameter. Stock getters do not check for that.
    bool modelLacks(const char *model, unsigned long selector, unsigned paramId) {
        if (!ok_) return false;
        ModelOutputList list(libObj_);
        typedef int (*ReadModel)(const char *, unsigned long, void *, void *, void *);
        return ((ReadModel)((libObj_ + OFF_getModelInfo) | 1))(model, selector, list.data(), 0, 0) != 0 &&
               !modelParam(list.data(), OFF_ParamList_get, paramId);
    }

    // Read one selector snapshot. Preserve the caller's defaults for absent parameters.
    int readModelParams(const char *model, unsigned long selector,
                        const unsigned int *paramIds, int *values, int count) {
        if (!ok_) return 0;
        typedef int (*ReadModel)(const char *, unsigned long, void *, void *, void *);
        ReadModel read = (ReadModel)((libObj_ + OFF_getModelInfo) | 1);
        ModelOutputList list(libObj_);
        if (read(model, selector, list.data(), 0, 0) == 0) return 0;
        int found = 0;
        for (int i = 0; i < count; ++i) {
            const char *p = modelParam(list.data(), OFF_ParamList_get, paramIds[i]);
            if (!p) continue;
            values[i] = *reinterpret_cast<const int *>(p + 12);
            ++found;
        }
        return found;
    }

    // ---- 2-STEP READ: getModelInfo WITH an input ParamList ------------------
    // Some model params are only answered when the request carries an INPUT
    // ParamList {inParamId = inValue} (the stock getters build one on the stack
    // and getModelInfo fills the matching output param). Proven uses (viewUnified2):
    //   * battery %  : model/POWER sel 1, in {0x107 = (model/POWER sel 0, 0x105)},
    //                  out 0x10C (ACT_IconBattery sub_27D934 @0x27D934).
    //   * WB coltemp : @M00B sel 21, in {0x14D = mode}, out 0x150/0x14F.
    // Both lists and the input parameter are released after the synchronous query.
    bool readModelParamIn(const char *model, unsigned long selector,
                          unsigned int inParamId, int inValue,
                          unsigned int outParamId, int *valOut, bool boolean = false) {
        if (!ok_ || !model) return false;
        NumberModelQuery query(libObj_, vu_, model, selector, inParamId, inValue);
        const void *out = query.output();
        if (!out) return false;
        const char *p = modelParam(out, boolean ? OFF_BoolParam_get : OFF_ParamList_get, outParamId);
        if (!p) return false;
        if (valOut) *valOut = boolean ? p[12] != 0 : *reinterpret_cast<const int *>(p + 12);
        return true;
    }

    bool readModelBoolIn(const char *model, unsigned long selector,
                         unsigned int inParamId, int inValue,
                         unsigned int outParamId, bool *valOut) {
        int value = 0;
        if (!readModelParamIn(model, selector, inParamId, inValue, outParamId, &value, true)) return false;
        if (valOut) *valOut = value != 0;
        return true;
    }

    // A typed Boolean output of a query without an input list (the stock PrmBool getter).
    bool readModelBool(const char *model, unsigned long selector, unsigned int paramId, bool *valOut) {
        if (!ok_ || !model) return false;
        typedef int (*ReadModel)(const char *, unsigned long, void *, void *, void *);
        ReadModel read = (ReadModel)((libObj_ + OFF_getModelInfo) | 1);
        ModelOutputList list(libObj_);
        if (read(model, selector, list.data(), 0, 0) == 0) return false;
        const char *p = modelParam(list.data(), OFF_BoolParam_get, paramId);
        if (!p) return false;
        if (valOut) *valOut = p[12] != 0;
        return true;
    }

    // One query with a numeric input, read as typed Booleans (absent = 0). False when the query fails.
    bool readModelBoolsIn(const char *model, unsigned long selector, unsigned long inputId, int input,
                          const unsigned int *ids, int *values, int count) {
        if (!ok_) return false;
        NumberModelQuery query(libObj_, vu_, model, selector, inputId, input);
        const void *out = query.output();
        if (!out) return false;
        for (int i = 0; i < count; ++i) {
            const char *p = modelParam(out, OFF_BoolParam_get, ids[i]);
            values[i] = p && p[12] != 0;
        }
        return true;
    }

    // One flag of a stock caution list; -1 when the caution is not in state 200 or has no list.
    int cautionFlag(int caution, unsigned int bit) {
        if (!ok_) return -1;
        NumberModelQuery query(libObj_, vu_, "@M096", 2, 0x101, caution);
        const void *out = query.output();
        if (!out) return -1;
        const char *state = modelParam(out, OFF_ParamList_get, 0x103);
        if (!state || *reinterpret_cast<const int *>(state + 12) != 200) return -1;
        typedef void *(*pl_get)(const void *, unsigned long);
        typedef unsigned int (*list_length)(void *);
        typedef unsigned int (*list_number)(void *, unsigned int);
        void *flags = ((pl_get)((libObj_ + OFF_NumberList_get) | 1))(out, 0x104);
        if (!flags) return -1;
        if (bit / 32 >= ((list_length)((libObj_ + OFF_NumberList_length) | 1))(flags)) return 0;
        return (((list_number)((libObj_ + OFF_NumberList_number) | 1))(flags, bit / 32) >> (bit % 32)) & 1;
    }

    // Stock caution queries return an active state and a list of flag words.
    bool hasCautionFlags(int caution, unsigned int word, unsigned int mask) {
        if (!ok_) return false;
        NumberModelQuery query(libObj_, vu_, "@M096", 2, 0x101, caution);
        const void *out = query.output();
        if (!out) return false;
        const char *state = modelParam(out, OFF_ParamList_get, 0x103);
        if (!state || *reinterpret_cast<const int *>(state + 12) != 200) return false;
        typedef void *(*pl_get)(const void *, unsigned long);
        typedef unsigned int (*list_length)(void *);
        typedef unsigned int (*list_number)(void *, unsigned int);
        pl_get numberList = (pl_get)((libObj_ + OFF_NumberList_get) | 1);
        list_length length = (list_length)((libObj_ + OFF_NumberList_length) | 1);
        list_number number = (list_number)((libObj_ + OFF_NumberList_number) | 1);
        void *flags = numberList(out, 0x104);
        return flags && word < length(flags) && (number(flags, word) & mask);
    }

    // The stock widget requests one medium and requires all three states and six flags.
    bool hasImageDatabaseError(int medium) {
        if (!ok_) return false;
        NumberModelQuery query(libObj_, vu_, "@M00A", 85, 0x12000001, medium);
        const void *out = query.output();
        if (!out) return false;
        bool error = false;
        for (unsigned int id = 0x4B; id <= 0x4D; ++id) {
            const char *state = modelParam(out, OFF_ParamList_get, id);
            if (!state) return false;
            error |= *reinterpret_cast<const int *>(state + 12) == 2;
        }
        for (unsigned int id = 0x5A; id <= 0x5F; ++id) {
            const char *flag = modelParam(out, OFF_BoolParam_get, id);
            if (!flag) return false;
            error |= flag[12] != 0;
        }
        return error;
    }

    // ---- SET one int param through the stock enqueue path (§15.B/§16.1) -----
    // requestModelExecute("model/<name>", cmd, ParamList{ paramId = value }). Same ABI as the proven
    // set2_so.c: ParamList(8B) + IntParam(0x10B) + add + requestModelExecute (enqueue; the appFw pump
    // applies it on its own thread; the event owns the list, so it is NOT freed). Guarded: refuses if
    // the bases are unresolved. Returns the call's ret (0 = enqueued, as in §16.1), -1 = refused.
    int modelSet1(const char *model, unsigned long cmd, unsigned int paramId, int value) {
        if (!ok_ || !model) return -1;
        typedef void *(*pl_ctor)(void *);
        typedef void *(*ip_ctor)(void *, int);
        typedef void  (*pl_add)(void *, unsigned long, void *);
        typedef int   (*req_fn)(const char *, unsigned long, void *);
        pl_ctor ctor = (pl_ctor)((libObj_ + OFF_ParamList_ctor) | 1);
        pl_add  add  = (pl_add) ((libObj_ + OFF_ParamList_add)  | 1);
        ip_ctor ipc  = (ip_ctor)((vu_     + OFF_IntParam_ctor)  | 1);
        req_fn  req  = (req_fn) ((libObj_ + OFF_requestModelExecute) | 1);
        void *list = malloc(8);  if (!list) return -1;
        void *p    = malloc(0x10); if (!p) return -1;
        ctor(list);
        ipc(p, value);
        add(list, paramId, p);
        return req(model, cmd, list);
    }

    // The same enqueue with any number of int params: pairs = id, value, id, value, ...
    enum : unsigned long { OFF_BoolParam_ctor = 0x2DBC55, OFF_PointParam_ctor = 0x142D09 };   // thumb
    enum { AS_BOOL = 0x40000000 };                       // or-ed into an id: the model wants a PrmBool
    int modelSetN(const char *model, unsigned long cmd, const int *pairs, int count) {
        if (!ok_ || !model) return -1;
        typedef void *(*pl_ctor)(void *);
        typedef void *(*ip_ctor)(void *, int);
        typedef void  (*pl_add)(void *, unsigned long, void *);
        typedef int   (*req_fn)(const char *, unsigned long, void *);
        void *list = malloc(8);
        if (!list) return -1;
        ((pl_ctor)((libObj_ + OFF_ParamList_ctor) | 1))(list);
        for (int i = 0; i < count; ++i) {
            void *p = malloc(0x10);
            if (!p) return -1;
            const bool flag = (pairs[2 * i] & AS_BOOL) != 0;
            ((ip_ctor)(flag ? libObj_ + OFF_BoolParam_ctor : (vu_ + OFF_IntParam_ctor) | 1))(p, pairs[2 * i + 1]);
            ((pl_add)((libObj_ + OFF_ParamList_add) | 1))(list, pairs[2 * i] & ~AS_BOOL, p);
        }
        return ((req_fn)((libObj_ + OFF_requestModelExecute) | 1))(model, cmd, list);
    }

    // Lock-on AF target on the live view (focus/0004 s14): @M00B cmd 0xB {0x1CC = 0, 0x10E = point}.
    int lockOnTarget(int x, int y) {
        if (!ok_) return -1;
        typedef void *(*pl_ctor)(void *);
        typedef void *(*ip_ctor)(void *, int);
        typedef void *(*pt_ctor)(void *, int, int);
        typedef void  (*pl_add)(void *, unsigned long, void *);
        typedef int   (*req_fn)(const char *, unsigned long, void *);
        void *list = malloc(8), *kind = malloc(0x10), *point = malloc(0x14);
        if (!list || !kind || !point) return -1;
        ((pl_ctor)((libObj_ + OFF_ParamList_ctor) | 1))(list);
        ((ip_ctor)((vu_ + OFF_IntParam_ctor) | 1))(kind, 0);
        ((pt_ctor)(vu_ + OFF_PointParam_ctor))(point, x, y);
        ((pl_add)((libObj_ + OFF_ParamList_add) | 1))(list, 0x1CC, kind);
        ((pl_add)((libObj_ + OFF_ParamList_add) | 1))(list, 0x10E, point);
        return ((req_fn)((libObj_ + OFF_requestModelExecute) | 1))("@M00B", 0xB, list);
    }

    // WrapperSoftSkinEffect::setSoftSkinEffect. The group setter leaves the level of Off behind (menu/0019).
    bool softSkin(int level) {
        enum { SK_ctor = 0x22475D, SK_dtor = 0x224725, SK_set = 0x224919 };
        if (!ok_ || !cvpdmConstructed() || level < 0 || level > 3) return false;
        void *view = ((void **)(vu_ + OFF_CVPDM_obj))[1];
        if (!view) return false;
        typedef void *(*life)(void *);
        typedef int (*set_fn)(void *, void *, int);
        long wrapper[16] = {};
        ((life)(vu_ + SK_ctor))(wrapper);
        const int r = ((set_fn)(vu_ + SK_set))(wrapper, view, level ? level + 2 : 1);
        ((life)(vu_ + SK_dtor))(wrapper);
        return (signed char)r == 0;
    }

    // CmnViewMgrAfAdj: the stock table of AF micro adjustments, 30 lens ids and amounts in Backup (menu/0022).
    enum AfAdjCall : unsigned long { AFA_RESET = 0x182856, AFA_SET = 0x182890, AFA_GET = 0x18296A, AFA_COUNT = 0x1829B0, AFA_KNOWN = 0x1829E2,
                                     AFA_VALID = 0x182A16 };
    int afAdjTable(AfAdjCall call, unsigned lens = 0, int amount = 0) {
        enum { AFA_ctor = 0x182718, AFA_dtor = 0x182850 };
        if (!ok_) return -1;
        typedef void (*life)(void *);
        typedef int (*fn)(void *, unsigned, int);
        long table[0x100 / 4] = {};                          // the object has 0xF4 bytes
        ((life)((vu_ + AFA_ctor) | 1))(table);
        const int r = ((fn)((vu_ + call) | 1))(table, lens, amount);
        ((life)((vu_ + AFA_dtor) | 1))(table);
        return call == AFA_GET ? (signed char)r : r;
    }

    // Any Backup row as the stock views read it, and a write of the row's own size.
    bool backupRead(unsigned id, void *out) {
        typedef int (*bk_rd)(int, void *);
        return ok_ && (signed char)((bk_rd)((libObj_ + 0x345A5A) | 1))((int)id, out) == 0;
    }
    bool backupWriteMenu(unsigned id, const void *row) {
        typedef int (*bk_wr)(int, const void *);
        return ok_ && (id >> 16) == 0x107 && (signed char)((bk_wr)((libObj_ + 0x345A2C) | 1))((int)id, row) == 0;
    }

    // getModelInfo with several int inputs, one int output.
    bool modelQueryN(const char *model, unsigned long selector, const int *pairs, int count, unsigned id, int *out) {
        if (!ok_ || !model) return false;
        typedef void (*ip_ctor)(void *, int);
        typedef void (*pl_add)(void *, unsigned long, void *);
        typedef int (*gmi)(const char *, unsigned long, void *, void *, void *);
        ModelOutputList in(libObj_), result(libObj_);
        for (int i = 0; i < count; ++i) {
            void *p = ::operator new(0x10, std::nothrow);
            if (!p) return false;
            ((ip_ctor)((vu_ + OFF_IntParam_ctor) | 1))(p, pairs[2 * i + 1]);
            ((pl_add)((libObj_ + OFF_ParamList_add) | 1))(in.data(), pairs[2 * i], p);
        }
        if (!((gmi)((libObj_ + OFF_getModelInfo) | 1))(model, selector, result.data(), in.data(), 0)) return false;
        const char *p = modelParam(result.data(), OFF_ParamList_get, id);
        if (!p) return false;
        *out = *reinterpret_cast<const int *>(p + 12);
        return true;
    }

    // One byte of a menu property (subsystem 0x107), read only.
    bool storeByte(unsigned id, unsigned char *out) {
        typedef int (*bk_rd)(int, void *);
        unsigned char buf[64] = {};
        if (!ok_ || (id >> 16) != 0x107 || ((bk_rd)((libObj_ + 0x345A5A) | 1))((int)id, buf) != 0) return false;
        *out = buf[0];
        return true;
    }

    // A PrmString output (parameter type 2): the text pointer is at +12.
    bool modelString(const char *model, unsigned long selector, unsigned id, char *out, int n) {
        if (!ok_ || !model || n <= 0) return false;
        typedef int (*gmi)(const char *, unsigned long, void *, void *, void *);
        typedef const char *(*get_fn)(const void *, unsigned long, unsigned long);
        enum { OFF_ParamList_getTyped = 0x708FBA };
        ModelOutputList list(libObj_);
        if (!((gmi)((libObj_ + OFF_getModelInfo) | 1))(model, selector, list.data(), 0, 0)) return false;
        const char *p = ((get_fn)((libObj_ + OFF_ParamList_getTyped) | 1))(list.data(), id, 2);
        const char *text = p ? *reinterpret_cast<const char *const *>(p + 12) : 0;
        if (!text || !*text) return false;
        strncpy(out, text, n - 1);
        out[n - 1] = 0;
        return true;
    }

    // The same enqueue with two int params (value2 is left out when param2 is 0).
    int modelSet2(const char *model, unsigned long cmd, unsigned int param1, int value1, unsigned int param2, int value2) {
        if (!ok_ || !model) return -1;
        typedef void *(*pl_ctor)(void *);
        typedef void *(*ip_ctor)(void *, int);
        typedef void  (*pl_add)(void *, unsigned long, void *);
        typedef int   (*req_fn)(const char *, unsigned long, void *);
        pl_add  add  = (pl_add) ((libObj_ + OFF_ParamList_add)  | 1);
        ip_ctor ipc  = (ip_ctor)((vu_     + OFF_IntParam_ctor)  | 1);
        void *list = malloc(8), *p = malloc(0x10), *q = param2 ? malloc(0x10) : 0;
        if (!list || !p || (param2 && !q)) { free(list); free(p); free(q); return -1; }
        ((pl_ctor)((libObj_ + OFF_ParamList_ctor) | 1))(list);
        ipc(p, value1); add(list, param1, p);
        if (q) { ipc(q, value2); add(list, param2, q); }
        return ((req_fn)((libObj_ + OFF_requestModelExecute) | 1))(model, cmd, list);
    }

    // Face frames and the automatic shutter (smile) on / off, with the two requests of the stock views
    // (viewUnified2 sub_F0310 = on, sub_F0880 = off; display/0014). The frames are drawn by the display
    // hardware over every plane, so a screen of ours that covers the live view turns them off like the
    // stock menu does. In both requests 1 means hidden / held.
    bool setLiveFrames(bool on) {
        int a = modelSet2("@M00B", 0x30, 0x1BF, on ? 2 : 1, 0x1C0, 0);
        int b = modelSet2("@M00F", 0x37, 0x212, on ? 0 : 1, 0, 0);
        return a >= 0 && b >= 0;
    }

    // ---- SET one int param through the stock MENU-PAGE path (menu/0012 s3.4, Lens Comp.) -------------
    // CmnMRUtil::requestModelExecute(const char *model, ulong cmd, ParamList *) (cmnviewMRUtil.so, the
    // overload without a view; it calls the ViewBase overload with view = NULL, as stock callers do):
    // viewManagerIf::requestModelExecute(model, cmd, list) and then CmnMRUtil::write_backup over the
    // model-case table for (model, cmd) -- the stock store of the value (Bkup_Write of the mapped id).
    // That is the call the stock menu page makes for an item that has no CVPDM Element; we make no
    // Backup write of our own. The parameter is a PrmNumber built with cmnviewMRUtil's own ctor (the
    // type write_backup's PrmNumber::GET looks up: ParamBase type 1). On the camera the CmnMRUtil code is
    // linked into viewUnified2.so (the separate cmnviewMRUtil.so is not mapped in im.elf -- measured,
    // menu/0012); offsets = viewUnified2.so, located by matching the cmnviewMRUtil.so function bytes
    // (getInstance is a named export at 0x1929D0; requestModelExecute(char const*,ulong,ParamList*) keeps
    // its distance to it, 0x62F0; PrmNumber(int) is the lib's single COMDAT copy after ParamBase(ulong)).
    // Returns 0 = called, -1 = refused (engine not resolved / no instance).
    int mrModelSet1(const char *model, unsigned long cmd, unsigned int paramId, int value) {
        enum { MR_getInstance = 0x1929D1, MR_requestModelExecute = 0x18C6E1, MR_PrmNumber_ctor = 0xEA469 };
        if (!ok_ || !model || !vu_) return -1;
        unsigned long mr = vu_;
        typedef void *(*inst_fn)();
        typedef void *(*pl_ctor)(void *);
        typedef void *(*pn_ctor)(void *, int);
        typedef void  (*pl_add)(void *, unsigned long, void *);
        typedef void  (*req_fn)(void *, const char *, unsigned long, void *);
        inst_fn inst = (inst_fn)(mr + MR_getInstance);
        req_fn  req  = (req_fn) (mr + MR_requestModelExecute);
        pn_ctor pnc  = (pn_ctor)(mr + MR_PrmNumber_ctor);
        pl_ctor ctor = (pl_ctor)((libObj_ + OFF_ParamList_ctor) | 1);
        pl_add  add  = (pl_add) ((libObj_ + OFF_ParamList_add)  | 1);
        void *self = inst();
        if (!self) return -1;
        void *list = malloc(8);  if (!list) return -1;
        void *p    = malloc(0x10); if (!p) { free(list); return -1; }
        ctor(list);
        pnc(p, value);
        add(list, paramId, p);
        req(self, model, cmd, list);      // the event owns the list (as in modelSet1)
        return 0;
    }

    // ---- NON-SETTING menu actions (app-launch / stock action view / toggle) -----
    // Brick-0 CONTRACT: RAM/runtime only -- NONE of these ever write Backup/flash/NAND.

    // requestModelExecute(model, cmd) with an EMPTY ParamList = a param-less stock model-exec
    // (airplane/demo-style toggle, §0-B). Same proven enqueue ABI as modelSet1/exposureStep; the
    // event owns the list, so it is NOT freed. Returns the call's ret (0 = enqueued), -1 refused.
    // [device-seal] the exact `cmd` per toggle lives inside the (un-decompiled) view*.so; capture it
    // on device (SDCom/event dump around the stock menu toggle) before trusting a specific value.
    int modelExec0(const char *model, unsigned long cmd) {
        if (!ok_ || !model) return -1;
        typedef void *(*pl_ctor)(void *);
        typedef int   (*req_fn)(const char *, unsigned long, void *);
        pl_ctor ctor = (pl_ctor)((libObj_ + OFF_ParamList_ctor) | 1);
        req_fn  req  = (req_fn) ((libObj_ + OFF_requestModelExecute) | 1);
        void *list = malloc(8); if (!list) return -1;
        ctor(list);
        return req(model, cmd, list);
    }

    // Open a stock action VIEW ("view/FORMAT", "view/SELECT_FOLDER", "view/USBAUTO", "view/AREA_SET",
    // "view/KEYBOARD", "view/INITIAL_SETTING", ...) WITHOUT knowing the engine cmd (the view supplies
    // it internally, §0-A). Returns 0 if it dispatched, 1 = staged/device-seal.
    //
    // PINNED (static, libObj.so.c): we use viewManagerIf::openView @ 0x00394A1C -- NOT ViewBase::openView
    // @ 0x00394288. The ViewBase variant needs a live `ViewBase* this` we do not hold in-proc; the
    // viewManagerIf variant is the exact sibling of OFF_getModelInfo (0x39485C) and OFF_requestModelExecute
    // (0x3948E0) -- it pulls the ViewManager singleton from libObj globals (dword_EEDDD8 = ViewManager,
    // dword_EEDDE0 = current-view) inside sub_394944 and pushes an open-view Event (0x11012001) onto that
    // queue. `this` is only a fallback IdGenerator source-name and is OVERRIDDEN by the live current view
    // when one exists, so no real view object is required. ABI (0x394A1C):
    //     int viewManagerIf::openView(const char* caller /*this*/, const char* viewId, int arg)
    // Enqueueing an open-view Event is the SAME RAM/engine-queue class as requestModelExecute (already
    // trusted by modelSet1/modelExec0) -- brick-0 (nothing writes Backup/flash/NAND).
    // NOTE: route-b must still tear down its Rigel overlay so the opened stock view is visible; that is
    // handled by the caller/display layer, not here.
    // ABI CORRECTION (menu/0012 s2): the symbol is _ZN13viewManagerIf8openViewEPKci, a STATIC member
    // openView(const char *viewId, int bootElement) -- the decompiler's `this` is the view id. The stock
    // menu calls it as openView(Element.targetViewId, Element.bootElement or 0)
    // (CmnViewProcessDataElementNormal::execProcToView). The old call passed (viewId, viewId, arg), i.e.
    // the string POINTER as the boot element, which is why view/FORMAT opened its "card unusable"
    // variant. Ids need the "view/" prefix (bare names open nothing).
    static const unsigned long OFF_openView = 0x394A1C;  // libObj viewManagerIf::openView (cite above)
    int openStockView(const char *viewId, int bootElement = 0) {
        if (!ok_ || !viewId) return 1;
        if (OFF_openView == 0) return 1;            // unresolved -> device-seal, no blind call
        typedef int (*ov_fn)(const char *, int);
        ov_fn ov = (ov_fn)((libObj_ + OFF_openView) | 1);
        ov(viewId, bootElement);                    // enqueues the open-view event (0 = dispatched)
        return 0;
    }

    // ---- POP the current stock view (funcMode-23 auto-exit, display/0005 §8.8) --------
    // ViewBase::closeView @0x3940E8 (PINNED re/ida/libObj.so.c:726656): posts a close-Event
    // 0x11012002 via View::pushEvent -- the SAME enqueue-only / engine-queue class as openView
    // and requestModelExecute (brick-0, nothing writes Backup/flash/NAND). Unlike openView it
    // needs a live `ViewBase* this`: topView(). a2 is a fallback IdGenerator name that the
    // impl OVERRIDES from the live view when one exists; stock itself passes "" (libObj.so.c:719527).
    // Popping the paused ShootingInfoDisp view returns stock to a continuous-liveview shooting
    // funcMode, which then submits path-A at frame rate so our detour-swap carrier stops starving.
    static const unsigned long OFF_closeView = 0x3940E8;
    // The top valid view of the ViewManager stack, walked like sub_70A734 (getCurrentFuncEventMode) does.
    // Global 0xEEDDE0 is the view-name mapper, not a view: closeView on it aborted the engine (menu/0018).
    void *topView() {
        typedef int (*valid_fn)(const void *);
        typedef void *(*view_fn)(const void *);
        const int *vm = *(const int *const *)(libObj_ + 0xEEDDD8);
        if (!vm) return 0;
        for (int i = vm[0] - 1; i >= 0; --i) {
            const char *entry = (const char *)vm[9] + 16 * i;
            if (((valid_fn)((libObj_ + 0x70A55C) | 1))(entry)) return ((view_fn)((libObj_ + 0x70A56A) | 1))(entry);
        }
        return 0;
    }
    int viewId(const void *view) const { return view ? ((const int *)view)[6] : -1; }
    int closeCurrentView() {                                         // view thread only
        void *cur = ok_ ? topView() : 0;
        if (!cur) return 2;
        typedef int (*cv_fn)(void *, const char *);
        ((cv_fn)((libObj_ + OFF_closeView) | 1))(cur, "");
        return 0;
    }

    // ---- VIEW-STATE probes (issue 2/3: gate our OSD to shooting-only, diagnose reads) -----
    // Both read libObj globals and IGNORE `this` (pass libObj_ base, same trick as openStockView).
    // PINNED (re/ida/libObj.so.c): ScalarAppfwIF::IsViewModeDiadem @0x7098B8 = (dword_F13D84==0)
    // => native Sony UI foreground (shooting/playback/menu) returns !=0, Android-app foreground 0.
    // viewManagerIf::getCurrentFuncEventMode @0x394924 = sub_70A734(dword_EEDDD8) = the top VALID
    // view's mode code (enum shooting/playback/menu -- values being pinned by RE). It is the stock's
    // own getter (run constantly by the engine), so calling it is the same safety class as the engine.
    static const unsigned long OFF_IsViewModeDiadem        = 0x7098B8;
    static const unsigned long OFF_getCurrentFuncEventMode = 0x394924;
    // true = native Sony UI foreground; false = Android app. Fail-safe: unresolved -> true
    // (never hide our overlay / never lock the panel on a bad read).
    bool viewIsNative() {
        if (!ok_) return true;
        typedef int (*fn)(const void *);
        fn f = (fn)((libObj_ + OFF_IsViewModeDiadem) | 1);
        return f((const void *)libObj_) != 0;
    }
    // Top view's func-event-mode code (-1 = unresolved engine). Enum meaning pinned by RE.
    int currentFuncEventMode() {
        if (!ok_) return -1;
        typedef int (*fn)(const void *);
        fn f = (fn)((libObj_ + OFF_getCurrentFuncEventMode) | 1);
        return f((const void *)libObj_);
    }

    // ---- SET via global CmnViewProcessDataMgr vtable (§18, guarded) --------
    bool cvpdmConstructed() {
        if (!ok_) return false;
        unsigned int guard = *(volatile unsigned int *)(vu_ + OFF_CVPDM_guard);
        return (guard & 1) != 0;
    }
    bool inVu(unsigned long a) const { return a >= vu_ && a < vuEnd_; }

    // ---- generic CmnViewProcessDataMgr per-GROUP read/write (TRACKB §18 + §23) --
    // The stock Wrapper setters (viewUnified2) all drive the SAME global singleton
    // with vtable[14](obj, GROUP, internalValue) and read via vtable[3](obj, GROUP,
    // &out), GROUP differing per setting (aspect 1, image-quality 2, drive 7,
    // flash-mode 8, flash-comp 9, metering 22, dro/hdr 24, smile 31, ...). Group
    // round-trips are emulator-verified (grpscan/grpscan2). Same guards as aspect.
    bool cvpdmGroupRead(int group, int *out) {
        if (!ok_ || !cvpdmConstructed()) return false;
        void **obj = (void **)(vu_ + OFF_CVPDM_obj);
        unsigned long vt = (unsigned long)*obj;
        if (!inVu(vt)) return false;
        unsigned long m = *(unsigned long *)(vt + CVPDM_RD_VOFF);
        if (!inVu(m & ~1UL)) return false;
        typedef int (*rd)(void *, int, int *);
        int v = -1; int r = ((rd)m)(obj, group, &v);
        if (r == 0) return false;
        if (out) *out = v;
        return true;
    }
    // Returns the write method's ret (nonzero = accepted; 0 = engine refused, e.g.
    // the setting is inhibited in the current shooting mode -- stock parity).
    int cvpdmGroupWrite(int group, int val, bool *invoked = 0) {
        if (invoked) *invoked = false;
        if (!ok_ || !cvpdmConstructed()) return 0;
        if (group == 123) {
            // Volume: the Element does not apply a write. The stock view uses @M008 command 2
            // (viewUnified3+0x179F0); the Element reads the same levels 1..16 as raw 15..0.
            return val >= 0 && val <= 15 && modelSet1("@M008", 2, 0x12008002, 16 - val) == 0;
        }
        void **obj = (void **)(vu_ + OFF_CVPDM_obj);
        unsigned long vt = (unsigned long)*obj;
        if (!inVu(vt)) return 0;
        unsigned long m = *(unsigned long *)(vt + CVPDM_WR_VOFF);
        if (!inVu(m & ~1UL)) return 0;
        typedef int (*wr)(void *, int, int);
        if (invoked) *invoked = true;
        return ((wr)m)(obj, group, val);
    }
    // Other CmnViewProcessDataMgr virtuals (menu/0012 s2, slots resolved from the vtable relocations
    // of cmn_view_processDataMgr.so, _ZTV21CmnViewProcessDataMgr):
    //   8 isGrayedOut(g)  9 isValueGrayedOut(g,v)  10 isDisable(g)  11 isValueDisable(g,v)
    //   12 isCurrentValueInvalid(g)  13 isValueInvalid(g,v)  17 execProc(g)
    // Each forwards to the item's Element -- the same calls the stock menu makes to grey a row or an
    // option, and (execProc) to run an item that opens its own view (Format, Setting Reset, Date/Time,
    // Wi-Fi functions, ...). The query slots only read; execProc is what the stock menu runs when the
    // item is pressed (enqueues an open-view event, or the item's own stock handler).
    enum { CVPDM_GREY = 8, CVPDM_VGREY = 9, CVPDM_DIS = 10, CVPDM_VDIS = 11,
           CVPDM_CURINV = 12, CVPDM_VINV = 13, CVPDM_EXEC = 17 };
    int cvpdmCall(int slot, int group, int val = 0, bool *ok = 0) {
        if (ok) *ok = false;
        if (!ok_ || !cvpdmConstructed() || group < 0 || group > 0xE3) return 0;
        void **obj = (void **)(vu_ + OFF_CVPDM_obj);
        unsigned long vt = (unsigned long)*obj;
        if (!inVu(vt)) return 0;
        unsigned long m = *(unsigned long *)(vt + 4UL * slot);
        if (!inVu(m & ~1UL)) return 0;
        typedef int (*f2)(void *, int, int);
        int r = ((f2)m)(obj, group, val);    // 1-arg slots ignore the extra register argument
        if (ok) *ok = true;
        return r;
    }
    // Creative Style with its three axes: CmnViewProcessDataMgr::setValue(group, style, box, contrast,
    // saturation, sharpness), slot 15. It stores the axes for this style, then runs @M00B command 0x26.
    bool styleWrite(int style, int contrast, int saturation, int sharpness) {
        if (!ok_ || !cvpdmConstructed()) return false;
        void **obj = (void **)(vu_ + OFF_CVPDM_obj);
        unsigned long vt = (unsigned long)*obj;
        if (!inVu(vt)) return false;
        unsigned long m = *(unsigned long *)(vt + 4UL * 15);
        if (!inVu(m & ~1UL)) return false;
        typedef int (*wr)(void *, int, int, int, int, int, int);
        return ((wr)m)(obj, 25, style, 0, contrast, saturation, sharpness) != 0;
    }

    // WrapperWhiteBalance::getWhiteBalance / setWhiteBalance, linked into viewUnified2.so. preset is the
    // wrapper's enum. The setter checks ranges and the inhibition, stores the shift, and runs @M00B 0x12.
    bool whiteBalance(bool write, int preset, int *kelvin, int *ab, int *gm) {
        enum { WB_ctor = 0x224F01, WB_dtor = 0x224EC9, WB_get = 0x224F25, WB_set = 0x2258B1 };
        if (!ok_ || !cvpdmConstructed()) return false;
        void *view = ((void **)(vu_ + OFF_CVPDM_obj))[1];
        if (!view) return false;
        typedef void *(*life)(void *);
        typedef int (*get_fn)(void *, void *, int *, int *, int *, int *, int);
        typedef int (*set_fn)(void *, void *, int, int, int, int);
        long wrapper[16] = {};
        ((life)(vu_ + WB_ctor))(wrapper);
        int now = 0;
        const int r = write ? ((set_fn)(vu_ + WB_set))(wrapper, view, preset, *kelvin, *ab, *gm)
                            : ((get_fn)(vu_ + WB_get))(wrapper, view, &now, kelvin, ab, gm, preset);
        ((life)(vu_ + WB_dtor))(wrapper);
        return (signed char)r == 0;
    }

    // WrapperSettingUtil::writeBackup(view, id, value), the call the stock pickers use to remember a value.
    bool settingWrite(unsigned int id, int value) {
        enum { SU_ctor = 0x2231A1, SU_dtor = 0x223171, SU_write = 0x2231BD };
        if (!ok_ || !cvpdmConstructed() || (id >> 16) != 0x107) return false;
        void *view = ((void **)(vu_ + OFF_CVPDM_obj))[1];
        if (!view) return false;
        typedef void *(*life)(void *);
        typedef void (*wr)(void *, void *, unsigned int, signed char);
        long util[8] = {};
        ((life)(vu_ + SU_ctor))(util);
        ((wr)(vu_ + SU_write))(util, view, id, (signed char)value);
        ((life)(vu_ + SU_dtor))(util);
        return true;
    }

    // aspect = group 1 (back-compat wrappers; §18).
    bool cvpdmRead(int *out)  { return cvpdmGroupRead(1, out); }
    bool cvpdmWrite(int val)  { return cvpdmGroupWrite(1, val) != 0; }

    // ---- stock-draw suppression (§14.3/§15 hook 2b, detach-reversible) -----
    bool suppressStock() {
        if (!ok_ || gatePatched_) return gatePatched_;
        gateTarget_ = libObj_ + OFF_drawGate_66D442;
        unsigned long page = gateTarget_ & ~0xfffUL;
        if (mprotect((void *)page, 0x2000, PROT_READ | PROT_WRITE | PROT_EXEC)) return false;
        unsigned char *t = (unsigned char *)gateTarget_;
        gateSave_[0]=t[0]; gateSave_[1]=t[1]; gateSave_[2]=t[2]; gateSave_[3]=t[3];
        t[0]=0x00; t[1]=0x20; t[2]=0x70; t[3]=0x47;   // movs r0,#0 ; bx lr
        __builtin___clear_cache((char *)gateTarget_, (char *)gateTarget_ + 4);
        mprotect((void *)page, 0x2000, PROT_READ | PROT_EXEC);
        gatePatched_ = true;
        return true;
    }
    void restoreStock() {
        if (!gatePatched_) return;
        unsigned long page = gateTarget_ & ~0xfffUL;
        if (mprotect((void *)page, 0x2000, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
            unsigned char *t = (unsigned char *)gateTarget_;
            t[0]=gateSave_[0]; t[1]=gateSave_[1]; t[2]=gateSave_[2]; t[3]=gateSave_[3];
            __builtin___clear_cache((char *)gateTarget_, (char *)gateTarget_ + 4);
            mprotect((void *)page, 0x2000, PROT_READ | PROT_EXEC);
            gatePatched_ = false;
        }
    }
    bool suppressed() const { return gatePatched_; }

private:
    const char *modelParam(const void *list, unsigned long getter, unsigned int id) {
        typedef const char *(*pl_get)(const void *, unsigned int);
        pl_get get = (pl_get)((vu_ + getter) | 1);
        return get(list, id);
    }

    unsigned long libObj_, vu_, vuEnd_;
    bool ok_;
    bool gatePatched_;
    unsigned long gateTarget_;
    unsigned char gateSave_[4];
};

// ---- SDCom client (ScalarDaemon), resolved PURELY BY OFFSET (brick-0) --------
// Re-implementation of the in-proc SDCom apply path. The prior attempt (commit
// 2d8b92b, REVERTED at b8c0827) #include'd sdcom.h and declared a GLOBAL object of
// a `class : public SDComIPCListener`; that pulled UNDEFINED libsdcom dynamic
// symbols (SDComIPCListener vtable/ctor, SDComIPC::*, SDComMsgUtil::*) into
// a5kinproc.so via eager vtable relocations. Because autostart LD_PRELOADs the .so
// into EVERY boot process (busybox, mount, bootin.elf -- none of which have
// libsdcom), those processes died at load (`symbol lookup error`, rc=127) -> dead
// boot. This version takes ZERO link dependency on libsdcom:
//   * NO #include "sdcom.h", NO subclass of any libsdcom type.
//   * Every entry point is resolved the SAME way Engine resolves libObj/vu --
//     find_base("libsdcom.so") + fixed vaddr, cast to a function pointer, called
//     (Thumb -> |1). So a5kinproc.so keeps NEEDED = libpthread/libm/libc/ld-linux
//     and 0 undefined libsdcom symbols (CLAUDE.md §1 HARD REQUIREMENT).
//   * The IPC / IntParam / Listener objects are raw malloc()'d blocks of the
//     proven sizes (CLAUDE.md §10.9: IPC 0x44 -> 0x100 pad, IntParam 0x10,
//     Listener 0x20). Their ctors (by offset) install the real libsdcom vtables;
//     the listener's vptr is set to the real _ZTV16SDComIPCListener slot by offset,
//     so stray receive-thread callbacks hit the real (no-op) base methods.
//   * Resolution is LAZY -- it happens only inside the set path (never a global
//     ctor, never at load). The whole client is inert unless an SDCom-routed
//     setting is actually applied from the im.elf worker.
//
// Offsets are from the EXACT device binary (glibc /usr/lib/libsdcom.so, md5
// 1fd1081b90e77d4b35e4577d69068da6 == firmware nflasha15 copy), via
//   arm-linux-gnueabi-readelf -sW app/native/sysroot/lib/libsdcom.so
enum {
    OFF_sd_ipc_ctor      = 0x0c6eb, // _ZN8SDComIPCC1EP16SDComIPCListener (SDComIPC::SDComIPC(listener*))
    OFF_sd_connect       = 0x0d03d, // _ZN8SDComIPC7connectEjh (connect(queue, componentId))
    OFF_sd_disconnect    = 0x0cd7d, // _ZN8SDComIPC10disconnectEv
    OFF_sd_sendSync      = 0x0cc65, // _ZN8SDComIPC8sendSyncEP8SDComMsgPS1_i (sendSync(msg,&rep,timeoutSec))
    OFF_sd_newTxId       = 0x0bc45, // _ZN8SDComIPC22createNewTransactionIdEPj
    OFF_sd_newMessage    = 0x10cc9, // _ZN12SDComMsgUtil16createNewMessageEjhj (dst,type,txid) -> SDComMsg*
    OFF_sd_setMsgId      = 0x10ba5, // _ZN12SDComMsgUtil12setMessageIdEP8SDComMsgt
    OFF_sd_addParam      = 0x10be9, // _ZN12SDComMsgUtil8addParamEP8SDComMsgPK13SDComMsgParam (keeps a COPY)
    OFF_sd_freeMessage   = 0x10abd, // _ZN12SDComMsgUtil11freeMessageEP8SDComMsgb
    OFF_sd_intparam_ctor = 0x0fea5, // _ZN16SDComMsgIntParamC1Eti (SDComMsgIntParam(u16 id, int value))
    OFF_sd_vt_listener   = 0x1a260  // _ZTV16SDComIPCListener (vtable object; object vptr = +8)
};
static const unsigned long SD_SCALARDAEMON_QUEUE = 0x1540432UL; // ScalarDaemon recv queue
static const unsigned char SD_MSG_REQUEST        = 5;           // SDComHelper::sendMsg request type
static const unsigned      SD_COMPONENT          = 2;           // camera component (camera_sdcom.cpp)
static const unsigned short SD_MSG_SETPARAMS     = 0x1003;      // CameraSetParameters
static const int           SD_SETPARAMS_FIRST_ID = 52;          // leading Int param id (=0) per settings_readwrite_full.md

// SdcomClient result codes (honest; never faked).
enum {
    SR_OK      =  1,   // assembled + sendSync acked (rc==0)
    SR_REJECT  =  0,   // assembled + sent, daemon rc != 0 (engine refused)
    SR_NOCONN  = -1,   // libsdcom mapped + msg assembled, but connect failed (emulator/stock screen: -5)
    SR_NOLIB   = -2,   // libsdcom not mapped / resolve failed (standalone/host) -> caller: NO_ROUTE
    SR_DRYRUN  =  2    // SD_DRYRUN: assembled + logged, intentionally NOT sent
};

class SdcomClient {
public:
    SdcomClient() : base_(0), ipc_(0), listener_(0), connected_(false), dryrun_(false), txCtr_(1) {
        const char *d = getenv("SD_DRYRUN");
        dryrun_ = (d && d[0] && d[0] != '0');
    }

    bool dryrun() const { return dryrun_; }
    bool connected() const { return connected_; }

    // Brick-0 (CLAUDE.md §10.9 rule 3): called from the crash handler so an open
    // osal queue is not left dangling (which would hang the camera engine).
    void disconnect() {
        if (connected_ && ipc_ && base_) {
            typedef int (*fn)(void *);
            ((fn)((base_ + OFF_sd_disconnect) | 1))(ipc_);
        }
        connected_ = false;
    }

    // Apply ONE setting via 0x1003 CameraSetParameters { 52=0, paramId=value }.
    // RAM/runtime only, brick-safe (engine state, re-created on reboot). Returns an
    // SR_* code; the actual on-device send is [device-seal] (in-guest SDCom is
    // blocked, connect ret -5 off the stock app). Logs the assembled param list.
    int setParam(int paramId, int value) {
        if (!resolve()) { uicore::logf("sdcom: setParam %d=%d -> libsdcom not mapped (NO_ROUTE)", paramId, value); return SR_NOLIB; }
        if (!initIpc())  { uicore::logf("sdcom: setParam %d=%d -> IPC alloc/ctor failed", paramId, value); return SR_NOLIB; }

        // --- assemble 0x1003 { 52=0, paramId=value } (proven sdprobe wire format) ---
        unsigned tx = nextTx();
        typedef void *(*new_msg)(unsigned, unsigned char, unsigned);
        typedef void  (*set_id)(void *, unsigned short);
        typedef void  (*ip_ctor)(void *, unsigned short, int);
        typedef int   (*add_p)(void *, const void *);
        typedef void  (*free_msg)(void *, bool);
        void *msg = ((new_msg)((base_ + OFF_sd_newMessage) | 1))(SD_SCALARDAEMON_QUEUE, SD_MSG_REQUEST, tx);
        if (!msg) { uicore::logf("sdcom: createNewMessage failed"); return SR_NOLIB; }
        ((set_id)((base_ + OFF_sd_setMsgId) | 1))(msg, SD_MSG_SETPARAMS);

        ip_ctor ipc_ctor = (ip_ctor)((base_ + OFF_sd_intparam_ctor) | 1);
        add_p   add      = (add_p)  ((base_ + OFF_sd_addParam)      | 1);
        // Two Int params. addParam keeps its own COPY (sdprobe.cpp §write), so each
        // raw block is freed right after add -- no leak, matched malloc/free.
        int ids[2]  = { SD_SETPARAMS_FIRST_ID, paramId };
        int vals[2] = { 0,                     value   };
        int added   = 0;
        for (int i = 0; i < 2; i++) {
            void *p = malloc(0x10);            // sizeof(SDComMsgIntParam) == 0x10 (§10.9)
            if (!p) break;
            ipc_ctor(p, (unsigned short)ids[i], vals[i]);
            int r = add(msg, p);
            free(p);
            if (r >= 0) added++;
        }
        uicore::logf("sdcom: assembled msg 0x%04x tx=%u params=[%d=%d, %d=%d] added=%d",
             SD_MSG_SETPARAMS, tx, ids[0], vals[0], ids[1], vals[1], added);

        free_msg freeMsg = (free_msg)((base_ + OFF_sd_freeMessage) | 1);

        // SD_DRYRUN: proven assembly only, never touch the daemon queue.
        if (dryrun_) { freeMsg(msg, false); uicore::logf("sdcom: SD_DRYRUN -> not sent"); return SR_DRYRUN; }

        if (!ensureConnected()) { freeMsg(msg, false); uicore::logf("sdcom: not connected (connect rc!=0) -> NO_ROUTE [device-seal]"); return SR_NOCONN; }

        typedef int (*send_fn)(void *, void *, void **, int);
        void *rep = 0;
        int rc = ((send_fn)((base_ + OFF_sd_sendSync) | 1))(ipc_, msg, &rep, 5);
        if (rep) freeMsg(rep, false);
        freeMsg(msg, false);
        uicore::logf("sdcom: sendSync 0x%04x param %d=%d -> rc=%d", SD_MSG_SETPARAMS, paramId, value, rc);
        // Connect-per-request: never stay registered with ScalarDaemon between requests.
        // A registered client that does not disconnect when the daemon leaves app mode
        // (event 0x000A, param 69 = 4) makes onA2DRequested wait 10 s and then abort()
        // im.elf (docs/RE/sdcom/0004, "ABT_WORKER abort when leaving app mode").
        disconnect();
        uicore::logf("sdcom: disconnected after request");
        return rc == 0 ? SR_OK : SR_REJECT;
    }

private:
    bool resolve() {
        if (base_) return true;
        base_ = find_base("libsdcom.so");
        return base_ != 0;
    }
    // Construct the IPC + listener objects (ctor only -- NO connect, NO thread).
    bool initIpc() {
        if (ipc_) return true;
        if (!base_) return false;
        listener_ = malloc(0x20);               // small; only its vptr is read
        if (!listener_) return false;
        memset(listener_, 0, 0x20);
        // object vptr -> real _ZTV16SDComIPCListener first slot (skip 2-word RTTI header).
        *(unsigned long *)listener_ = (base_ + OFF_sd_vt_listener + 8);
        ipc_ = malloc(0x100);                    // real 0x44, padded (§10.9)
        if (!ipc_) { free(listener_); listener_ = 0; return false; }
        memset(ipc_, 0, 0x100);
        typedef void (*ctor)(void *, void *);
        ((ctor)((base_ + OFF_sd_ipc_ctor) | 1))(ipc_, listener_);
        return true;
    }
    bool ensureConnected() {
        if (connected_) return true;
        if (!ipc_) return false;
        typedef int (*fn)(void *, unsigned, unsigned char);
        int rc = ((fn)((base_ + OFF_sd_connect) | 1))(ipc_, SD_SCALARDAEMON_QUEUE, SD_COMPONENT);
        uicore::logf("sdcom: connect(0x%lx, %u) = %d%s", SD_SCALARDAEMON_QUEUE, SD_COMPONENT, rc,
             rc == -5 ? " (not app mode)" : "");
        connected_ = (rc == 0);
        if (connected_) installCrashGuard();
        else {
            // libsdcom keeps the session open when the daemon answers with a refusal (-1
            // while app mode is ending); reset it, or every later connect returns -11.
            typedef int (*dfn)(void *);
            ((dfn)((base_ + OFF_sd_disconnect) | 1))(ipc_);
        }
        return connected_;
    }
    unsigned nextTx() {
        // Prefer the real id source when the ctor has run; else a local counter
        // (only matters for reply matching, which dryrun/no-conn never do).
        if (ipc_ && base_) {
            typedef int (*fn)(void *, unsigned *);
            unsigned tx = 0;
            if (((fn)((base_ + OFF_sd_newTxId) | 1))(ipc_, &tx) == 0 && tx) return tx;
        }
        return txCtr_++;
    }

    // ---- crash-handler disconnect (installed lazily, only after a real connect) --
    static SdcomClient *s_active;
    static struct sigaction s_old[3];
    static const int s_sig[3];
    static bool s_installed;
    static void onFatal(int sig) {
        if (s_active) s_active->disconnect();
        // chain to the previous handler (do NOT fight im.elf's own watchdog).
        for (int i = 0; i < 3; i++) if (s_sig[i] == sig) {
            const struct sigaction *o = &s_old[i];
            if (o->sa_flags & SA_SIGINFO) { if (o->sa_sigaction) { o->sa_sigaction(sig, 0, 0); return; } }
            else if (o->sa_handler && o->sa_handler != SIG_DFL && o->sa_handler != SIG_IGN) { o->sa_handler(sig); return; }
            break;
        }
        signal(sig, SIG_DFL);
        raise(sig);
    }
    void installCrashGuard() {
        if (s_installed) { s_active = this; return; }
        s_active = this;
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = &SdcomClient::onFatal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        for (int i = 0; i < 3; i++) sigaction(s_sig[i], &sa, &s_old[i]);
        s_installed = true;
    }

    unsigned long base_;
    void         *ipc_;
    void         *listener_;
    bool          connected_;
    bool          dryrun_;
    unsigned      txCtr_;
};

// ---- AIF: is the panel OSD layer on yet? (same probe a5kpreload uses) ------
inline int osd_on() {
    int fd = open("/dev/mem", O_RDONLY); if (fd < 0) return -1;
    volatile uint32_t *r = (volatile uint32_t *)mmap(0, 0x1000, PROT_READ, MAP_SHARED, fd, AIF_PHYS);
    close(fd);
    if (r == MAP_FAILED) return -1;
    uint32_t v = r[AIF_OSD_ON / 4];
    munmap((void *)r, 0x1000);
    return (v & OSD_ON_BIT) ? 1 : 0;
}

} // namespace a5kinproc
