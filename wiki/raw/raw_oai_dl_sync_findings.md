# [RAW] OAI 5G NR-UE 다운링크 동기화 및 PBCH 채널 추정 연구 분석 보고서

> **문서 목적 (Raw Source for Knowledge Base)**:  
> 본 문서는 [llm-wiki.md](file:///home/i2coinslab/workspace/openairinterface5g/llm-wiki.md)의 원천 자료(Raw Sources) 개념에 따라, OpenAirInterface 5G 리포지토리의 기본 브랜치(`develop`, 기준 커밋 `cfee4c20b4`) 대비 **변경된 사항**, **시도한 연구/실험**, **새로 발견된 측정 데이터 및 통찰(Knowledge)**을 사후 분석 및 지식 베이스 축적이 용이하도록 사실(Facts) 위주로 집약한 문서입니다.

---

## 1. 기본 브랜치(`develop`) 대비 변경 및 추가된 사항

### 1.1 Git 형상 관리 현황
* **기본 브랜치**: `develop` (기준 커밋: `cfee4c20b4`, `tag: 2026.w43`)
* **핵심 코드 변경사항 보관 위치**: `stash@{0}: On develop: lmmse-and-debug-logging`
* **추가된 아티팩트 및 스크립트**: 작업 디렉토리 내 독립 파일로 배치

```
openairinterface5g/
├── stash@{0} (C 코어 모뎀 소스 패치 내역)
│   ├── executables/nr-uesoftmodem.c
│   ├── executables/nr-uesoftmodem.h
│   ├── openair1/PHY/defs_nr_UE.h
│   ├── openair1/PHY/NR_UE_ESTIMATION/nr_estimation.h
│   ├── openair1/PHY/NR_UE_ESTIMATION/nr_dl_channel_estimation.c
│   ├── openair1/PHY/NR_UE_TRANSPORT/nr_initial_sync.c
│   ├── openair1/SCHED_NR_UE/phy_procedures_nr_ue.c
│   └── openair1/SIMULATION/NR_PHY/pbchsim.c
├── openair1/PHY/NR_UE_ESTIMATION/nr_pbch_lmmse_tables.h (신규 헤더)
├── tools/scripts/
│   ├── gen_pbch_lmmse_tables.py   (LMMSE 가중치 자동 생성기)
│   ├── run_dl_sync_sim.sh          (pbchsim 시뮬레이션 자동화 러너)
│   ├── plot_pbch_bler.py          (성능 비교 시각화 스크립트)
│   ├── run_usrp_pbch_eval.py      (실시간 OTA PBCH CRC 평가기)
│   ├── run_usrp_pbch_eval.sh      (OTA 평가 실행 래퍼)
│   ├── dump_usrp_40ms.py          (USRP 40ms I/Q 덤프 수집 도구)
│   └── dump_usrp_40ms.sh          (40ms 덤프 실행 래퍼)
├── 캡처 데이터셋 & 실행 로그
│   ├── skt_40ms.dat / skt_40ms.json / logSKT.txt (SK Telecom 상용망 덤프/로그)
│   └── lgu_40ms.dat / lgu_40ms.json / logLG.txt   (LG U+ 상용망 덤프/로그)
└── 분석 및 파이프라인 계획 문서
    ├── oai_ue_dl_sync_analysis_plan.md    (8단계 탑다운 DL 동기화 아키텍처)
    ├── nr_ue_phy_dl_sync_pipeline_plan.md (14개 분기 노드 파이프라인 흐름도)
    └── pbch_channel_estimation_comparison.png (성능 비교 차트 이미지)
```

---

### 1.2 C 소스 코드 변경 상세 (`stash@{0}`)

#### 1) LMMSE 기반 PBCH DM-RS 채널 추정 알고리즘 추가
* **목적**: 기존 OAI의 단순 FIR 보간 필터는 다중경로 지연 확산(Delay Spread) 환경에서 파일럿 간 위상 회전을 정밀하게 추종하지 못해 저SNR에서 Polar CRC 실패율이 급증함.
* **구현 함수**: `nr_pbch_channel_estimation_lmmse()` in [openair1/PHY/NR_UE_ESTIMATION/nr_dl_channel_estimation.c](file:///home/i2coinslab/workspace/openairinterface5g/openair1/PHY/NR_UE_ESTIMATION/nr_dl_channel_estimation.c)
* **알고리즘**:
  * 심볼 1 & 3: 20 PRB (240 RE), 60개 파일럿에 대해 $60 \times 240$ LMMSE 사전 계산 가중치 테이블을 적용.
  * 심볼 2: SSS(중앙 144 RE)를 제외한 좌측 48 RE(12 파일럿) 및 우측 48 RE(12 파일럿)에 대해 $12 \times 48$ LMMSE 가중치 적용.
  * OAI의 AVX2/NEON SIMD 내장 함수 `multadd_real_vector_complex_scalar()`를 적용하여 실수 가중치 벡터 $\times$ 복소 스칼라 곱셈의 고속 연산 구현.

#### 2) CLI 및 파라미터 제어 옵션 추가
* [executables/nr-uesoftmodem.c](file:///home/i2coinslab/workspace/openairinterface5g/executables/nr-uesoftmodem.c), [executables/nr-uesoftmodem.h](file:///home/i2coinslab/workspace/openairinterface5g/executables/nr-uesoftmodem.h):
  * CLI 파라미터 `--pbch-ch-est` 추가 (0: 기존 FIR, 1: LMMSE).
  * `nrUE_params.pbch_ch_est` $\rightarrow$ `UE->pbch_ch_est`로 전달.
* [openair1/SIMULATION/NR_PHY/pbchsim.c](file:///home/i2coinslab/workspace/openairinterface5g/openair1/SIMULATION/NR_PHY/pbchsim.c):
  * 시뮬레이터 옵션 `-E [0|1]` 추가.

#### 3) 동기화 파이프라인 내 알고리즘 분기 적용
* [openair1/PHY/NR_UE_TRANSPORT/nr_initial_sync.c](file:///home/i2coinslab/workspace/openairinterface5g/openair1/PHY/NR_UE_TRANSPORT/nr_initial_sync.c): 초기 셀 탐색 시 `pbch_ch_est == 1`일 경우 `nr_pbch_channel_estimation_lmmse()` 호출.
* [openair1/SCHED_NR_UE/phy_procedures_nr_ue.c](file:///home/i2coinslab/workspace/openairinterface5g/openair1/SCHED_NR_UE/phy_procedures_nr_ue.c): 정상 슬롯 동기화 루프 내에서도 동일하게 조건부 분기.

#### 4) 동기화 실패 상세 사유 진단 로깅
* [openair1/PHY/NR_UE_TRANSPORT/nr_initial_sync.c](file:///home/i2coinslab/workspace/openairinterface5g/openair1/PHY/NR_UE_TRANSPORT/nr_initial_sync.c):
  * 기존의 모호한 `Initial sync: pbch not decoded` 메시지를 세분화.
  * `[REASON: POLAR_CRC_FAIL]`: PSS/SSS는 성공했으나 Polar 디코더 CRC-24C 불일치.
  * `[REASON: PSS_NOT_FOUND]`: PSS 피크 전력이 임계치 미달 (PSS 피크 dB, 평균 dB 출력).
  * `[REASON: SSS_NOT_FOUND]`: PSS는 통과했으나 SSS 상관 임계치 미달 / PCI 확정 실패 (추정 CFO 및 $N_{ID}^{(2)}$ 출력).

---

### 1.3 도구 및 스크립트 모음

| 파일 경로 | 주요 역할 |
| :--- | :--- |
| [tools/scripts/gen_pbch_lmmse_tables.py](file:///home/i2coinslab/workspace/openairinterface5g/tools/scripts/gen_pbch_lmmse_tables.py) | 주파수 자기상관 $R_f(\Delta k) = \frac{1}{1 + (2\pi \Delta k \Delta f \tau_{\text{rms}})^2}$ 기반 Wiener-Hopf 행렬 계산 및 Q15 양자화 C 헤더 생성 |
| [tools/scripts/run_dl_sync_sim.sh](file:///home/i2coinslab/workspace/openairinterface5g/tools/scripts/run_dl_sync_sim.sh) | `nr_pbchsim` 실행 자동화, SNR sweep, 다중경로 모델(EPA, EVA, ETU), CFO 주입 테스트 지원 |
| [tools/scripts/plot_pbch_bler.py](file:///home/i2coinslab/workspace/openairinterface5g/tools/scripts/plot_pbch_bler.py) | Matplotlib 기반 EPA 다중경로 환경에서의 FIR vs LMMSE BLER/성공률 그래프 렌더링 |
| [tools/scripts/run_usrp_pbch_eval.py](file:///home/i2coinslab/workspace/openairinterface5g/tools/scripts/run_usrp_pbch_eval.py) | USRP B210을 통해 실시간 OTA 신호를 수신하며 PBCH CRC 통과율, 실패 사유 통계, RSRP, CFO를 실시간 모니터링 |
| [tools/scripts/dump_usrp_40ms.py](file:///home/i2coinslab/workspace/openairinterface5g/tools/scripts/dump_usrp_40ms.py) | UHD 기반 연속 40ms(1,228,800 샘플) 원시 I/Q 스트림 수집 및 동기화 메타데이터 JSON 생성 |

---

## 2. 무엇을 시도했는가 (What Was Attempted)

### 2.1 저SNR 다중경로 채널에서의 한계 극복 시도
* **가설**: 3GPP 표준 채널(EPA 등)에서 OAI의 기존 3-tap 선형 보간 필터는 인접 서브캐리어 간 채널 상관을 충분히 활용하지 못해 PBCH Polar CRC 에러를 유발할 것이다.
* **접근**: 통계적 채널 모델(SCS 30kHz, 지연 확산 200ns)을 가정하고 Wiener-Hopf 방정식 $W = R_{hp} (R_{pp} + \sigma^2 I)^{-1}$을 사전 연산하여 파일럿 60개와 전체 240개 서브캐리어 간의 최적 추정치를 가중합으로 도출함.

### 2.2 상용 5G NR n78 대역 실신호 OTA 동기화 시도
* **장비**: USRP B210 (1x1 SISO, RX2 포트), 호스트 PC(Linux).
* **대상 기지국**: 국내 통신 3사 중 상용 5G 기지국 2개 사(SK Telecom, LG U+)의 실외 무선 신호.
* **시도 내용**:
  * 전수 GSCN 스캔 모드(`--ue-scan-carrier`)를 통해 대역 내 브로드캐스팅 중인 SSB의 GSCN 및 시작 서브캐리어 오프셋을 자동 검출.
  * PSS 상관을 통한 분수 주파수 오프셋(FFO) 추정 및 USRP RF 국부 발진기(LO) 실시간 재튜닝(`nrue_ru_set_freq()`).
  * SSS 검출 $\rightarrow$ 물리 셀 ID($N_{ID}^{\text{cell}}$) 획득 $\rightarrow$ PBCH DMRS 가설 검증 $\rightarrow$ Polar MIB 디코딩.

### 2.3 오프라인 재현을 위한 40ms Raw I/Q 수집 체계 구축
* 무선 채널의 시간적 변동성으로 인해 알고리즘 간 공정한 A/B 비교가 어려운 문제를 해결하기 위해, 40ms(SSB 최대 주기 20ms의 2배 분량)의 I/Q 스트림을 파일로 덤프하고 검출 파라미터를 메타데이터로 고정 저장함.

### 2.4 상용망 초기 접속(Random Access) 프로토콜 전이 시도
* 단순 물리 계층 동기화 수신에 그치지 않고, SIB1 획득 후 단말 MAC 계층에서 PRACH 프리앰블(Msg1) 송신 및 기지국 응답(Msg2 RAR) 수신까지 진행되는지 엔드-투-엔드 프로토콜 스택 동작을 관찰함.

---

## 3. 새로 알게 된 사실 및 추출 데이터 (Findings & Knowledge)

### 3.1 알고리즘 벤치마크 결과 (3GPP EPA 다중경로 채널)

`nr_pbchsim`을 이용하여 3GPP Extended Pedestrian A(EPA) 다중경로 채널, numerology 1(30kHz), 51 PRB, PCI 508 조건에서 1,000 프레임 반복 시뮬레이션을 수행한 결과:

| SNR (dB) | Legacy FIR BLER | Proposed LMMSE BLER | FIR 성공률 | LMMSE 성공률 |
| :---: | :---: | :---: | :---: | :---: |
| **-12.0 dB** | **62.0%** | **1.4%** | 38.0% | **98.6%** |
| **-11.0 dB** | **22.7%** | **0.0%** | 77.3% | **100.0%** |
| **-10.8 dB** | **15.9%** | **0.0%** | 84.1% | **100.0%** |
| **-10.6 dB** | **10.5%** | **0.0%** | 89.5% | **100.0%** |

* **결론**: LMMSE 채널 추정기는 다중경로 페이딩 환경에서 **약 1.5 ~ 2.0 dB의 유의미한 SNR 이득**을 제공함.
* FIR의 경우 -12 dB에서 62%의 높은 블록 에러율을 보였으나, LMMSE는 1.4% 수준으로 억제하며 -11 dB 이상에서는 100% 무에러 복호화를 달성함.

---

### 3.2 SK Telecom(SKT) 실신호 측정 결과

[skt_40ms.json](file:///home/i2coinslab/workspace/openairinterface5g/skt_40ms.json) 및 [logSKT.txt](file:///home/i2coinslab/workspace/openairinterface5g/logSKT.txt)로부터 추출된 사실:

* **RF 파라미터**:
  * 중심 주파수: **3.65520 GHz** (Band n78, 51 PRB)
  * SSB 위치: **GSCN 7952**, SSB 주파수 3.65232 GHz (ARFCN 643488), SSB Subcarrier Offset = 90
* **동기화 지표**:
  * 물리 셀 ID(PCI): **508** ($N_{ID}^{(2)}=1, N_{ID}^{(1)}=169$, SSB index = 1)
  * PSS 피크 상관 전력: **109 dB** (평균 잡음 70 dB 대비 **+39 dB** 마진)
  * RSRP: **67 dB/RE** (adjust_rxgain = -17 dB)
  * 반송파 주파수 오프셋(CFO): **-3,911 Hz**
* **프로토콜 거동**:
  * PBCH Polar 디코딩 및 MIB 추출은 완벽히 성공함.
  * MIB 파싱 직후 MAC 계층에서 `[MAC] Cell is barred. Going back to sync mode.` 발생.
  * **원인**: 국내 상용 SKT 기지국은 일반/테스트 단말의 인가되지 않은 캠핑을 차단하기 위해 `cellBarred = barred`로 브로드캐스팅함. 단말은 정상적으로 차단 플래그를 인식하고 다음 셀 탐색 루프로 폴백함.

---

### 3.3 LG U+ 실신호 측정 결과

[lgu_40ms.json](file:///home/i2coinslab/workspace/openairinterface5g/lgu_40ms.json) 및 [logLG.txt](file:///home/i2coinslab/workspace/openairinterface5g/logLG.txt)로부터 추출된 사실:

* **RF 파라미터**:
  * 중심 주파수: **3.45000 GHz** (Band n78, 51 PRB)
  * SSB 위치: **GSCN 7812**, SSB 주파수 3.45072 GHz (ARFCN 630048), SSB Subcarrier Offset = 210
* **동기화 지표**:
  * 물리 셀 ID(PCI): **960** ($N_{ID}^{(2)}=0, N_{ID}^{(1)}=320$, SSB index = 4)
  * PSS 피크 상관 전력: **115 dB** (평균 잡음 72 dB 대비 **+43 dB** 마진)
  * RSRP: **69 dB/RE** (adjust_rxgain = -19 dB)
  * 반송파 주파수 오프셋(CFO): **-3,707 Hz ~ -3,793 Hz**
* **프로토콜 거동 (Random Access 절차 전이)**:
  * 셀 차단 없이 SIB1 수신 및 슬롯 처리 스레드 전이에 성공함.
  * MAC 스케줄러가 PRACH RO(Occasion)을 Frame 669~675, Slot 4, Symbol 8로 선정하여 **Msg1(PRACH Preamble) 송신을 수행함**.
  * 기지국으로부터 Msg2(RAR)를 수신했으나, `[PHY] Received a RAR-Msg2 but LDPC decode failed` 에러가 발생함.
  * **원인**: 단말-기지국 간 양방향 통신 시 상용 기지국의 타이밍 어드밴스(TA) 및 상향링크 송신 전력 제어 미체결, 또는 수신 SNR 미달로 인해 PDSCH RAR 데이터 블록의 LDPC 복호화가 실패함. 이후 `Response window timer expired`로 RRC IDLE 상태로 복귀함.

---

### 3.4 하드웨어 및 시스템 인터페이스 특성 (USRP B210)

1. **3/4 샘플링 필수성 (`-E` 옵션)**:
   * 51 PRB @ 30kHz SCS 환경에서 100% 정규 샘플링 속도는 $30.72\text{ Msps}$ (FFT 1024)임.
   * USRP B210의 USB 3.0 버스 대역폭 한계로 인해 버퍼 오버플로우(`U` 마커)가 발생하기 쉬우므로, $3/4$ 서브샘플링인 $23.04\text{ Msps}$ (FFT 768) 모드로 구동하는 것이 안정적임.
2. **크리스털 오실레이터(XO) 주파수 오프셋**:
   * B210 내장 TCXO는 중심 주파수 3.4~3.6 GHz 기준 약 **$-3.7\text{ kHz} \sim -4.0\text{ kHz}$**의 초기 CFO 편차를 보임.
   * PSS 켤레 대칭 시간상관을 이용한 분수 주파수 오프셋(FFO) 추정 및 SSS 위상차 추정이 정상 작동하여 UHD LO를 약 $-3.9\text{ kHz}$ 보정함으로써 안정적 수신이 유지됨.

---

## 4. 참조 문서 및 산출물 링크

* [llm-wiki.md](file:///home/i2coinslab/workspace/openairinterface5g/llm-wiki.md): 지식 베이스 구축 방법론 가이드
* [oai_ue_dl_sync_analysis_plan.md](file:///home/i2coinslab/workspace/openairinterface5g/oai_ue_dl_sync_analysis_plan.md): 8단계 탑다운 다운링크 동기화 설계 계획서
* [nr_ue_phy_dl_sync_pipeline_plan.md](file:///home/i2coinslab/workspace/openairinterface5g/nr_ue_phy_dl_sync_pipeline_plan.md): 14단계 분기 및 재시도 메커니즘 상세 파이프라인
* [openair1/PHY/NR_UE_ESTIMATION/nr_pbch_lmmse_tables.h](file:///home/i2coinslab/workspace/openairinterface5g/openair1/PHY/NR_UE_ESTIMATION/nr_pbch_lmmse_tables.h): LMMSE 사전 계산 테이블 헤더
* [tools/scripts/run_usrp_pbch_eval.py](file:///home/i2coinslab/workspace/openairinterface5g/tools/scripts/run_usrp_pbch_eval.py): 실시간 OTA PBCH CRC 평가기
* [tools/scripts/dump_usrp_40ms.py](file:///home/i2coinslab/workspace/openairinterface5g/tools/scripts/dump_usrp_40ms.py): 40ms 원시 I/Q 덤프 수집기
* [skt_40ms.json](file:///home/i2coinslab/workspace/openairinterface5g/skt_40ms.json) / [logSKT.txt](file:///home/i2coinslab/workspace/openairinterface5g/logSKT.txt): SKT 수신 데이터셋 및 실행 로그
* [lgu_40ms.json](file:///home/i2coinslab/workspace/openairinterface5g/lgu_40ms.json) / [logLG.txt](file:///home/i2coinslab/workspace/openairinterface5g/logLG.txt): LG U+ 수신 데이터셋 및 실행 로그
