---
title: "국내 이동통신 3사(SKT, KT, LGU+) 5G NR n78 상용망 동기화 종합 비교 분석"
type: synthesis
tags:
  - 5g-nr
  - telco
  - skt
  - kt
  - lguplus
  - n78
  - comparison
  - synthesis
created: 2026-11-06
updated: 2026-11-06
sources:
  - "[[wiki/entities/sk-telecom-commercial-cell]]"
  - "[[wiki/entities/lguplus-commercial-cell]]"
  - "[[wiki/entities/kt-commercial-cell]]"
aliases:
  - "Korean Telco 3-Carrier 5G Comparison"
  - "통신 3사 n78 동기화 비교"
---

# 국내 이동통신 3사(SKT, KT, LGU+) 5G NR n78 상용망 동기화 종합 비교 분석

## 1. 개요

OAI 5G NR-UE 및 USRP B210을 활용하여 국내 이동통신 3사(LG U+, KT, SK Telecom)의 3GPP Band n78 상용 기지국 무선 신호를 실시간 OTA(Over-the-Air)로 수신하고 다운링크 초기 동기화(Initial Sync)를 달성한 전수 측정 비교 데이터입니다.

---

## 2. 통신 3사 상용 기지국 측정 파라미터 종합 비교표

| 파라미터 | LG U+ | KT | SK Telecom |
| :--- | :---: | :---: | :---: |
| **할당 대역** | `3.42 GHz ~ 3.52 GHz` | `3.50 GHz ~ 3.60 GHz` | `3.60 GHz ~ 3.70 GHz` |
| **동기 최적 중심 주파수** | **`3.45000 GHz`** | **`3.54750 GHz`** | **`3.65520 GHz`** |
| **SSB 중심 주파수** | **`3.45072 GHz`** | **`3.55008 GHz`** | **`3.65232 GHz`** |
| **동기 래스터 (GSCN)** | **`7812`** | **`7881`** | **`7952`** |
| **SSB Subcarrier Offset** | **`210`** | **`272`** | **`90`** |
| **물리 셀 ID (PCI)** | **`960`** | **`325`** | **`508`** |
| **$N_{ID}^{(2)}$ / $N_{ID}^{(1)}$** | $0$ / $320$ | $1$ / $108$ | $1$ / $169$ |
| **검출 SSB Beam Index** | Index 4 (또는 0, 5) | Index 1 | Index 1 |
| **PSS 상관 피크 전력** | 68 ~ 115 dB | 63 dB | 109 dB |
| **수신 RSRP** | 20 ~ 69 dB/RE | 16 dB/RE | 67 dB/RE |
| **측정 CFO (B210 편차)** | `-3,170 Hz ~ -3,793 Hz` | **`-3,143 Hz`** | **`-3,911 Hz`** |
| **단말 프로토콜 거동** | SIB1 수신 & PRACH Msg1 송신 성공 (Msg2 RAR LDPC 미체결) | MIB 디코딩 및 물리 계층 In-Sync 완벽 달성 | MIB 디코딩 성공 후 `cellBarred` 감지 정상 폴백 |

---

## 3. 핵심 기술 통찰 및 분석

### 3.1 GSCN과 서브캐리어 오프셋 관계
3GPP TS 38.104에 따른 $F_{\text{SSB}} = 3000\text{ MHz} + (GSCN - 7499) \times 1.44\text{ MHz}$ 공식이 3사 모두에서 일관되게 입증되었습니다:
- **LGU+**: GSCN 7812 $\rightarrow 3000 + 313 \times 1.44 = 3450.72\text{ MHz}$
- **KT**: GSCN 7881 $\rightarrow 3000 + 382 \times 1.44 = 3550.08\text{ MHz}$
- **SKT**: GSCN 7952 $\rightarrow 3000 + 453 \times 1.44 = 3652.32\text{ MHz}$

### 3.2 USRP B210 발진기(TCXO) 특성 재확인
- 3.45 GHz ~ 3.65 GHz의 모든 대역에서 측정된 반송파 주파수 오프셋(CFO)은 **`-3.1 kHz ~ -3.9 kHz`** 범위로 매우 일정하게 나타났습니다.
- 이는 수신기 하드웨어(B210 내장 TCXO)의 약 $-1.0 \text{ ppm}$ 음의 주파수 편차에 기인한 것이며, OAI의 시간-주파수 켤레 대칭 FFO 추정 알고리즘(`--ue-fo-compensation`)이 이를 실시간 하드웨어 피드백으로 완벽히 상쇄하고 있음을 보여줍니다.

### 3.3 통신 3사별 상위 계층 정책 차이
- **SKT**: MIB 방송 정보에 `cellBarred = barred`를 설정하여 미인가 테스트 단말의 불필요한 캠핑 시도를 원천 차단함.
- **LG U+**: `cellBarred = notBarred`로 설정되어 단말이 SIB1 디코딩 후 MAC 계층의 4-Step CBRA 절차(Msg1 PRACH 송출)까지 자율 전이됨.
- **KT**: 중심주파수 3547.5 MHz 지점에서 매우 안정적인 물리 계층 셀 획득(PCI 325) 및 MIB 복호화를 달성함.
