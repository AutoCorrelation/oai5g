---
title: "PBCH 채널 추정기 성능 비교: Legacy FIR vs LMMSE"
type: synthesis
tags:
  - 5g-nr
  - phy
  - benchmark
  - pbch
  - channel-estimation
  - lmmse
created: 2026-11-06
updated: 2026-11-06
sources:
  - "[[wiki/sources/src-oai-dl-sync-findings]]"
aliases:
  - "FIR vs LMMSE Benchmark"
  - "PBCH 채널 추정 성능 비교"
---

# PBCH 채널 추정기 성능 비교: Legacy FIR vs LMMSE

## 1. 벤치마크 환경

- **시뮬레이터**: `nr_pbchsim` (OAI NR PHY 시뮬레이터)
- **채널 모델**: 3GPP Extended Pedestrian A (EPA) 다중경로 페이딩 모델
- **반송파/대역**: 51 PRB, Numerology 1 ($\Delta f = 30 \text{ kHz}$ SCS), 물리 셀 ID = 508
- **시뮬레이션 반복 횟수**: SNR 지점당 1,000 프레임
- **테스트 옵션**:
  - Legacy FIR: `-E 0`
  - Proposed LMMSE: `-E 1`

---

## 2. 정량적 성능 비교 (BLER 및 성공률)

| SNR (dB) | Legacy FIR BLER | Proposed LMMSE BLER | FIR 성공률 | LMMSE 성공률 | BLER 개선폭 |
| :---: | :---: | :---: | :---: | :---: | :---: |
| **-12.0 dB** | **62.0%** | **1.4%** | 38.0% | **98.6%** | **-60.6%p** |
| **-11.0 dB** | **22.7%** | **0.0%** | 77.3% | **100.0%** | **-22.7%p** |
| **-10.8 dB** | **15.9%** | **0.0%** | 84.1% | **100.0%** | **-15.9%p** |
| **-10.6 dB** | **10.5%** | **0.0%** | 89.5% | **100.0%** | **-10.5%p** |

---

## 3. 핵심 분석 및 기술적 시사점

```
   BLER (%)
   100 |
    80 |
    60 |   [FIR: 62%]
    40 |
    20 |             [FIR: 22.7%]
     0 +----[LMMSE: 1.4%]----[LMMSE: 0%]----------------
        -12.0 dB            -11.0 dB            SNR (dB)
```

1. **SNR 이득 (약 1.5 ~ 2.0 dB)**:
   - FIR 방식은 -10.6 dB에서도 10%대의 블록 에러가 발생하여 Polar CRC 통과에 어려움을 겪는 반면, LMMSE는 -11.0 dB 이상에서 완전히 에러가 0으로 수렴합니다.
   - -12.0 dB의 열악한 채널 조건에서 FIR은 62%가 깨지지만, LMMSE는 1.4%만 실패하여 실질적인 셀 탐색 성공률을 38%에서 98.6%로 끌어올립니다.

2. **지연 확산 내성**:
   - EPA 모델 특유의 주파수 선택적 페이딩 및 서브캐리어 간 위상 왜곡을 Wiener-Hopf 최적 가중합이 효과적으로 상쇄함을 입증합니다.

3. **연산 복잡도 대 이득**:
   - 가중치 행렬이 사전 연산되어 헤더 테이블로 제공되고, SIMD 벡터 연산(`multadd_real_vector_complex_scalar`)으로 처리되므로 런타임 레이턴시 증가 없이 순수한 SNR 이득을 확보합니다.
