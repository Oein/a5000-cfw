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

## 다음
맵 §4 우선순위대로: stream/mcmn_drv(영상 파이프·sabin 적재 주체) → ldec → 잔여 커널모듈 → `def-output`·`idt↔dmm` 규명.
