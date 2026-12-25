#pragma once
#include <string.h>

namespace uicore {

// English option labels for the built-in ASCII font. The generated Korean
// catalog remains the source of option order, identifiers and native values.
inline const char *menuPickerEnglish(const char *label) {
    const unsigned char *p = reinterpret_cast<const unsigned char *>(label);
    while (*p && *p < 0x80) ++p;
    if (!*p) return label;

    static const struct {
        const char *ko, *en;
    } labels[] = {
        { "10초", "10 sec" }, { "12개 이미지", "12 images" }, { "1분", "1 min" },
        { "2분", "2 min" }, { "2초", "2 sec" }, { "30개 이미지", "30 images" },
        { "30분", "30 min" }, { "3분할 격자", "Rule of thirds" }, { "5분", "5 min" },
        { "5초", "5 sec" }, { "AEL 전환", "AEL toggle" }, { "AEL 지속", "AEL hold" },
        { "AF 켬", "AF On" }, { "AF/MF 컨트롤 고정", "AF/MF control hold" },
        { "AF/MF 컨트롤 전환", "AF/MF control toggle" }, { "AVCHD 보기", "AVCHD View" },
        { "D-R 최적화: Lv1", "DRO Lv1" }, { "D-R 최적화: Lv2", "DRO Lv2" },
        { "D-R 최적화: Lv3", "DRO Lv3" }, { "D-R 최적화: Lv4", "DRO Lv4" },
        { "D-R 최적화: Lv5", "DRO Lv5" }, { "D-R 최적화: 자동", "DRO Auto" },
        { "DRO/자동 HDR", "DRO / Auto HDR" }, { "PC 원격", "PC Remote" },
        { "광학 줌만", "Optical zoom only" }, { "끔", "Off" }, { "날짜 형식", "Date format" },
        { "날짜별 보기", "Date View" }, { "낮음", "Low" }, { "노랑", "Yellow" },
        { "노출 보정", "Exposure compensation" }, { "높음", "High" }, { "눈금표시", "Grid lines" },
        { "다운로드 앱", "Download apps" }, { "다중 프레임 NR", "Multi-frame NR" },
        { "단일", "Single" }, { "단일 AF", "Single-shot AF" },
        { "대각선+정사각형 격자", "Diagonal + square grid" },
        { "대용량 저장", "Mass Storage" }, { "동영상 모드만", "Movie mode only" },
        { "드라이브 모드", "Drive Mode" }, { "리셋", "Reset" }, { "마이 스타일", "Creative Style" },
        { "멀티", "Multi" }, { "모니터 밝기", "Monitor brightness" },
        { "미소/얼굴 인식", "Smile / Face Detection" }, { "복수 이미지", "Multiple Images" },
        { "빨강", "Red" }, { "사용", "Enable" }, { "사용 안 함", "Disable" },
        { "사진 효과", "Picture Effect" }, { "삭제 먼저", "Delete first" },
        { "설정 효과 끔", "Setting Effect Off" }, { "설정 효과 켬", "Setting Effect On" },
        { "설정되지 않음", "Not assigned" }, { "소프트 스킨 효과", "Soft Skin Effect" },
        { "수동", "Manual" }, { "수동 초점", "Manual Focus" },
        { "스마트폰으로 보내기", "Send to Smartphone" }, { "스팟 AEL 전환", "Spot AEL toggle" },
        { "스팟 AEL 지속", "Spot AEL hold" }, { "스폿", "Spot" }, { "아래", "Down" },
        { "애플리케이션 목록", "Application List" }, { "연속", "Series" },
        { "연속 AF", "Continuous AF" }, { "오른쪽", "Right" }, { "와이드", "Wide" },
        { "왼쪽", "Left" }, { "위", "Up" }, { "이 날짜의 전체", "All on this date" },
        { "이 날짜의 전체 취소", "Unprotect all on date" },
        { "이 폴더의 전체", "All in this folder" },
        { "이 폴더의 전체 취소", "Unprotect all in folder" },
        { "이미지 크기", "Image Size" }, { "인쇄 설정", "Print Setting" }, { "자동", "Auto" },
        { "자동 HDR: 1.0EV", "Auto HDR 1.0 EV" }, { "자동 HDR: 2.0EV", "Auto HDR 2.0 EV" },
        { "자동 HDR: 3.0EV", "Auto HDR 3.0 EV" }, { "자동 HDR: 4.0EV", "Auto HDR 4.0 EV" },
        { "자동 HDR: 5.0EV", "Auto HDR 5.0 EV" }, { "자동 HDR: 6.0EV", "Auto HDR 6.0 EV" },
        { "자동 HDR: 자동", "Auto HDR" }, { "자동 프레이밍", "Auto Framing" },
        { "자동 플래시", "Auto Flash" }, { "저속 동조", "Slow Sync" },
        { "전체 해제", "Clear all" }, { "정사각형 격자", "Square grid" }, { "제브라 패턴", "Zebra" },
        { "제한 없음", "No limit" }, { "조리개 미리보기", "Aperture Preview" }, { "종횡비", "Aspect Ratio" },
        { "중간", "Mid" }, { "중앙", "Center" }, { "초점 모드", "Focus Mode" },
        { "초점 영역", "Focus Area" }, { "초점 확대", "Focus Magnifier" },
        { "초점부분확대", "Focus Magnifier" }, { "촬영 결과 미리보기", "Shot Result Preview" },
        { "촬영 모드", "Shoot Mode" }, { "취소 먼저", "Cancel first" },
        { "측광 모드", "Metering Mode" }, { "카메라 내장 설명서", "In-Camera Guide" },
        { "켬", "On" }, { "켬(촬영 시작)", "On (starts shooting)" },
        { "켬: 디지털 줌", "Digital Zoom" }, { "켬: 선명한 이미지 줌", "Clear Image Zoom" },
        { "파인", "Fine" }, { "폴더 보기 (MP4)", "Folder View (MP4)" },
        { "폴더 보기 (정지영상)", "Folder View (Stills)" },
        { "표준", "Standard" }, { "표준 형식", "Standard format" }, { "플래시 끔", "Flash Off" },
        { "플래시 모드", "Flash Mode" }, { "플래시 보정", "Flash Compensation" },
        { "피킹 레벨", "Peaking Level" }, { "피킹 색상", "Peaking Color" }, { "필 플래시", "Fill Flash" },
        { "한국어", "Korean" }, { "항상", "Always" }, { "화이트 밸런스", "White Balance" },
        { "화질", "Quality" }, { "후막 동조", "Rear Sync" }, { "흰색", "White" },
    };
    for (unsigned i = 0; i < sizeof labels / sizeof labels[0]; ++i)
        if (!strcmp(label, labels[i].ko)) return labels[i].en;
    return 0;
}

} // namespace uicore
