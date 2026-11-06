---
title: "[Source Digest] OAI 5G NR-UE 다운링크 동기화 및 PBCH 채널 추정 연구 분석 보고서"
type: source
tags:
  - source-digest
  - dl-sync
  - pbch
  - lmmse
  - ota-field-test
created: 2026-11-06
updated: 2026-11-06
sources:
  - "[[wiki/raw/raw_oai_dl_sync_findings.md]]"
---

# [Source Digest] OAI 5G NR-UE 다운링크 동기화 및 PBCH 채널 추정 연구 분석 보고서

- **원천 파일**: `wiki/raw/raw_oai_dl_sync_findings.md`
- **기준 코드베이스**: OpenAirInterface 5G `develop` (커밋 `cfee4c20b4`, `tag: 2026.w43`)
- **보관 패치**: `stash@{0}: On develop: lmmse-and-debug-logging`

---

## 1. 개요 및 요약 (TL;DR)

OAI 5G NR 단말(nr-ue)의 다운링크 동기화 파이프라인에서 기존 단순 FIR 보간 필터의 저SNR/다중경로 취약성을 극복하기 위해 **LMMSE 기반 PBCH 채널 추정 알고리즘**을 신규 개발하고, **상용 5G NR n78 대역(SK Telecom, LG U+) 실신호 OTA(Over-the-Air) 측정**을 통해 엔드-투-엔드 동기화 및 초기 접속(RACH) 절차를 검증한 연구 데이터입니다.

### 핵심 정량 지표
1. **LMMSE SNR 이득**: 3GPP EPA 다중경로 채널에서 기존 FIR 대비 **약 1.5 ~ 2.0 dB SNR 개선**.
   - SNR -12.0 dB 기준: BLER **62.0% $\rightarrow$ 1.4%** (성공률 38% $\rightarrow$ 98.6%)
   - SNR -11.0 dB 이상: BLER **0.0%** (100% 무에러 복호화 달성)
2. **SKT 상용망 실측**:
   - 주파수 3.65520 GHz, GSCN 7952, PCI 508, CFO -3,911 Hz
   - MIB 복호 성공 후 상용 단말 진입 차단(`cellBarred = barred`) 확인
3. **LG U+ 상용망 실측**:
   - 주파수 3.45000 GHz, GSCN 7812, PCI 960, CFO -3,707 ~ -3,793 Hz
   - SIB1 획득 후 단말 Msg1(PRACH) 송신 성공 $\rightarrow$ Msg2 RAR 수신 후 LDPC 디코딩 실패 관측 (TA/전력 미체결)

---

## 2. 세부 추출 지식 및 연관 문서

| 연구 영역 | 주요 발견 및 적용 내용 | 연관 위키 문서 |
| :--- | :--- | :--- |
| **알고리즘** | Wiener-Hopf 기반 LMMSE 사전 계산 가중치 테이블 ($60\times 240$, $12\times 48$) 및 AVX2/NEON SIMD 가속 | [[concepts/lmmse-pbch-channel-estimation\|LMMSE PBCH 채널 추정]] |
| **파이프라인** | PSS 피크 검출 $\rightarrow$ FFO 보정 $\rightarrow$ SSS/PCI 확정 $\rightarrow$ PBCH DMRS $\rightarrow$ Polar MIB $\rightarrow$ RACH | [[concepts/nr-ue-dl-sync-pipeline\|NR-UE 다운링크 동기화 파이프라인]] |
| **하드웨어** | USRP B210의 USB 3.0 대역폭 안정성을 위한 3/4 서브샘플링(23.04 Msps) 및 TCXO 편차 (-3.8 kHz) | [[entities/usrp-b210\|USRP B210 특성]] |
| **상용망(SKT)** | Band n78 중심주파수 3.6552 GHz, GSCN 7952, PCI 508 및 `cellBarred` 거동 | [[entities/sk-telecom-commercial-cell\|SK Telecom 상용 셀]] |
| **상용망(LGU+)** | Band n78 중심주파수 3.4500 GHz, GSCN 7812, PCI 960, PRACH Msg1 송신 및 Msg2 실패 | [[entities/lguplus-commercial-cell\|LG U+ 상용 셀]] |
| **비교 분석** | EPA 다중경로 채널에서의 FIR vs LMMSE 정량 비교 | [[synthesis/pbch-channel-estimation-comparison\|PBCH 추정 알고리즘 벤치마크]] |

---

## 3. 원천 아티팩트 및 도구 목록

- **LMMSE 가중치 생성기**: [tools/scripts/gen_pbch_lmmse_tables.py](file:///home/i2coinslab/workspace/oai5g/tools/scripts/gen_pbch_lmmse_tables.py)
- **시뮬레이션 러너**: [tools/scripts/run_dl_sync_sim.sh](file:///home/i2coinslab/workspace/oai5g/tools/scripts/run_dl_sync_sim.sh)
- **성능 시각화**: [tools/scripts/plot_pbch_bler.py](file:///home/i2coinslab/workspace/oai5g/tools/scripts/plot_pbch_bler.py)
- **실시간 OTA 평가기**: [tools/scripts/run_usrp_pbch_eval.py](file:///home/i2coinslab/workspace/oai5g/tools/scripts/run_usrp_pbch_eval.py)
- **40ms I/Q 수집기**: [tools/scripts/dump_usrp_40ms.py](file:///home/i2coinslab/workspace/oai5g/tools/scripts/dump_usrp_40ms.py)
- **실측 덤프/로그**: `skt_40ms.dat`, `skt_40ms.json`, `logSKT.txt`, `lgu_40ms.dat`, `lgu_40ms.json`, `logLG.txt`
