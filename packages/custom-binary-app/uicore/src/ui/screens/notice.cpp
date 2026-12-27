// Messages the camera shows by itself: cautions, USB connections (docs/RE/display/0018). The stock message runs
// behind this screen and decides when it closes; here are our words for it, keyed by the stock text id.
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
#include "uicore/log.h"
#include <stdio.h>
#include <string.h>

namespace uicore {
namespace {

const Color kBg     = { 0, 0, 0, 255 };
const Color kCard   = { 0x20, 0x22, 0x26, 255 };
const Color kAccent = { 0xff, 0x9a, 0x2e, 255 };
const Color kLine   = { 0xD3, 0x41, 0x00, 255 };
const Color kDim    = { 0xb9, 0xbc, 0xc0, 255 };
const Color kWhite  = { 255, 255, 255, 255 };

struct Words { unsigned id; const char *text, *more; };

const Words kMessages[] = {
    // power, heat, failures
    { 0x4e1d1, "배터리가 얼마 남지 않았습니다", 0 },
    { 0x4e40c, "배터리를 모두 사용했습니다", "곧 전원이 꺼집니다" },
    { 0x4e40d, "사용할 수 없는 배터리입니다", "맞는 배터리로 바꿔 주세요" },
    { 0x4e41e, "배터리가 부족해서 실행할 수 없습니다", 0 },
    { 0x4f1fd, "배터리가 부족해서 실행할 수 없습니다", 0 },
    { 0x4e41f, "배터리 확인 중...", 0 },
    { 0x4e422, "카메라 온도가 높습니다", "전원을 끄고 식혀 주세요" },
    { 0x4e424, "카메라에 문제가 생겼습니다", "전원을 껐다가 다시 켜 주세요" },
    { 0x4e423, "시스템에 문제가 생겼습니다", "전원을 껐다가 다시 켜 주세요" },
    { 0x4eedf, "전원을 껐다가 다시 켜 주세요", 0 },
    { 0x4f193, "알 수 없는 문제가 생겼습니다", 0 },
    { 0x4f08a, "손떨림 보정 장치에 문제가 있어 사용할 수 없습니다", "서비스 센터에 문의해 주세요" },
    // lens and accessories
    { 0x4f295, "렌즈가 연결되어 있는지 확인해 주세요", "렌즈 없이 찍으려면 메뉴에서 '렌즈 없이 촬영'을 허용하세요" },
    { 0x4f2df, "렌즈 연결을 확인해 주세요", "지원하지 않는 렌즈는 메뉴에서 동영상 촬영을 허용하세요" },
    { 0x4f2d3, "렌즈 연결을 확인해 주세요", "지원하지 않는 렌즈는 메뉴에서 사용을 허용하세요" },
    { 0x4f107, "렌즈가 접혀 있어 촬영할 수 없습니다", "렌즈를 펼쳐 주세요" },
    { 0x4e506, "렌즈를 인식하지 못했습니다", "렌즈를 다시 끼워 주세요" },
    { 0x4e5ca, "이 렌즈에서는 사용할 수 없습니다", 0 },
    { 0x4e5cd, "이 렌즈에서는 사용할 수 없습니다", "렌즈의 AF/MF 스위치로 바꿔 주세요" },
    { 0x4e2d9, "렌즈가 없어 사용할 수 없습니다", "렌즈를 끼워 주세요" },
    { 0x4e2dc, "플래시가 연결되지 않았습니다", "플래시를 끼우고 전원을 켜 주세요" },
    { 0x4e6e1, "외장 플래시를 쓰는 동안 사용할 수 없습니다", "외장 플래시를 분리해 주세요" },
    { 0x4f06f, "외장 마이크를 쓰는 동안 사용할 수 없습니다", "외장 마이크를 분리해 주세요" },
    { 0x4e823, "뷰파인더가 뜨거워 껐습니다", "잠시 식혀 주세요" },
    { 0x4e824, "뷰파인더를 인식하지 못했습니다", "다시 끼워 주세요" },
    { 0x4f574, "이 액세서리는 사용할 수 없습니다", "지원하는 액세서리인지 확인해 주세요" },
    // memory card
    { 0x4e411, "메모리 카드가 없습니다", 0 },
    { 0x4e401, "메모리 카드가 없어 재생할 수 없습니다", 0 },
    { 0x4e400, "메모리 카드가 없어 녹화할 수 없습니다", 0 },
    { 0x4e4a2, "메모리 카드가 없습니다", "사진이 들어 있는 카드를 넣어 주세요" },
    { 0x4e414, "메모리 카드에 문제가 있습니다", 0 },
    { 0x4e40f, "이 메모리 카드는 사용할 수 없습니다", 0 },
    { 0x4e6e9, "이 메모리 카드는 사용할 수 없습니다", "카드를 다시 넣은 뒤 포맷해 주세요" },
    { 0x4e4a4, "메모리 카드를 읽지 못했습니다", "카드를 다시 넣어 주세요" },
    { 0x4e417, "메모리 카드가 잠겨 접근할 수 없습니다", 0 },
    { 0x4e410, "읽기만 가능한 메모리 카드입니다", 0 },
    { 0x4e413, "메모리 카드가 잠겨 있습니다", "카드 옆의 잠금 스위치를 풀어 주세요" },
    { 0x4e416, "메모리 카드에 저장하지 못했습니다", 0 },
    { 0x4e418, "이 메모리 카드는 정상적으로 기록되지 않을 수 있습니다", 0 },
    { 0x4e42d, "메모리 카드에 남은 공간이 없습니다", 0 },
    { 0x4e1d0, "사용하던 메모리 카드를 다시 넣어 주세요", 0 },
    { 0x4e1ca, "메모리 카드 사용 중...", 0 },
    { 0x4e41c, "메모리 카드에 저장 중입니다", "저장이 끝날 때까지 기다려 주세요" },
    { 0x4f198, "메모리 카드에 저장하는 동안 사용할 수 없습니다", 0 },
    { 0x4e1d8, "폴더를 더 만들 수 없습니다", 0 },
    { 0x4ec8a, "읽기만 가능한 폴더입니다", 0 },
    { 0x4ec92, "폴더에 문제가 있습니다", 0 },
    { 0x4e6f1, "파일을 더 만들 수 없습니다", 0 },
    { 0x4e1d7, "지금 동영상 형식으로는 녹화할 수 없습니다", 0 },
    { 0x4ec6c, "이 메모리 카드에는 MP4 12M으로 녹화할 수 없습니다", 0 },
    { 0x4f161, "이 메모리 카드로는 동시 녹화를 할 수 없습니다", 0 },
    { 0x4f098, "메모리 카드 문제로 동시 녹화를 취소합니다", 0 },
    { 0x4f143, "카드 공간이 부족해 동시 녹화를 취소합니다", 0 },
    { 0x4f15b, "화질을 RAW+JPEG로 고정합니다", 0 },
    // image database
    { 0x4e488, "이미지 데이터베이스를 복구하지 못했습니다", 0 },
    { 0x4e489, "이미지 데이터베이스가 준비되지 않았습니다", 0 },
    { 0x4ec50, "이미지 데이터베이스에 문제가 있습니다", 0 },
    { 0x4e48a, "이미지 데이터베이스를 갱신하지 못했습니다", 0 },
    { 0x4e40b, "이미지 데이터베이스가 가득 찼습니다", 0 },
    { 0x4ec55, "데이터를 복구하지 못했습니다", 0 },
    // playback
    { 0x4e4a6, "표시할 수 없는 이미지입니다", 0 },
    { 0x4e4a0, "동영상 파일에 문제가 있어 재생할 수 없습니다", 0 },
    { 0x4e520, "사진이 없습니다", 0 },
    { 0x4eb1a, "동영상이 없습니다", 0 },
    { 0x4e3ff, "이미지가 없습니다", 0 },
    { 0x4e42a, "보호된 이미지입니다", 0 },
    { 0x4e429, "이 이미지는 회전할 수 없습니다", 0 },
    { 0x4e41b, "이 이미지는 확대할 수 없습니다", 0 },
    { 0x4e407, "이 이미지는 스크롤할 수 없습니다", 0 },
    { 0x4e42e, "인쇄할 수 없습니다", 0 },
    { 0x4e4ec, "바뀐 이미지가 없습니다", 0 },
    { 0x4e1c7, "선택한 이미지가 없습니다", 0 },
    { 0x4e94f, "선택한 항목이 없습니다", 0 },
    { 0x4e833, "이 보기 방식은 선택할 수 없습니다", 0 },
    { 0x4e5a0, "지금 인쇄 설정에서는 사용할 수 없습니다", 0 },
    { 0x4f0bb, "복사하지 못했습니다", 0 },
    { 0x4f492, "AVCHD 동영상에는 사용할 수 없습니다", 0 },
    { 0x4f3ef, "AVCHD 보기에서는 사용할 수 없습니다", 0 },
    { 0x4f53a, "4K TV에 연결되었습니다", "사진 재생 중 아래 버튼을 누르면 4K로 재생합니다" },
    { 0x4f554, "4K 사진 재생 중에는 사용할 수 없습니다", 0 },
    // shooting
    { 0x4e1bf, "파노라마를 촬영하지 못했습니다", "화살표 방향으로 똑바로 움직여 주세요" },
    { 0x4e1c0, "파노라마를 촬영하지 못했습니다", "카메라를 더 천천히 움직여 주세요" },
    { 0x4e1c1, "파노라마를 촬영하지 못했습니다", "카메라를 더 빨리 움직여 주세요" },
    { 0x4e1d4, "이미지 처리 중...", "잠시 기다려 주세요" },
    { 0x4eddb, "동영상은 MOVIE 버튼으로 녹화합니다", "동영상 모드에서는 사진을 찍을 수 없습니다" },
    { 0x4f137, "지금 녹화 방식에서는 촬영할 수 없습니다", 0 },
    { 0x4f0b9, "이 형식으로 녹화하는 동안 카메라 화면은 꺼집니다", 0 },
    { 0x4e84a, "얼굴 선택을 해제했습니다", 0 },
    { 0x4f3f4, "록온 AF를 해제했습니다", 0 },
    { 0x4e854, "얼굴을 등록하지 못했습니다", "다시 촬영해 주세요" },
    { 0x4f5fd, "얼굴을 찾지 못했습니다", 0 },
    { 0x4f5ff, "녹화 가능한 시간을 모두 사용했습니다", 0 },
    { 0x4eca0, "잠갔습니다", 0 },
    { 0x4eca1, "잠금을 풀었습니다", 0 },
    { 0x4efdd, "NTSC로 동작 중입니다", 0 },
    // a function that is not available now
    { 0x4e4d7, "지금은 사용할 수 없는 기능입니다", 0 },
    { 0x4e435, "이 촬영 모드에서는 사용할 수 없습니다", 0 },
    { 0x4ed82, "이 촬영 모드에서는 사용할 수 없습니다", "프리미엄 자동이 아닌 모드로 바꿔 주세요" },
    { 0x4e432, "이 촬영 모드에서는 사용할 수 없습니다", "P/A/S/M 모드에서 사용할 수 있습니다" },
    { 0x4e433, "이 촬영 모드에서는 사용할 수 없습니다", "P/A/S 모드에서 사용할 수 있습니다" },
    { 0x4f12f, "이 촬영 모드에서는 사용할 수 없습니다", "S/M 모드에서 사용할 수 있습니다" },
    { 0x4f0d2, "이 촬영 모드에서는 사용할 수 없습니다", "A/M 모드에서 사용할 수 있습니다" },
    { 0x4ed40, "이 촬영 모드에서는 사용할 수 없습니다", "P/A/S/M과 자동 모드에서 사용할 수 있습니다" },
    { 0x4e965, "동영상 모드에서는 사용할 수 없습니다", "사진 모드로 바꿔 주세요" },
    { 0x4edd5, "사진 모드에서는 사용할 수 없습니다", "동영상 모드로 바꿔 주세요" },
    { 0x4ec05, "지금 크리에이티브 스타일에서는 사용할 수 없습니다", "'표준'에서 사용할 수 있습니다" },
    { 0x4e2d7, "스마일 셔터를 쓰는 동안 사용할 수 없습니다", "스마일 셔터를 꺼 주세요" },
    { 0x4f06d, "지금 초점 영역에서는 사용할 수 없습니다", "'플렉시블 스팟'이나 '존'에서 사용할 수 있습니다" },
    { 0x4f108, "오디오 녹음이 꺼져 있어 사용할 수 없습니다", "오디오 녹음을 켜 주세요" },
    { 0x4f478, "디지털 줌을 쓰는 동안 사용할 수 없습니다", "디지털 줌을 꺼 주세요" },
    { 0x4f3fd, "비행기 모드에서는 사용할 수 없습니다", "비행기 모드를 꺼 주세요" },
    { 0x4f3db, "Fn 메뉴에 등록된 기능이 없습니다", "메뉴에서 기능을 등록해 주세요" },
    { 0x4ed3b, "AF/MF 컨트롤을 쓰는 동안 사용할 수 없습니다", "AF/MF 컨트롤을 해제해 주세요" },
    { 0x4f0d0, "지금 ISO 설정에서는 사용할 수 없습니다", "ISO AUTO에서 사용할 수 있습니다" },
    { 0x4f407, "록온 AF를 쓰는 동안 사용할 수 없습니다", "록온 AF를 끝내 주세요" },
    { 0x4f582, "노출 보정이 0일 때 사용할 수 있습니다", 0 },
    { 0x4f615, "메모리 카드가 없어 GPS 기록을 저장할 수 없습니다", 0 },
    { 0x4f5f5, "카드 공간이 부족해 GPS 기록을 저장할 수 없습니다", 0 },
    { 0x4f5f9, "GPS 기록을 지워 주세요", 0 },
    { 0x4f61a, "GPS가 꺼져 있어 사용할 수 없습니다", "GPS를 켜 주세요" },
};

// The same messages for a second card slot, which this body does not have.
const unsigned short kSlot2[][2] = {            // low 16 bits
    { 0xf1ed, 0xe40f }, { 0xf1f6, 0xe4a4 }, { 0xf1d5, 0xe417 }, { 0xf1eb, 0xe400 }, { 0xf1e5, 0xe1d7 }, { 0xf1e9, 0xe40b },
    { 0xf1da, 0xec6c }, { 0xf1cf, 0xe410 }, { 0xf1c4, 0xe413 }, { 0xf1d4, 0xe42d }, { 0xf1c6, 0xf161 }, { 0xf1ee, 0xf098 },
    { 0xf1f2, 0xf143 }, { 0xf1ce, 0xe416 }, { 0xf1de, 0xe418 }, { 0xf1e1, 0xe411 },
};

// Names of functions and values in "not available because <function> is <value>".
struct Name { unsigned id; const char *text; };
const Name kNames[] = {
    { 0x4f60b, "GPS 로그 기록" }, { 0x4f253, "초점 모드" }, { 0x4e1b0, "오디오 녹음" }, { 0x4eceb, "디지털 줌" }, { 0x4ecf7, "줌" },
    { 0x4e78f, "드라이브 모드" }, { 0x4e107, "스마일 셔터" }, { 0x4ef3d, "셔터 속도" }, { 0x4f4cd, "시네마톤" }, { 0x4e3f2, "촬영 모드" },
    { 0x4e78d, "화이트 밸런스" }, { 0x4e821, "스마트 텔레컨버터" }, { 0x4e63e, "장면 선택" }, { 0x4f2bc, "Eye-Start AF" },
    { 0x4ee5e, "얼굴 인식" }, { 0x4e555, "초점 영역" }, { 0x4e792, "DRO/자동 HDR" }, { 0x4e78c, "ISO" }, { 0x4e15c, "SteadyShot" },
    { 0x4e608, "파노라마 크기" }, { 0x4e5be, "사진 효과" }, { 0x4f2c2, "반셔터 AF" }, { 0x4f2f0, "사용자 키 설정" }, { 0x4f2c6, "종횡비" },
    { 0x4f2bd, "화질" }, { 0x4e794, "플래시 모드" }, { 0x4f165, "터치 셔터" }, { 0x4f4e0, "위상차 검출 AF" }, { 0x4f2c5, "파일 형식" },
    { 0x4eeef, "녹화 모드" }, { 0x4ef6d, "셀프 촬영" }, { 0x4efa6, "PC 원격" },
    { 0x4f504, "끔" }, { 0x4e109, "끔" }, { 0x4e82e, "켬" }, { 0x4e153, "켬" }, { 0x4e10a, "자동" }, { 0x4f4f8, "자동" }, { 0x4e117, "DMF" },
    { 0x4e7fd, "DRO 브래킷" }, { 0x4e0fd, "연속 브래킷" }, { 0x4e7fc, "단일 브래킷" }, { 0x4efbf, "WB 브래킷" }, { 0x4ec58, "BULB" },
    { 0x4e799, "텔레 줌 연속 AE" }, { 0x4e13b, "사용자 설정" }, { 0x4e0f4, "연속 촬영" }, { 0x4e50f, "셀프타이머(연속)" },
    { 0x4e3f8, "셀프타이머" }, { 0x4e0f7, "속도 우선 연속 촬영" }, { 0x4e86d, "동영상" }, { 0x4f4ac, "해변" }, { 0x4eff3, "불꽃놀이" },
    { 0x4ef2f, "고감도" }, { 0x4f503, "조리개 우선" }, { 0x4e0e5, "조리개 우선" }, { 0x4e643, "풍경" }, { 0x4f4f0, "수동 노출" },
    { 0x4e0e7, "수동 노출" }, { 0x4f648, "사진 창작" }, { 0x4e640, "인물" }, { 0x4f50b, "프로그램 자동" }, { 0x4e0e4, "프로그램 자동" },
    { 0x4f50a, "셔터 우선" }, { 0x4e0e6, "셔터 우선" }, { 0x4f4b7, "눈" }, { 0x4e646, "야경" }, { 0x4e63f, "스위프 파노라마" },
    { 0x4f47e, "스포츠 촬영" }, { 0x4e3cc, "흔들림 감소" }, { 0x4e0e3, "인텔리전트 자동" }, { 0x4eda9, "프리미엄 자동" },
    { 0x4f55b, "배경 흐림" }, { 0x4f4d5, "역광 보정 HDR" }, { 0x4e61d, "연속 촬영 우선 AE" }, { 0x4f005, "음식" },
    { 0x4e0f1, "손으로 들고 야경 촬영" }, { 0x4e642, "매크로" }, { 0x4eee2, "반려동물" }, { 0x4f46c, "피부 보정" }, { 0x4e641, "스포츠" },
    { 0x4e644, "일몰" }, { 0x4e645, "야간 인물" }, { 0x4e075, "자동 AF" }, { 0x4e076, "연속 AF" }, { 0x4efae, "고급 연속 AF" },
    { 0x4e074, "단일 AF" }, { 0x4e111, "플렉시블 스팟" }, { 0x4e118, "수동 초점" }, { 0x4f482, "반수동" }, { 0x4e13e, "자동 HDR" },
    { 0x4e6a5, "다중 프레임 NR" }, { 0x4f517, "인텔리전트 액티브" }, { 0x4f469, "360°" }, { 0x4ef28, "1:1" }, { 0x4e726, "16:9" },
    { 0x4e725, "3:2" }, { 0x4e124, "RAW+JPEG" }, { 0x4e123, "RAW" }, { 0x4e103, "자동 발광" }, { 0x4e102, "발광 금지" },
    { 0x4e106, "후막 동조" }, { 0x4e00a, "무선" }, { 0x4ef6a, "메모리 불러오기" }, { 0x4e12a, "AVCHD" }, { 0x4e12b, "MP4" },
    { 0x4ef06, "분류(JPEG/RAW)" },
};

const Words *wordsOf(unsigned id) {
    for (unsigned i = 0; i < sizeof kSlot2 / sizeof kSlot2[0]; ++i)
        if ((id & 0xffff) == kSlot2[i][0]) id = 0x40000 | kSlot2[i][1];
    for (unsigned i = 0; i < sizeof kMessages / sizeof kMessages[0]; ++i)
        if (kMessages[i].id == id) return &kMessages[i];
    return 0;
}

const char *nameOf(unsigned id) {
    for (unsigned i = 0; i < sizeof kNames / sizeof kNames[0]; ++i)
        if (kNames[i].id == id) return kNames[i].text;
    return 0;
}

Action g_after = ACT_NONE;           // MENU or PLAY pressed on a message: done once it has closed

class NoticeScreen : public Screen {
public:
    NoticeScreen(const Notice &n, bool overShooting) : n_(n), overShooting_(overShooting), dirty_(true) {}
    const char *title() const { return n_.kind == Notice::COMPUTER_APP ? "APP_NOTICE" : "NOTICE"; }
    bool wantsFrame() const { return dirty_; }

    void update(App &app) {
        Notice now;
        if (n_.kind == Notice::COMPUTER_APP) return;         // ours alone: no stock view behind it
        if (!app.camera()->notice(&now)) { app.popScreen(); return; }
        if (now.kind != n_.kind || now.code != n_.code || now.arg != n_.arg || now.row != n_.row) { n_ = now; dirty_ = true; }
    }
    // The stock message behind this screen gets the keys. As on stock, MENU and PLAY also do their own work.
    void onAction(Action a, int value, App &app) {
        if (n_.kind == Notice::COMPUTER_APP) {
            if (value == 1 && a != ACT_SHUTTER_HALF) app.popScreen();
            return;
        }
        if (value == 1 && n_.kind == Notice::CAUTION && overShooting_ && (a == ACT_MENU || a == ACT_PLAYBACK)) g_after = a;
    }

    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        dirty_ = false;
        c.clear(overShooting_ && !n_.dark ? rgba(0, 0, 0, 0) : kBg);
        if (n_.kind == Notice::RECOVERY) { drawRecovery(c, g); return; }
        c.fillRect(LX(48), 118, LX(805) - LX(48), 226, kCard);
        c.fillRect(LX(48), 118, 6, 226, kLine);
        char line1[96], line2[128];
        const char *head = "주의", *text = line1, *more = 0;
        line1[0] = 0;
        if (n_.kind == Notice::CAUTION) {
            const Words *w = wordsOf(n_.text[0]);
            const char *what = nameOf(n_.text[1]), *value = nameOf(n_.text[2]);
            if (n_.type == 28) {
                text = "지금은 사용할 수 없습니다";
                if (what && value) { snprintf(line2, sizeof line2, "현재 설정: %s '%s'", what, value); more = line2; }
            } else if (w) { text = w->text; more = w->more; }
            else {
                snprintf(line1, sizeof line1, "카메라에서 알림이 있습니다");
                snprintf(line2, sizeof line2, "알림 번호 %X", n_.code);
                more = line2;
            }
        } else if (n_.kind == Notice::USB) {
            head = "USB";
            text = n_.arg == 2 ? "컴퓨터가 메모리 카드를 사용하고 있습니다" : n_.arg == 4 ? "컴퓨터에서 카메라를 조작하고 있습니다" : "컴퓨터에 연결되어 있습니다";
            more = "연결을 끝내려면 컴퓨터에서 장치를 꺼낸 뒤 케이블을 뽑아 주세요";
        } else if (n_.kind == Notice::COMPUTER_APP) {
            head = "안내";
            text = "컴퓨터용 프로그램 PlayMemories Home을 받을 수 있습니다";
            more = "www.sony.net/pm";
        } else {
            head = "안내";
            text = n_.arg == 1 ? "카메라가 메모리 카드에서 작업하고 있습니다" : n_.arg == 2 ? "카메라가 확인을 기다리고 있습니다" : "잠시 기다려 주세요";
            if (n_.arg) more = n_.arg == 1 ? "전원을 끄지 마세요. 화면이 계속 남아 있으면 ●를 누르세요" : "반셔터를 누르면 촬영으로 돌아갑니다";
        }
        g.text(c, GF_UI_20, LX(80), 156, head, kAccent, false);
        g.text(c, fit(g, text), LX(80), 214, text, kWhite, false);
        if (more) g.text(c, fit(g, more) == GF_UI_19 ? GF_UI_19 : GF_UI_20, LX(80), 254, more, kDim, false);
        if ((n_.kind == Notice::CAUTION && !n_.seconds && n_.type != 9) || n_.kind == Notice::COMPUTER_APP)
            g.text(c, GF_UI_20, LX(80), 318, "버튼을 누르면 닫힙니다", kDim, false);
    }

private:
    // Recovery of an interrupted recording: the questions of the stock view, whose state and selected row we show.
    void drawRecovery(Canvas &c, const Gfx &g) const {
        static const char *const kAsk[3][2] = {
            { "카드에 저장이 끝나지 않은 데이터가 있습니다. 복구할까요?", 0 },
            { "복구를 시작할까요?", "다른 기기에서 추가하거나 고친 데이터는 손상될 수 있습니다" },
            { "복구를 그만둘까요?", "저장이 끝나지 않은 데이터를 잃을 수 있습니다" },
        };
        g.text(c, GF_UI_27, LX(24), 40, "데이터 복구", kWhite, false);
        c.fillRect(LX(24), 54, LX(829) - LX(24), 2, kLine);
        if (n_.arg < 1 || n_.arg > 3) {
            g.text(c, GF_UI_26, LX(48), 200, "데이터 복구 중...", kDim, false);
            return;
        }
        const char *const *ask = kAsk[n_.arg - 1];
        g.text(c, fit(g, ask[0]), LX(48), 130, ask[0], kWhite, false);
        if (ask[1]) g.text(c, GF_UI_20, LX(48), 166, ask[1], kDim, false);
        const char *const rows[2] = { "확인", "취소" };
        for (int i = 0; i < 2; ++i) {
            const bool on = n_.row == i;
            c.fillRect(LX(48), 220 + i * 58, LX(805) - LX(48), 50, on ? kLine : kCard);
            g.text(c, GF_UI_26, LX(72), 254 + i * 58, rows[i], on ? kWhite : kDim, false);
        }
    }
    static int fit(const Gfx &g, const char *s) {
        const int room = LX(805) - LX(80) - 12;
        return g.textWidth(GF_UI_26, s) <= room ? GF_UI_26 : g.textWidth(GF_UI_20, s) <= room ? GF_UI_20 : GF_UI_19;
    }
    Notice n_;
    bool overShooting_, dirty_;
};

} // namespace

Screen *createComputerAppNotice() {
    Notice n;
    n.kind = Notice::COMPUTER_APP;
    return new NoticeScreen(n, false);
}

void noticeService(App &app) {
    Notice n;
    if (!app.camera() || !strcmp(app.topTitle(), "NOTICE")) return;
    const bool overShooting = !strcmp(app.topTitle(), "SHOOTING");
    if (!app.camera()->notice(&n)) {
        const Action a = g_after;
        g_after = ACT_NONE;
        if (a != ACT_NONE && overShooting) app.injectAction(a, 1);
        return;
    }
    g_after = ACT_NONE;
    logf("notice: shown (kind %d, code 0x%x)", n.kind, n.code);
    app.pushScreen(new NoticeScreen(n, overShooting));
}

} // namespace uicore
