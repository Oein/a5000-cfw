# subsystems — 바이너리·서브시스템 전수 분석

> a6400 커뮤니티식 **저수준 바이너리 계층** 분석의 색인. 기능별 RE(camera/display/menu…) 아래에서 각 `.ko`/`.so`/`.elf` 자체를 분석한다.

| # | 보고서 | 상태 |
|---|---|---|
| 0001 | [바이너리·서브시스템 맵](0001.%20binary-subsystem-map.md) | a6400 채널→a5000 매핑, 58 .ko + 코어 .so 원장·우선순위 |

진행중(서브에이전트): `dmm.ko`(→ memory/0003), AVBB/MPR scene(→ scene/0002).

## 다음
맵 §4 우선순위대로: osal_uipc → stream/mcmn → ldec → 미확인 채널(def-output/vcdcodec/spica/idtdmm) 규명.
