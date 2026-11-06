---
title: "LMMSE 기반 PBCH 채널 추정 알고리즘"
type: concept
tags:
  - 5g-nr
  - phy
  - channel-estimation
  - lmmse
  - simd
created: 2026-11-06
updated: 2026-11-06
sources:
  - "[[wiki/sources/src-oai-dl-sync-findings]]"
aliases:
  - "LMMSE Channel Estimation"
  - "PBCH LMMSE"
---

# LMMSE 기반 PBCH 채널 추정 알고리즘

## 1. 배경 및 필요성

5G NR 물리 계층에서 PBCH(Physical Broadcast Channel)는 SSB(Synchronization Signal Block) 내에 포함되어 단말의 초기 셀 탐색 시 MIB(Master Information Block)를 전달합니다.

### 기존 OAI의 한계 (FIR 선형 보간 필터)
기존 OAI 기본 브랜치의 PBCH 채널 추정기는 3-tap FIR 기반의 국소적 선형 보간 필터를 사용합니다.
- **다중경로 지연 확산(Delay Spread)**: 무선 환경의 지연 확산이 클수록 주파수 도메인에서 인접 서브캐리어 간의 위상 회전(Phase Rotation)이 심화됩니다.
- **파일럿 간격 한계**: PBCH DM-RS는 4 RE(서브캐리어) 간격으로 배치됩니다. 단순 보간 방식은 인접 파일럿 간의 통계적 상관성을 충분히 반영하지 못해 채널 계수의 평활화(Smoothing) 에러가 발생합니다.
- **결과**: SNR이 낮은 환경(예: $-12 \text{ dB}$)에서 PBCH Polar 디코더의 CRC-24C 실패율(BLER)이 급증하여 초기 셀 탐색에 실패합니다.

---

## 2. LMMSE 이론 및 정식화

선형 최소 평균제곱오차(LMMSE, Linear Minimum Mean Square Error) 추정기는 주파수 상관 행렬을 기반으로 파일럿 위치의 LS(Least Squares) 추정치로부터 전체 데이터 서브캐리어 채널을 최적으로 복원합니다.

### Wiener-Hopf 방정식
$$W = R_{hp} (R_{pp} + \sigma_n^2 I)^{-1}$$

- $R_{pp} \in \mathbb{R}^{P \times P}$: 파일럿 간 주파수 자기상관 행렬
- $R_{hp} \in \mathbb{R}^{N \times P}$: 전체 대상 서브캐리어와 파일럿 서브캐리어 간의 상호상관 행렬
- $\sigma_n^2$: 목표 잡음 분산 (SNR 가정치)
- $W$: 최적 사전 계산 가중치 행렬

### 주파수 상관 함수 모델
지수 전력 지연 프로파일(Exponential PDP)을 가정할 때, 서브캐리어 간격 $\Delta k$에 따른 주파수 상관 함수는 다음과 같이 모델링됩니다:
$$R_f(\Delta k) = \frac{1}{1 + (2\pi \cdot \Delta k \cdot \Delta f \cdot \tau_{\text{rms}})^2}$$

- $\Delta f = 30 \text{ kHz}$ (SCS)
- $\tau_{\text{rms}} = 200 \text{ ns}$ (Typical Urban / EPA 지연 확산)

---

## 3. 구조적 구현 및 최적화

### 3.1 심볼별 가중치 분할
SSB 4개 심볼 중 PBCH가 점유하는 영역의 형태에 따라 가중치 행렬이 구분됩니다:

1. **심볼 1 및 심볼 3 (전체 PBCH 심볼)**:
   - 총 20 PRB = 240 RE
   - 파일럿 개수: 60개 (4 RE마다 1개)
   - 가중치 행렬 크기: $60 \times 240$ LMMSE 테이블
2. **심볼 2 (SSS 공유 심볼)**:
   - 중앙 144 RE는 SSS(Secondary Synchronization Signal)가 점유.
   - SSS 좌측 48 RE (12 파일럿) 및 우측 48 RE (12 파일럿)
   - 가중치 행렬 크기: $12 \times 48$ LMMSE 테이블 2개

### 3.2 고정소수점 양자화 및 SIMD 가속
- **양자화**: 부동소수점 가중치 행렬을 16-bit 부호 있는 정수 `Q15` ($2^{15} = 32768$) 형식으로 양자화하여 [nr_pbch_lmmse_tables.h](file:///home/i2coinslab/workspace/oai5g/openair1/PHY/NR_UE_ESTIMATION/nr_pbch_lmmse_tables.h)에 배치.
- **SIMD 벡터 연산**:
  - 파일럿 복소 심볼과 실수 가중치 벡터 간의 곱셈-누산:
  - OAI 내부 최적화 함수 `multadd_real_vector_complex_scalar()`를 활용하여 x86 AVX2 및 ARM NEON 아키텍처에서 오버헤드 없이 실시간 스트리밍 복호화를 달성.

---

## 4. 제어 인터페이스

- **C 코드 함수**: `nr_pbch_channel_estimation_lmmse()` in [nr_dl_channel_estimation.c](file:///home/i2coinslab/workspace/oai5g/openair1/PHY/NR_UE_ESTIMATION/nr_dl_channel_estimation.c)
- **CLI 옵션**:
  - `nr-uesoftmodem --pbch-ch-est [0|1]` (0: FIR, 1: LMMSE)
  - `nr_pbchsim -E [0|1]`

---

## 5. 성능 검증 결과

자세한 벤치마크 수치 및 그래프 비교는 [[synthesis/pbch-channel-estimation-comparison|PBCH 추정 알고리즘 벤치마크]]를 참조하십시오.
- **SNR -12 dB**: BLER 62.0% $\rightarrow$ 1.4%
- **유효 SNR 이득**: 약 **1.5 ~ 2.0 dB**
