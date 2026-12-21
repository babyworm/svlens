# svlens 개선 방향 (E1–E5 근거, 우선순위순)

작성: 2026-12-21. 근거 숫자는 results.md 참조. 패치는 로컬 검증 후 파일로만 남김(푸시 금지).

## P0. async FIFO 하류 추적 폭발 억제 — 오탐 52%의 원인

- 근거: top_earlgrey VIOLATION 10,045건 중 소스 1개(async FIFO storage)가 5,220건.
  FIFO를 통과한 신호를 전부 독립 교차로 다시 세는 구조가 문제.
- 개선안: async FIFO/gray 포인터 동기화를 인식하면 그 하류 신호를 "동기화 완료"로
  전파해 재교차로 세지 않기. 최소안으로는 소스 단위 그룹핑 리포트
  (행 5,220건 → 구조 1건으로 접기)만 해도 체감 오탐이 크게 준다.
- 예상 효과: VIOLATION 행 수 절반 이하, 오탐률 대폭 개선. DAC 슬라이드
  "waiver 패턴 1개로 절반"을 "도구가 스스로 접는다"로 바꿀 수 있음.
- 난이도: 중. FIFO 인식 정확도가 새 오탐/미탐을 만들 수 있어 픽스처 쌍 필수.

## P1. 재수렴 검사를 비트 단위로 기본 승격 — CAUTION 비례 증가 제거

- 근거: 독립 2FF N개 → CAUTION N개 (E1/E3 재현). 도메인 쌍 그룹핑이 원인.
  비트 단위 검사(--extended-checks)는 같은 설계에서 0건.
- 개선안: detectBitReconvergence를 기본 모드로 승격하고 도메인 쌍 그룹핑 제거.
  extended 전체 승격은 Rdc CAUTION 폭증(918→49,562) 때문에 불가하므로
  재수렴 검사만 분리 승격. Ac_cdc04 wide-bus도 버스 단위 그룹핑.
- 검증: reconvergence-default.patch 로컬 적용해 전후 비교 (아래 패치 절).
- 예상 효과: 깨끗한 설계에서 CAUTION 노이즈 제거, E2 재수렴 뮤턴트 검출 유지 여부 확인 필요.

## P2. 심각도 정책 재검토 — CAUTION 검출 17/50이 CI를 통과함

- 근거: E2 검출 48/50 중 17개는 CAUTION만. --strict 없이는 게이트 통과.
  comb-before/wide-bus/reset 누락은 실무에서 위반급인 경우가 많음.
- 개선안: 규칙별 기본 심각도 상향 검토 또는 --strict를 CI 권장 기본값으로 문서화.
  단 E1 CAUTION 오탐 88%라 무조건 상향하면 노이즈 폭증 → P0/P1 이후에 판단.
- 예상 효과: 검출률 주장(96%)과 실제 게이트 동작(62%)의 간극 해소.

## P3. 준정적/동기분주 신호 처리 — 오탐 2,270건

- 상태 (2026-12-21, 반복 개선 7회차): **generated-clock 선언 경로 검증·수정**.
  divide_by=1 선언 복사본(root/peri/powerup 게이트 가지)을 master와 같은
  클럭으로 취급해, 전 가지 선언 시 CAUTION 폭발(27,455) 없이 io 계열
  VIOLATION 1,413건이 related CAUTION으로 내려감(top_earlgrey V 10,045→8,632,
  C 951→2,360). 벤치 SDC는 bench/opentitan/constraints/top_earlgrey_generated.sdc.
  준정적 태깅은 미착수(Ac_cdc12 힌트+waiver 제안 수준 유지).
- 상태 (2026-12-21, 반복 개선 8회차): **related-clock Ac_cdc02 라벨 오해 수정**.
  조합 로직이 있는 related/exclusive CAUTION(동기화기 없음)이 "logic before
  sync FF"인 Ac_cdc02로 덮어써져 클럭 관계와 Ac_cdc08 힌트가 사라지던 것을,
  Ac_cdc01 규칙·권고를 유지하고 로직은 부차적 glitch 위험으로 명시하도록 변경.
  generated SDC top_earlgrey에서 1,413건이 Ac_cdc02→Ac_cdc01로 이동하고
  V 8,632·C 2,360·I 171,642 총량은 불변(카테고리 변화 0).
- 근거: prim_subreg 등 SW 설정·준정적 신호와 동기 분주 클럭 도메인이 오탐 대량 발생.
- 개선안: SDC generated clock 선언 반영(E1에서 미시험), 준정적 신호 주석/waiver
  패턴 자동 제안. 선언 신뢰 한계(E5)를 문서에 명시.
- 예상 효과: OpenTitan급 설계에서 waiver 패턴 수 감소.

## P4. 계층 깊이 ≥32 조용한 미탐 수정

- 근거: E3 깊이 32부터 교차가 보고서에서 사라지고 exit 0. stderr 경고만 있음.
- 개선안: 깊이 한계 도달 시 exit code/보고서 플래그로 명시적 실패 처리.
  조용한 미탐은 도구 신뢰에 가장 치명적.
- 난이도: 하. 예상 효과: 한계 슬라이드를 "수정 완료"로 전환 가능.

## P5. 포트 경계 조합 fanout 검출을 기본 모드로

- 근거: E2 미검출 1건(q = s2 & qa)이 --extended-checks에서만 검출.
- 개선안: 해당 검사만 분리 승격(P1과 같은 패턴). Rdc 폭증과 분리 가능한지 확인.

## P6. 커버리지 빈칸 보강 (E5)

- 상태 (2026-12-21, 반복 개선 6회차): **골든 쌍 완료** (픽스처 81–90,
  러너 `expected_rules` 고정). 그 과정에서 버스 형태로 건너는 포인터에는
  Ac_cdc07이 도달 불가능하던 것을 수정(버스 교차는 AsyncFIFO/GrayCode
  라벨을 받지 못하고, wrap 비교는 fanin이 아닌 load 조건에 있음).
- Ac_cdc07–10, 12 골든 긍정/부정 쌍 추가 (현재 단위 테스트 수준).
- 상태 (2026-12-21, 반복 개선 9회차): **MCP 기록 완료**. clock-to-clock
  `set_multicycle_path`(setup/hold 쌍, `-start` 기록)를 파싱해 해당 교차에
  `sdc_multicycle_*` 필드로 기록(JSON 버전 1.1→1.2). 판정은 바꾸지 않음:
  타이밍 예외는 동기화가 아니며, 같은 종류 중복 선언·모호한 클럭명은
  ambiguous로 표시하고 사이클 수를 고르지 않음. 핀 타깃/`-through`/엣지
  셀렉터는 경고와 함께 skip. generated SDC+MCP(IO_DIV4_PERI→IO_PERI
  setup2/hold1) top_earlgrey에서 676건 주석, V8,632·C2,360 불변.
- 후속 변경 (JSON 1.6)에서 분주 클록의 방향과 에지별 위상 선언을 지원합니다.
  MCP의 setup과 hold 기준은 따로 기록하고, 누락된 검사와 예외 중첩은
  `timing_review`에 표시합니다. 위상 선언과 MCP 모두 CDC 등급을 바꾸지 않습니다.
  [선언 예시](../waiver-baselines.md#divided-clock-phase)와
  [검토 코드](../schema/cdc_report.md#crossings)를 참조하세요.
- 프로토콜/타이밍 검증은 범위 밖 선언 유지 (sign-off 대체 아님과 일관).

## P7. waiver 자동 제안

- 근거: E1에서 패턴 4개로 VIOLATION 10,045→3,473. 사람이 패턴을 찾는 과정이 병목.
- 개선안: 소스 단위 그룹핑(P0 최소안) 결과를 waiver 후보로 자동 출력.
- 예상 효과: 신규 설계 도입 시 baseline 작성 시간 단축. DAC 실무 이야기로 강함.

## 패치 검증 기록

- reconvergence-default.patch: Phase 3에서 detectBitReconvergence를 항상 실행하고
  도메인 쌍 그룹핑(detectReconvergence)을 제거, legacy bus 검사는 기본 모드 유지.
- 전후 비교 (2026-12-21 로컬 빌드):
  - 독립 2FF 200개: CAUTION 200 → 0, INFO 200, VIOLATION 0. 문제 해결 확인.
  - 골든 픽스처 83개: VIOLATION 수 변화 없음. INFO/CAUTION 분류가 바뀌는 픽스처
    4개(12_multi_crossing_mixed, 37_concat_lhs_sync_chain,
    50_multi_pattern_async_fifo, 69_bus_slice_sync) — 골든 갱신 필요.
    37/50은 INFO→CAUTION으로 오히려 엄격해짐(비트 단위 검사가 실제 재수렴 포착 추정,
    개별 확인 필요).
  - 미검증: E2 뮤테이션 재실행, top_earlgrey CAUTION 변화, 단위 테스트 전체.
    패치 적용 전 이 셋을 확인할 것.
- 패치는 파일로만 남기고 소스는 원복했다(푸시 없음).
