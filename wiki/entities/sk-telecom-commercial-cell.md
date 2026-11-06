---
title: "SK Telecom 상용 5G NR n78 셀 관측 특성"
type: entity
tags:
  - 5g-nr
  - telco
  - skt
  - n78
  - commercial-cell
created: 2026-11-06
updated: 2026-11-06
sources:
  - "[[wiki/sources/src-oai-dl-sync-findings]]"
aliases:
  - "SK Telecom Cell"
  - "SKT n78"
---

# SK Telecom 상용 5G NR n78 셀 관측 특성

## 1. 개요 및 RF 프로파일

국내 이동통신사 SK Telecom의 상용 5G 기지국(Sub-6 GHz Band n78)으로부터 수신한 실외 OTA 무선 신호의 물리 파라미터 및 관측 데이터입니다.

- **원천 로그/데이터**: [skt_40ms.json](file:///home/i2coinslab/workspace/oai5g/skt_40ms.json), [logSKT.txt](file:///home/i2coinslab/workspace/oai5g/logSKT.txt)

### 주요 RF 측정 파라미터
| 파라미터 | 측정값 | 설명 |
| :--- | :--- | :--- |
| **중심 주파수** | `3.65520 GHz` | Band n78, 51 PRB (대역폭 20 MHz 상당) |
| **SSB 동기 래스터** | `GSCN 7952` | ARFCN 643488 (주파수 3.65232 GHz) |
| **SSB 서브캐리어 오프셋** | `90` | 캐리어 중심과 SSB 중심 간 서브캐리어 간격 |
| **물리 셀 ID (PCI)** | `508` | $N_{ID}^{(2)}=1, N_{ID}^{(1)}=169$, SSB 인덱스 = 1 |
| **PSS 피크 수신 전력** | `109 dB` | 평균 잡음(70 dB) 대비 **+39 dB SNR 마진** |
| **RSRP** | `67 dB/RE` | `adjust_rxgain = -17 dB` |
| **초기 반송파 오프셋(CFO)** | `-3,911 Hz` | 수신기 B210 TCXO 편차 보정치 |

---

## 2. 프로토콜 거동 및 분석

### MIB 복호화 및 셀 차단 (`cellBarred = barred`)
- OAI NR-UE는 PSS 및 SSS 동기화에 완벽히 성공한 후, PBCH DMRS 기반 채널 추정을 거쳐 Polar MIB를 무결하게 복호화하였습니다.
- 복호화 직후 MAC 계층 로그:
  ```
  [MAC] Cell is barred. Going back to sync mode.
  ```
- **원인 분석**:
  - 국내 상용 통신망 기지국은 일반/미인증 단말의 임의 캠핑 및 망 진입을 방어하기 위해 MIB 필드 내 `cellBarred`를 `barred`(차단)로 브로드캐스팅합니다.
  - OAI 단말은 3GPP 표준(TS 38.331)에 따라 정상적으로 차단 플래그를 수신하고 초기 셀 탐색 루프로 폴백했습니다.
