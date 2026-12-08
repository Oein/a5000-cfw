# subsystems — 바이너리·서브시스템 전수 분석

> a6400 커뮤니티식 **저수준 바이너리 계층** 분석의 색인. 기능별 RE(camera/display/menu…) 아래에서 각 `.ko`/`.so`/`.elf` 자체를 분석한다.

| # | 보고서 | 상태 |
|---|---|---|
| 0001 | [바이너리·서브시스템 맵](0001.%20binary-subsystem-map.md) | a6400 채널→a5000 매핑, 58 .ko + 코어 .so 원장·우선순위 |

완료 분석(이 맵이 가리키는 바이너리별 보고서):
- `dmm.ko` → [memory/0003](../memory/0003.%20dmm-ko-device-memory-manager.md)
- AVBB/MPR scene → [scene/0002](../scene/0002.%20scn-avbb-mpr-framework.md)
- `osal_uipc.ko` → [sdcom/0007](../sdcom/0007.%20osal-uipc-kernel-ipc-transport.md)
- SPICA/AVCD/sabin 엔진 blob → [imaging/0005](../imaging/0005.%20engine-firmware-blobs-sabin.md)
- 영상 커널모듈(stream/stream2/mcmn_drv/ldec) → [imaging/0006](../imaging/0006.%20video-pipeline-kernel-modules.md)

**인벤토리 현황**: 맵 행 42개 역할 확정(✅/🔶), 6개 미정. a6400 전 채널(av-cam/libmpr/libobj/dmm-ko/vcdcodec/spica/idtdmm/uxcscn/def-output) a5000 매핑 완료(def-output=libSysDef 출력PIN, inferred).
커널모듈 역할: 소스경로(`/vobs/Etools-*_131H/`)+심볼로 대부분 확정 — 저장/NAND(nand/lld/ldec/dmac/mcmn_drv), 전원(upm/liro), IPC(osal_uipc), 메모리(dmm), GUI(grm_gles/grm_ma=Guiengine), 입출력(hdmi/cec/sircs/indctr), 로깅(kikilog/osal_ulogio), 센서(compass/mag).

## 다음(진행중/예정)
- 서브에이전트: FTL 물리 리프 규약(→ boot/0008, 페이지섀도 가드용), UI 오브젝트/뷰 프레임워크(libObj/viewUnified2/CAMERA*/zakoMenuUtil → menu/).
- 이후: CAMERA*.so 엔진 래퍼 세부, idt↔dmm 연계, 남은 보조 뷰 .so.
