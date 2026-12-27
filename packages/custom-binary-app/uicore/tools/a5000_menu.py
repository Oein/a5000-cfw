"""a5000_menu.py -- the main-menu inventory of the a5000 custom UI: every item of the stock ILCE-5000
(fw 1.10) menu, with the option set the stock menu offers on this model, and how each item is carried
out. Single source for gen_menu.py (menu_gen.cpp/.h) and gen_apply.py (apply_gen.cpp + the apply table).

Rules (docs/RE/menu/0012):
  * one row per stock item (S01..S101 = docs/RE/menu/0011 numbering), nothing invented, nothing dropped;
  * an ENUM row lists exactly the stock options; each option carries the engine value the stock menu
    gives the item's CmnViewProcessDataMgr group (settings tree field 15, checked against the stock
    footprints measured in 0011 s5). Applying = the stock Element's own setValue (whitelist-gated);
  * an item whose stock UI is its own screen (actions, keyboards, Wi-Fi functions, playback functions,
    multi-level pickers) hands off to that stock screen: ITEM = execProc(group), exactly what the stock
    menu runs when the item is pressed; VIEW = openView(id) where the item has no group.
  * the option labels are the stock Korean labels (shortened where the stock text is a sentence).

Value notes:
  * EV / flash compensation: group raw = 15 - thirds / 9 - thirds (settings tree ExposureCompensation /
    FlashComp), offered range = the a5000 range (+-5.0 / +-2.0 EV).
  * image size: the engine raw depends on the aspect (3:2 21..23, 16:9 24..26); the option value is the
    size class (L 0 / M 1 / S 2) and the platform adds the live aspect base (camera_inproc).
"""

# item kinds
ENUM, ITEM, VIEW, APP, MODEL, PB = "enum", "item", "view", "app", "model", "pb"


def E(s, key, label, g, opts, note=""):
    """ENUM row: stock group g, opts = [(engine value, label), ...] in stock order."""
    return dict(s=s, key=key, label=label, kind=ENUM, g=g, opts=opts, note=note)


def H(s, key, label, g, note="", shows=()):
    """Hand-off row: run the stock item (execProc(g)) -> its own stock screen.
    shows = [(group value, text), ...]: the present value the stock row shows (menu/0012 s9). Display only,
    our menu never applies these; a value that is not listed shows the hand-off mark."""
    return dict(s=s, key=key, label=label, kind=ITEM, g=g, opts=list(shows), note=note)


def L(s, key, label, cmd, param, bk, opts, note=""):
    """Value row of a stock menu PAGE item that has no CVPDM Element: the stock page sets it with
    CmnMRUtil::requestModelExecute("model/CAMERA", cmd, {param = value}), which also stores it (CmnMRUtil
    write_backup -> Backup id bk). Read back = the stored value (Bkup_Read of bk)."""
    return dict(s=s, key=key, label=label, kind=MODEL, g=cmd, param=param, bk=bk, opts=opts, note=note)


def P(s, key, label, g, opts, note=""):
    """Playback list row (docs/RE/menu/0013): a stock "type 5" playback item. The stock menu does not run
    the item's Element (its execProc is the base one and returns 0); it shows its own option list and
    each option makes the stock menu's call: CmnViewPbOpenUtil::openPlayback(view, code) (from shooting:
    view/SINGLEPB with a boot element, which opens the item's screen). opts = [(code, label)] in stock
    order; code = the OpenInfo the stock menu passes, 100 = Print Setting (openView "@V024", boot 0).
    View Mode (g 110) runs CmnViewBigModelUtil::setInitForPlay(view, mode) first (the stored value);
    g = the item's Element group (availability = its isGrayedOut)."""
    return dict(s=s, key=key, label=label, kind=PB, g=g, opts=opts, note=note)


def V(s, key, label, view, note=""):
    """Hand-off row with no group: open the stock view `view` (full id)."""
    return dict(s=s, key=key, label=label, kind=VIEW, g=-1, view=view, opts=[], note=note)


def onoff(on=0, off=1):
    return [(on, "켬"), (off, "끔")]


def ev_opts(lo, hi, zero):
    """thirds lo..hi (stock list order = low to high); raw = zero - thirds."""
    out = []
    for t in range(lo, hi + 1):
        if t == 0:
            lab = "0.0"
        else:
            whole, rem = divmod(abs(t), 3)
            lab = "%s%d.%d" % ("+" if t > 0 else "-", whole, (0, 3, 7)[rem])
        out.append((zero - t, lab))
    return out


ISO = [(34, "다중 프레임 NR"), (1, "ISO AUTO")] + [
    (6 + i, str(v)) for i, v in enumerate(
        [100, 125, 160, 200, 250, 320, 400, 500, 640, 800, 1000, 1250, 1600, 2000, 2500, 3200,
         4000, 5000, 6400, 8000, 10000, 12800, 16000])]

DRO = [(0, "끔"), (1, "D-R 최적화: 자동")] + [(1 + i, "D-R 최적화: Lv%d" % i) for i in range(1, 6)] + \
      [(7, "자동 HDR: 자동")] + [(7 + i, "자동 HDR: %d.0EV" % i) for i in range(1, 7)]

WB = [(0, "자동 WB"), (1, "주광"), (2, "그늘"), (3, "흐림"), (4, "백열등"),
      (5, "형광등: 온백색"), (6, "형광등: 백색"), (7, "형광등: 주백색"), (8, "형광등: 주광색"),
      (9, "플래시"), (10, "수중 자동"), (11, "색온도/필터"), (13, "사용자 정의")]

ZEBRA = [(0, "끔")] + [(1 + i, str(v)) for i, v in enumerate([70, 75, 80, 85, 90, 95, 100])] + [(8, "100+")]

VOLUME = [(15 - v, str(v)) for v in range(0, 16)]

# Custom key function lists (stock order; value = the key Element's value id, measured menu/0012 ck2).
_KF = [("표준", None, 20, None), ("촬영 모드", 0, 0, 0), ("드라이브 모드", 2, 2, 2), ("플래시 모드", 3, 3, 3),
       ("플래시 보정", 15, 12, 12), ("초점 모드", 4, 4, 4), ("초점 영역", 5, 5, 5), ("노출 보정", 1, 1, 1),
       ("ISO", 13, 10, 10), ("측광 모드", 14, 11, 11), ("화이트 밸런스", 16, 13, 13), ("DRO/자동 HDR", 17, 14, 14),
       ("마이 스타일", 18, 15, 15), ("사진 효과", 19, 16, 16), ("미소/얼굴 인식", 8, 7, 7),
       ("소프트 스킨 효과", 12, 9, 9), ("자동 프레이밍", 9, 8, 8), ("SteadyShot", 10, 50, 41),
       ("이미지 크기", 20, 17, 17), ("종횡비", 21, 18, 18), ("화질", 22, 19, 19), ("카메라 내장 설명서", 53, 48, 37),
       ("AEL 지속", 23, 21, None), ("AEL 전환", 24, 22, 20), ("스팟 AEL 지속", 25, 23, None),
       ("스팟 AEL 전환", 26, 24, 21), ("AF/MF 컨트롤 고정", 30, 28, None), ("AF/MF 컨트롤 전환", 31, 29, 24),
       ("Lock-on AF", 29, 27, 23), ("AF 켬", 33, 31, None), ("조리개 미리보기", 36, 33, None),
       ("촬영 결과 미리보기", 37, 34, None), ("초점 확대", 40, 37, 28), ("제브라 패턴", 44, 51, 42),
       ("눈금표시", 45, 52, 43), ("피킹 레벨", 47, 53, 44), ("피킹 색상", 48, 58, 45),
       ("스마트폰으로 보내기", 49, 40, 31), ("다운로드 앱", 51, 41, 32), ("애플리케이션 목록", 52, 42, 33),
       ("모니터 밝기", 42, 47, 38), ("설정되지 않음", 56, 60, 50)]
KEY_C = [(c, lab) for lab, c, _ce, _l in _KF if c is not None]
KEY_CENTER = [(ce, "초점부분확대" if lab == "초점 확대" else lab) for lab, _c, ce, _l in _KF if ce is not None]
KEY_LRD = [(l, "초점부분확대" if lab == "초점 확대" else lab) for lab, _c, _ce, l in _KF if l is not None]


# Present value of the hand-off rows: group value -> text of the stock row (menu/0012 s9, read on both sides).
# The stock row leaves the variant out ("단일 브래킷", not "단일 브래킷: 0.3EV").
def same(text, *vals):
    return [(v, text) for v in vals]


SHOW_DRIVE = ([(0, "단일 촬영"), (1, "연속 촬영"), (4, "셔터우선연속촬영")] + same("셀프타이머", 5, 6)
              + same("셀프타이머(연속)", 7, 8) + same("연속 브래킷", 13, 17, 19, 20, 21)
              + same("단일 브래킷", 23, 27, 29, 30, 31) + same("WB 브래킷", 32, 33) + same("DRO 브래킷", 34, 35))
SHOW_FOCUS_AREA = [(0, "와이드"), (6, "존"), (1, "중앙")] + same("플렉스블 스팟", 3, 4, 5)
SHOW_WB = [(0, "자동"), (1, "태양광"), (2, "그늘"), (3, "흐림"), (4, "백열등"), (5, "형광등: 따뜻한 흰색"),
           (6, "형광등: 차가운 흰색"), (7, "형광등: 주간의 백색"), (8, "형광등: 태양광"), (9, "플래시"),
           (10, "수중 자동"), (11, "색 온도/필터"), (13, "사용자 정의")]
SHOW_STYLE = [(0, "표준"), (1, "생생한"), (6, "인물"), (7, "풍경"), (8, "일몰"), (11, "흑백"), (13, "세피아")]
SHOW_EFFECT = ([(0, "끔")] + same("토이 카메라", 2, 3, 4, 5, 6) + [(7, "팝 컬러")] + same("포스터화", 9, 10)
               + [(11, "레트로효과"), (12, "소프트 하이 키")] + same("컬러 추출", 14, 15, 16, 17)
               + [(18, "하이컨트라스트모노")] + same("소프트 초점", 20, 21, 22) + same("HDR 그림", 24, 25, 26)
               + [(27, "리치톤 모노크롬")] + same("미니어처", 29, 30, 31, 32, 33, 34, 35) + [(36, "수채화")]
               + same("일러스트레이션", 38, 39, 40))
SHOW_FACE = [(0, "끔"), (1, "켬 (등록된 얼굴)"), (2, "켬"),
             (4, "스마일: 작은"), (5, "스마일: 보통"), (6, "스마일: 큰")]
SHOW_BRIGHTNESS = [(1, "수동"), (2, "화창한 날씨")]

CATS = [
    ("카메라 설정", 0xab463b, "MI_CAMERA", [
        ("촬영 모드/화질", [
            # S01: the Element's setValue only takes Still/Movie P-A-S-M-iAuto ids (13..17, 8..12); Superior
            # Auto, Sweep Panorama and the 9 scenes are set inside the stock view it opens
            # (view/MODE_DIAL_GUIDE, menu/0012 s3) -> the stock item itself, all 18 modes.
            H("S01", "shoot-mode", "촬영 모드", 193),
            E("S02", "image-size", "이미지 크기", 0, [(0, "L"), (1, "M"), (2, "S")],
              "value = size class; raw = aspect base + class"),
            E("S03", "image-aspect", "종횡비", 1, [(0, "3:2"), (1, "16:9")]),
            E("S04", "quality", "화질", 2, [(0, "RAW"), (1, "RAW+JPEG"), (3, "파인"), (4, "표준")]),
            E("S05", "pano-size", "파노라마: 크기", 3, [(0, "표준"), (1, "와이드")]),
            E("S06", "pano-dir", "파노라마: 방향", 4, [(0, "오른쪽"), (1, "왼쪽"), (2, "위"), (3, "아래")]),
        ]),
        ("동영상", [
            E("S07", "movie-format", "파일 형식", 5, [(0, "AVCHD"), (2, "MP4")]),
            E("S08", "movie-rec", "녹화 설정", 6, [(0, "60i 24M(FX)"), (2, "60i 17M(FH)"), (8, "24p 24M(FX)"),
                                              (10, "24p 17M(FH)"), (12, "1440x1080 12M"), (14, "VGA 3M")]),
            E("S31", "auto-slow-shutter", "자동 저속 셔터", 42, onoff()),
            E("S32", "audio-rec", "오디오 녹음", 43, onoff()),
            E("S33", "wind-noise", "바람 소리 감소", 46, onoff()),
        ]),
        ("드라이브/플래시", [
            H("S09", "drive", "드라이브 모드", 7,
              "self-timer / bracket variants carry a second stored value -> the stock picker", SHOW_DRIVE),
            E("S10", "flash-mode", "플래시 모드", 8, [(0, "플래시 끔"), (1, "자동 플래시"), (2, "필 플래시"),
                                                 (3, "저속 동조"), (5, "후막 동조")]),
            E("S11", "flash-comp", "플래시 보정", 9, ev_opts(-6, 6, 9)),
            E("S12", "red-eye", "적목 현상 감소", 12, onoff()),
        ]),
        ("초점", [
            E("S13", "focus-mode", "초점 모드", 13, [(0, "단일 AF"), (2, "연속 AF"), (4, "DMF"), (6, "수동 초점")]),
            H("S14", "focus-area", "초점 영역", 187, "Flexible Spot carries a size and a position -> stock picker",
              SHOW_FOCUS_AREA),
            E("S15", "af-illuminator", "AF 보조광", 16, [(0, "자동"), (1, "끔")]),
            H("S23", "focus-magnifier", "초점 확대", 184),
            E("S25", "lock-on-af", "Lock-on AF", 29, [(0, "끔"), (1, "켬"), (2, "켬(촬영 시작)")]),
            E("S45", "pre-af", "사전 AF", 190, onoff()),
        ]),
        ("노출/측광", [
            E("S16", "exposure-comp", "노출 보정", 20, ev_opts(-9, 9, 15)),   # the stock picker stops at 3.0 EV
            E("S17", "iso", "ISO", 21, ISO),
            E("S18", "metering", "측광 모드", 22, [(2, "멀티"), (1, "중앙"), (4, "스폿")]),
            E("S24", "high-iso-nr", "고감도 ISO NR", 28, [(1, "표준"), (2, "낮음")]),
        ]),
        ("색/효과", [
            H("S19", "white-balance", "화이트 밸런스", 23,
              "colour temperature value, fine adjustment and custom capture live in the stock picker", SHOW_WB),
            E("S20", "dro-hdr", "DRO/자동 HDR", 24, DRO),
            H("S21", "creative-style", "크리에이티브 스타일", 25,
              "style + contrast/saturation/sharpness per style -> stock picker", SHOW_STYLE),
            # S22: the group-26 Element (CustomPictureEffect::setValue) also stores 0x010706E5/EB, which
            # the stock Picture Effect screen never writes (menu/0012 s1, twin-measured) -> the stock item.
            H("S22", "picture-effect", "사진 효과", 26, "", SHOW_EFFECT),
            E("S30", "color-space", "색 공간", 41, [(0, "sRGB"), (1, "AdobeRGB")]),
        ]),
        ("얼굴/자동", [
            H("S26", "face-detect", "미소/얼굴 인식", 31, "our picker; 4-6 are the Smile Shutter sensitivities", SHOW_FACE),
            E("S27", "soft-skin", "소프트 스킨 효과", 32, [(0, "끔"), (3, "낮음"), (2, "중간"), (1, "높음")]),
            E("S28", "auto-framing", "자동 피사체 프레이밍", 33, [(0, "끔"), (1, "자동")]),
            E("S29", "steadyshot", "SteadyShot", 208, onoff()),
            H("S34", "shooting-tips", "촬영 팁 목록", 156),
        ]),
    ]),
    ("사용자 설정", 0x6f5c95, "MI_GEAR", [
        ("표시", [
            E("S35", "zebra", "제브라", 194, ZEBRA),
            E("S38", "grid-line", "격자선", 49, [(0, "3분할 격자"), (1, "정사각형 격자"),
                                              (2, "대각선+정사각형 격자"), (3, "끔")]),
            E("S39", "auto-review", "자동 리뷰", 51, [(0, "10초"), (1, "5초"), (2, "2초"), (3, "끔")]),
            H("S40", "disp-button", "DISP 버튼", 52, "multi-select list -> stock picker"),
            E("S43", "exposure-guide", "노출 설정 가이드", 215, onoff()),
            E("S44", "live-view", "Live View 표시", 56, [(0, "설정 효과 켬"), (1, "설정 효과 끔")]),
        ]),
        ("초점 보조", [
            E("S36", "mf-assist", "MF 도우미", 176, onoff()),
            E("S37", "magnifier-time", "초점 확대 시간", 167, [(0, "2초"), (1, "5초"), (2, "제한 없음")]),
            E("S41", "peaking-level", "피킹 레벨", 54, [(0, "높음"), (1, "중간"), (2, "낮음"), (3, "끔")]),
            E("S42", "peaking-color", "피킹 색상", 55, [(0, "빨강"), (1, "노랑"), (2, "흰색")]),
            H("S54", "af-micro-adj", "AF 미세 조정", 78),
        ]),
        ("조작", [
            E("S46", "zoom-setting", "줌 설정", 216, [(0, "광학 줌만"), (1, "켬: 선명한 이미지 줌"),
                                                  (2, "켬: 디지털 줌")]),
            E("S47", "release-wo-lens", "렌즈 없이 촬영", 65, [(0, "사용"), (1, "사용 안 함")]),
            E("S48", "ael-shutter", "셔터로 AEL", 68, [(2, "자동"), (0, "켬"), (1, "끔")]),
            E("S49", "self-portrait", "셀프카메라/셀프타이머", 159, onoff()),
            E("S50", "auto-image-extract", "자동 이미지 추출", 72, [(0, "자동"), (1, "끔")]),
            H("S51", "face-registration", "얼굴 등록", 76),
            # Custom Key Settings (S52) is a menu page (settings-tree node CustomFunction, no group of its own) with
            # five value items, each a CVPDM Element (menu/0012 s3.4): ? (C) button = group 222 (stores
            # 0x01070AC4), Center = 197 (0x01070678), Left = 198 (0x01070A06), Right = 199 (0x0107067A),
            # Down = 200 (0x01070AB8) -- stored bytes measured identical to the stock key page. Each key has its own value-id space; the lists below are the stock lists
            # read off the stock screen in stock order with the group value after each pick (ck2 scan). Left,
            # Right and Down offer the same 35 functions; ? adds the hold functions and the previews, Center adds
            # Standard. "Download App" opens the stock app picker in stock after the pick (menu/0012 s6).
            E("S52", "custom-key-c", "? 버튼", 222, KEY_C),
            E("S52b", "custom-key-center", "중앙 버튼", 197, KEY_CENTER),
            E("S52c", "custom-key-left", "왼쪽 버튼", 198, KEY_LRD),
            E("S52d", "custom-key-right", "오른쪽 버튼", 199, KEY_LRD),
            E("S52e", "custom-key-down", "아래쪽 버튼", 200, KEY_LRD),
            E("S53", "movie-button", "MOVIE 버튼", 108, [(0, "항상"), (1, "동영상 모드만")]),
            # Lens Comp. page (S55): its three items are CmnMRUtil model cases (no Element), set by the stock
            # page with CmnMRUtil::requestModelExecute -> same call here (menu/0012 s3.4). Auto 0 / Off 1
            # (stored values measured in the stock run M2: chromatic Auto->Off 0x01070786 00->01).
            L("S55", "lens-comp-shading", "렌즈 보정: 주변부 음영", 0x5D, 0x2D1, 0x0107078A, [(0, "자동"), (1, "끔")]),
            L("S55b", "lens-comp-chroma", "렌즈 보정: 색수차", 0x5E, 0x2D4, 0x01070786, [(0, "자동"), (1, "끔")]),
            L("S55c", "lens-comp-distortion", "렌즈 보정: 왜곡", 0x5F, 0x2D7, 0x01070787, [(0, "자동"), (1, "끔")]),
        ]),
    ]),
    ("무선", 0x3c8a5f, "MI_WIFI", [
        ("무선 기능", [
            H("S56", "send-smartphone", "스마트폰으로 보내기", 173),
            H("S57", "send-computer", "컴퓨터로 보내기", 174),
            H("S58", "view-on-tv", "TV에서 보기", 175),
            # S59: the OneTouchNFC Element has no getValue/setValue; its execProc opens the stock
            # ScalarView "custom_register / custom_key_NFC_Shooting" (menu/0012) -> the stock item.
            H("S59", "nfc", "원터치(NFC)", 213),
            E("S60", "airplane", "비행기 모드", 181, onoff()),
        ]),
        ("무선 설정", [
            H("S61", "wps-push", "WPS 푸시", 162),
            H("S62", "access-point", "액세스 포인트 설정", 164),
            H("S63", "device-name", "장치 이름 편집", 163),
            H("S64", "mac-address", "MAC 주소 표시", 161),
            H("S65", "ssid-pw-reset", "SSID/PW 재설정", 165),
            H("S66", "network-reset", "네트워크 설정 리셋", 166),
        ]),
    ]),
    ("애플리케이션", 0x8c4e83, "MI_GRID", [
        ("애플리케이션", [
            H("S67", "app-list", "애플리케이션 목록", 211),
            H("S68", "introduction", "소개", 212),
        ]),
    ]),
    ("재생", 0x3a6ea5, "MI_PLAY", [
        ("재생", [
            P("S69", "delete", "삭제", 109, [(0, "복수 이미지"), (1, "이 날짜의 전체")]),
            P("S70", "view-mode", "보기 모드", 110,
              [(8, "날짜별 보기"), (9, "폴더 보기 (정지영상)"), (10, "폴더 보기 (MP4)"), (11, "AVCHD 보기")]),
            P("S71", "image-index", "이미지 인덱스", 111, [(19, "12개 이미지"), (18, "30개 이미지")]),
            E("S72", "display-rotation", "표시 회전", 112, [(0, "자동"), (1, "수동"), (2, "끔")]),
            H("S73", "slide-show", "슬라이드 쇼", 113),
            H("S74", "rotate", "회전", 114),
            H("S75", "enlarge", "이미지 확대", 115),
            H("S76", "still-4k", "4K 정지 이미지 재생", 217),
            P("S77", "protect", "보호", 116, [(2, "복수 이미지"), (4, "이 날짜의 전체"), (3, "이 날짜의 전체 취소")]),
            P("S78", "specify-printing", "인쇄 지정", 117, [(5, "복수 이미지"), (6, "전체 해제"), (100, "인쇄 설정")]),
        ]),
    ]),
    ("설정", 0x8a6a3c, "MI_WRENCH", [
        ("표시/소리", [
            H("S79", "monitor-brightness", "모니터 밝기", 120, "Manual carries a level -2..+2 -> stock picker", SHOW_BRIGHTNESS),
            E("S80", "volume", "음량 설정", 123, VOLUME),
            E("S81", "audio-signals", "오디오 신호", 124, [(0, "켬"), (1, "끔")]),
            E("S82", "tile-menu", "타일 메뉴", 128, onoff()),
            E("S83", "delete-confirm", "삭제 확인", 129, [(0, "삭제 먼저"), (1, "취소 먼저")]),
        ]),
        ("전원/연결", [
            E("S84", "power-save", "절전 시작 시간", 132, [(0, "30분"), (1, "5분"), (2, "2분"), (3, "1분"), (5, "10초")],
              "10 s is stock group value 5"),
            E("S85", "demo-mode", "데모 모드", 135, onoff()),
            E("S86", "hdmi-resolution", "HDMI 해상도", 136, [(0, "자동"), (1, "1080p"), (2, "1080i")]),
            E("S87", "hdmi-control", "HDMI 제어", 137, onoff()),
            E("S88", "usb-connection", "USB 연결", 138, [(0, "자동"), (1, "대용량 저장"), (2, "MTP"),
                                                       (3, "PC 원격")]),
            E("S89", "usb-lun", "USB LUN 설정", 139, [(0, "멀티"), (1, "단일")]),
        ]),
        ("지역/시간", [
            # Offered set = the values isValueDisable(142, v) reports 0 for on this model (11 of the 33 in the settings
            # tree), in settings-tree order (= the stock list: ... Persian, Arabic, 繁體中文, 简体中文, 한국어, ...).
            # execProc(142) opens nothing (returns 0): language is a value item, written through setValue like stock.
            # Labels: stock shows each language in its own script; our baked UI font (KS X 1001 face, built from the
            # app's own strings) has no Arabic / Persian / Thai / simplified-Chinese / accented-Latin glyphs, so the
            # non-Korean names are written in ASCII.
            E("S90", "language", "언어", 142, [(1, "English"), (2, "Francais"), (3, "Espanol"), (8, "Portugues"),
                                               (20, "Farsi"), (19, "Arabic"), (6, "Chinese (Traditional)"),
                                               (5, "Chinese (Simplified)"), (18, "한국어"), (21, "Thai"),
                                               (24, "Bahasa Melayu")]),
            H("S91", "date-time", "날짜/시간 설정", 143),
            H("S92", "area-setting", "지역 설정", 144),
        ]),
        ("메모리 카드", [
            H("S93", "format", "포맷", 145),
            E("S94", "file-number", "파일 번호", 146, [(0, "연속"), (1, "리셋")]),
            H("S95", "select-folder", "REC 폴더 선택", 148),
            H("S96", "new-folder", "새 폴더", 150),
            E("S97", "folder-name", "폴더 이름", 151, [(0, "표준 형식"), (1, "날짜 형식")]),
            H("S98", "recover-db", "이미지 DB 복구", 152),
            H("S99", "media-info", "미디어 정보 표시", 153),
        ]),
        ("정보/초기화", [
            H("S100", "version", "버전", 154),
            H("S101", "setting-reset", "설정 리셋", 155),
        ]),
    ]),
]


def items():
    """flat list in menu order"""
    out = []
    for _c, _col, _ic, groups in CATS:
        for _g, its in groups:
            out.extend(its)
    return out


def check():
    its = items()
    sids = [i["s"] for i in its]
    assert len(sids) == len(set(sids)), "duplicate stock id"
    primary = {f"S{number:02d}" for number in range(1, 102)}
    # These two stock screens expose their child settings as separate CFW rows.
    children = {"S52b", "S52c", "S52d", "S52e", "S55b", "S55c"}
    expected = primary | children
    actual = set(sids)
    assert actual == expected, (
        f"menu inventory mismatch: missing {sorted(expected - actual)}, "
        f"unexpected {sorted(actual - expected)}"
    )
    keys = [i["key"] for i in its]
    assert len(keys) == len(set(keys)), "duplicate key"
    for i in its:
        vals = [v for v, _l in i["opts"]]
        assert len(vals) == len(set(vals)), "duplicate option value in %s" % i["key"]
    return len(its)


if __name__ == "__main__":
    rows = check()
    stock_items = sum(item["s"][1:].isdigit() for item in items())
    print(f"{rows} rows covering {stock_items} stock items")
