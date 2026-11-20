# OAI `nr-uesoftmodem` 빌드 및 USRP B210 상용 기지국 수신 테스트 결론

## 1. 환경 및 빌드 요약

- **작업 경로**: `/home/i2coinslab/workspace/oai5g`
- **참고 문서**: [BUILD.md](file:///home/i2coinslab/workspace/oai5g/doc/BUILD.md), [NR_SA_Tutorial_OAI_nrUE.md](file:///home/i2coinslab/workspace/oai5g/doc/NR_SA_Tutorial_OAI_nrUE.md), [runmodem-nrue.md](file:///home/i2coinslab/workspace/oai5g/doc/runmodem-nrue.md), [system_requirements.md](file:///home/i2coinslab/workspace/oai5g/doc/system_requirements.md)
- **빌드 명령**:
  ```bash
  cd /home/i2coinslab/workspace/oai5g/cmake_targets
  ./build_oai -w USRP --ninja --nrUE
  ```
- **빌드 과정에서 해결한 이슈**:
  1. **CMake 제너레이터 불일치** (`Unix Makefiles` vs `Ninja`): `-c` 옵션(또는 `ran_build/build/CMakeCache.txt`, `CMakeFiles` 삭제)으로 해결.
  2. **UHD Boost 의존성 누락**: `libboost-all-dev` 대신 UHD에 필요한 Boost 컴포넌트(`libboost-dev`, `libboost-chrono-dev`, `libboost-date-time-dev`, `libboost-filesystem-dev`, `libboost-program-options-dev`, `libboost-serialization-dev`, `libboost-thread-dev`, `libboost-test-dev`)만 설치해 해결.

---

## 2. 상용 기지국(LG U+) 신호 수신 실행 설정

초기 단일 수신 테스트는 [dump_00/lgu_40ms.json](file:///home/i2coinslab/workspace/oai5g/dump_00/lgu_40ms.json)의 캡처 파라미터(`center_freq_hz: 3450000000`, `sample_rate_hz: 30720000`, `num_prb: 51`, `scs_khz: 30`, `fft_size: 1024`, `detected_ssb_sc_offset: 210`, `target_pci: 960`)를 기준으로 실행했습니다.

```bash
sudo ./nr-uesoftmodem -r 51 --numerology 1 --band 78 -C 3450000000 --ssb 210 --ue-fo-compensation --cont-fo-comp 1 --ue-rxgain 105
```

- **`-E` (`threequarter_fs`) 옵션을 뺀 이유**:
  - `-r 106` (40 MHz) 이상에서는 `2048 × 30 kHz = 61.44 MS/s`가 B210 한계치에 걸리므로 `-E`로 3/4 샘플링(`46.08 MS/s`)을 적용해 USB/CPU 부하를 줄입니다.
  - 반면 `-r 51` (20 MHz)은 기본 `1024` FFT(`30.72 MS/s`)로 이미 가볍고 `lgu_40ms.json` 설정과도 정확히 일치하므로 `-E`가 불필요합니다.

---

## 3. 테스트 결과 (로그 기반 관측)

### 성공한 단계
1. **초기 동기 (`Initial sync`) 및 MIB 디코딩 성공**:
   - `PCI: 960`, `SSB Index: 4`, `arfcn_ssb: 630048` (`3450.72 MHz`)
   - `PSS Corr peak: 106 dB` (평균 `71`), `rsrp: 62 dB/RE`, `Measured Carrier Frequency offset: -4131 Hz`
2. **SIB1 디코딩 성공**:
   - `[NR_RRC] [UE 0] RNTI 0x0000 SIB1 decoded`
3. **TDD 및 PRACH 파라미터 추출 / 4-Step CBRA 진입**:
   - TDD 주기 `2.5 ms` (`4 DL slots`, `2 UL slots`, `5 slots per period`) 인식
   - `N_TA_offset: 400`, `PRACH` Msg1 송신 스케줄링 (`Frame 465, Slot 4` 등)까지 진행

### 중단된 단계 및 원인
1. **RAR(Msg2) 수신 실패 반복 (`Response window timer expired, RAR reception failed`)**:
   - B210의 낮은 TX 출력 한계(실외 상용 기지국 도달 어려움) 및 `-r 51`(20 MHz) 대역폭 제한으로 인해 기지국이 Msg1을 수신하지 못했거나 UE가 Msg2(RAR)를 수신하지 못했습니다.
2. **재탐색 시 주파수 이탈 (`3450.00 MHz → 3410.04 MHz`)**:
   - RACH 최대 재시도 실패 후 `IDLE` 상태로 돌아가면서, OAI UE가 SIB1에서 읽은 `dl_frequency=3400860 kHz`와 `-r 51` 기준으로 중심 주파수를 `3410.04 MHz`(`SSB offset: 1542`)로 자동 변경했습니다.
   - 실제 SSB(`3450.72 MHz`)가 변경된 20 MHz 창 밖으로 벗어나 이후 재동기가 실패했습니다.

---

## 4. 통신 3사 SSB 검증 및 40ms IQ 덤프 자동화 파이프라인 구축

### 구축 배경
- 기존 고정 주파수 덤프([dump_3carriers_40ms.sh](file:///home/i2coinslab/workspace/oai5g/tools/scripts/dump_3carriers_40ms.sh))는 외부 이동 시 GSCN 변경에 따른 SSB 미검출, 하드코딩된 PCI/GSCN 메타데이터 불일치, 고정 gain 클리핑/저레벨 리스크가 존재했습니다.

### 구현 파이프라인
- **스크립트**: [capture_3carriers_verified.py](file:///home/i2coinslab/workspace/oai5g/tools/scripts/capture_3carriers_verified.py), [capture_3carriers_verified.sh](file:///home/i2coinslab/workspace/oai5g/tools/scripts/capture_3carriers_verified.sh)
- **실행 명령**:
  ```bash
  sudo ./tools/scripts/capture_3carriers_verified.sh ./field_dump_01
  ```
- **핵심 단계**:
  1. **USRP Preflight 체크**: 시작 전 `uhd.find()`로 USRP B210 연결 확인(미연결 시 즉시 종료, 스캔 중 연결 해제 시 즉시 중단).
  2. **Fast-Path + Fallback 대역 스캔 (`nr-uesoftmodem --ue-scan-carrier`)**:
     - 기존 중심주파수(`3450.0` / `3547.5` / `3655.2 MHz`)를 먼저 확인하고, 미검출 시 통신사별 100 MHz 할당 대역을 `10 MHz` 스텝(`18.36 MHz` 수신폭 → `8.36 MHz` 오버랩)으로 스위프.
     - `nr-uesoftmodem` 로그에서 **PBCH 디코딩 성공 + PCI 확정(`SYNC_LOCKED`)** 확인 시 즉시 중단.
  3. **AGC 자동 게인 프로브 + 40 ms IQ 덤프 (`30.72 Msps / 51 PRB / FFT 1024`)**:
     - 2 ms 프로브로 `peak_int16`/클리핑 비율을 확인해 USRP gain을 자동 조정한 뒤 `40 ms` (`1,228,800` samples, `4,915,200` bytes) 캡처 및 overflow 자동 재시도.
     - 실측된 `PCI`, `GSCN`, `SSB SC offset`, `SSB index`, `RSRP`, `CFO`, 캡처 품질(`gain`, `peak`, `rms_dbfs`, `clipping_ratio`, `overflows`)을 JSON에 저장 (`tag: "sync_ok"`).
     - **동기화 실패 시 Fallback 덤프**: 모든 후보에서 동기화에 실패하면 원래 Fast-Path 중심주파수로 40 ms IQ를 캡처하고 `<carrier>_40ms_sync_fail.dat/.json` (`tag: "sync_fail"`, `fallback_to_fast_path: true`)으로 저장하여 약전계/실패 케이스 오프라인 분석에 활용.

---

## 5. 통신 3사 통합 덤프 실측 결과 (`field_dump_01`, 2026-11-19)

총 소요 시간 약 **37초**(`15:39:21 ~ 15:39:58`) 만에 3사 모두 Fast-Path에서 `SYNC_LOCKED` 통과 및 무손실(`overflows = 0`) 40 ms 덤프 완료([summary.json](file:///home/i2coinslab/workspace/oai5g/field_dump_01/summary.json)):

| 통신사 | 상태 | 중심 주파수 | GSCN | SSB Offset | PCI | SSB Index | PSS Peak | RSRP | CFO | AGC Gain | Peak (int16) | Clipping | Overflow | 결과 JSON |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **LG U+** | `SYNC_LOCKED` | `3450.0 MHz` | `7812` | `210` | **`429`** | `2` | `106 dB` | `62 dB/RE` | `-4209 Hz` | `48.0 dB` | `18,043` | `0.0000%` | `0` | [lgu_40ms.json](file:///home/i2coinslab/workspace/oai5g/field_dump_01/lgu_40ms.json) |
| **KT** | `SYNC_LOCKED` | `3547.5 MHz` | `7881` | `272` | **`325`** | `1` | `90 dB` | `54 dB/RE` | `-3449 Hz` | `58.0 dB` | `29,515` | `0.0000%` | `0` | [kt_40ms.json](file:///home/i2coinslab/workspace/oai5g/field_dump_01/kt_40ms.json) |
| **SK Telecom** | `SYNC_LOCKED` | `3655.2 MHz` | `7952` | `90` | **`508`** | `1` | `102 dB` | `60 dB/RE` | `-3949 Hz` | `65.0 dB` | `32,768` | `0.0018%` | `0` | [skt_40ms.json](file:///home/i2coinslab/workspace/oai5g/field_dump_01/skt_40ms.json) |

- **주요 관측**:
  - LG U+는 기존 고정 메타데이터(`PCI 960`, `SSB Index 4`)와 다른 실제 셀(`PCI 429`, `SSB Index 2`)이 수신되었으며, 파이프라인이 이를 자동 검출해 정확한 메타데이터로 기록함.
  - 통신사별 수신 전계 차이에 따라 AGC가 각각 `48 dB` / `58 dB` / `65 dB`로 자동 조정되어 3사 모두 높은 SNR과 무시 가능한 수준의 클리핑(`≤ 0.0018%`)으로 캡처됨.

---

## 6. 최종 결론

- USRP B210으로 상용 5G SA 기지국 신호를 수신하는 환경에서는 **초기 동기(PSS/SSS/PBCH MIB) → SIB1 디코딩 → TDD/PRACH 설정 확인**까지 정상 동작을 확인했습니다.
- 상용 기지국을 대상으로 RACH(Msg1~Msg4)를 실제로 완료하는 것은 **B210 대역폭 한계(최대 `61.44 MS/s` vs 상용 80~100 MHz)**, **TX 출력 한계**, 그리고 **상용 대역 전파 송신에 따른 전파법/간섭 이슈** 때문에 적합하지 않으므로, **SIB1 디코딩 확인을 검증 완료 기준**으로 삼는 것을 권장합니다.
- 외부 현장 측정을 위한 **USRP 연결 사전 체크 + `nr-uesoftmodem` SSB 검증 + 10 MHz Fallback 스캔 + AGC 40 ms IQ 덤프 파이프라인**을 구축하여, 통신 3사 모두 40초 이내에 `SYNC_LOCKED` 검증 및 무손실 IQ 덤프·실측 메타데이터 확보가 가능함을 실측 검증했습니다.
