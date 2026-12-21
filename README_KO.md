# a5000-cfw (한국어)

> 이 문서는 [`README.md`](README.md)의 **한글판**입니다. 저장소에서 한국어로 유지되는 유일한 문서이며, 나머지 모든 문서는 영어로 작성합니다(프로젝트 규칙, [`CLAUDE.md`](CLAUDE.md) 참조).

Sony **α5000 (ILCE-5000)** 의 기본 카메라 UI를 더 단순한 커스텀 UI로 바꾸는 프로젝트. 사이드 앱이 아니라 **기본 카메라 경험 자체**를 교체하는 것을 목표로 하며, 순정의 **모든 기능·옵션은 100% 보존**하고 Sony의 영상/엔진 처리는 그대로 둡니다. 모든 실험은 **벽돌 위험 0**(RAM-only·가역) 원칙 아래 진행합니다.

> 프로젝트 전반·규칙은 [`CLAUDE.md`](CLAUDE.md), 방향/다음은 [`docs/AI_DOCS/0002.TODO.md`](docs/AI_DOCS/0002.TODO.md).

## Progress

![Sony a5000 프로젝트 진행도](docs/assets/re-progress.svg)

## 구조 (monorepo)
```
packages/
  emulator/            QEMU sony-a5000 머신 — 안전한 실험장
  android-app/         트랙 A: ILCE Remote 포크 (UI 설계 검증용 Android 앱)
  custom-binary-app/   트랙 B(주력): im.elf에 주입하는 네이티브 커스텀 UI (route-b)
  custom-firmware/     im.elf 없는 교체형 CFW (QEMU)
  mobile-remote/       CFW 짝 스마트폰 앱 (iOS 우선 + Android, Expo) — mock 카메라로 실기 없이 개발
  tools/               서드파티 체크아웃 + 운영 스크립트
  data/                ⚠️ Sony 독점 자료·기기 백업·디컴파일 — 비공개(README만 추적)
docs/
  AI_DOCS/             개발 가이드·방향/TODO
  RE/                  역설계 보고서 (카테고리별 + 전역 README)
```

## 상태

카드형 CFW와 `im.elf` 없는 교체형 CFW가 QEMU에서 동작합니다. 검증한 기능과 남은 항목은 [검증 기록](docs/verification.md)에 정리했습니다.

카드형 CFW는 8GiB와 32GiB FAT32 카드에서 최초 등록, 촬영, 콜드 부팅 후 재진입을 검증했습니다. 설정 이미지가 두 구간으로 나뉜 8GiB 카드는 NAND 가드가 시작되기 전에 거부됐습니다. [8GiB 검증 기록](docs/RE/boot/0029.%20card-cfw-final-acceptance-emulator.md#release-card-cfw-on-an-8-gib-fat32-sdhc-fixture) · [32GiB 검증 기록](docs/RE/boot/0029.%20card-cfw-final-acceptance-emulator.md#release-card-cfw-on-a-32-gib-fat32-fixture)
카드 생성 도구의 128GiB exFAT 구성에서도 네이티브 촬영과 콜드 부팅 후 기존 오버레이 재사용을 검증했습니다. [128GiB 검증 기록](docs/RE/boot/0029.%20card-cfw-final-acceptance-emulator.md#release-card-cfw-on-a-128-gib-exfat-fixture)

등록된 FAT32 또는 exFAT 카드가 빠진 상태에서 전원 OFF가 거부돼도, 같은 카드를 다시 꽂으면 교체형 CFW에서 기존 emuNAND 세션을 복구할 수 있습니다. emuNAND가 카드의 일치 여부와 파일시스템 소유권을 확인한 뒤 접근을 복구합니다. FAT32에서는 복귀 후 촬영까지 검증했습니다.

## 빌드하려면
이 레포는 **코드와 공개 안전 문서만** 포함합니다. 펌웨어 원본·디컴파일·NAND 백업·크로스 sysroot 등 **Sony 파생/기기 비공개 데이터는 `packages/data/`에 로컬로 직접 생성**해야 합니다(절차: `docs/AI_DOCS/0001.LOCAL_DEV_GUIDE.md`, `packages/data/README.md`). 트랙 B 빌드: `cd packages/custom-binary-app && ./build.sh a5000-inproc`.

## 라이선스 / 주의
Sony 펌웨어 바이너리·디컴파일 산출물은 이 레포에 포함되지 않습니다(저작권). 역설계 문서는 동작 설명과 오프셋 인용만 담습니다. 본인 소유 기기에서, 본인 책임 하에만 사용하세요.
