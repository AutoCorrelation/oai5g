---
title: "LG U+ 상용 5G NR n78 셀 관측 특성"
type: entity
tags:
  - 5g-nr
  - telco
  - lguplus
  - n78
  - commercial-cell
  - rach
created: 2026-11-06
updated: 2026-11-06
sources:
  - "[[wiki/sources/src-oai-dl-sync-findings]]"
aliases:
  - "LG Uplus Cell"
  - "LGU+ n78"
---

# LG U+ 상용 5G NR n78 셀 관측 특성

## 1. 개요 및 RF 프로파일

국내 이동통신사 LG U+의 상용 5G 기지국(Sub-6 GHz Band n78)으로부터 수신한 실외 OTA 무선 신호의 물리 파라미터 및 관측 데이터입니다.

- **원천 로그/데이터**: [lgu_40ms.json](file:///home/i2coinslab/workspace/oai5g/lgu_40ms.json), [logLG.txt](file:///home/i2coinslab/workspace/oai5g/logLG.txt)

### 주요 RF 측정 파라미터
| 파라미터 | 측정값 | 설명 |
| :--- | :--- | :--- |
| **중심 주파수** | `3.45000 GHz` | Band n78, 51 PRB |
| **SSB 동기 래스터** | `GSCN 7812` | ARFCN 630048 (주파수 3.45072 GHz) |
| **SSB 서브캐리어 오프셋** | `210` | 캐리어 중심과 SSB 중심 간 서브캐리어 간격 |
| **물리 셀 ID (PCI)** | `960` | $N_{ID}^{(2)}=0, N_{ID}^{(1)}=320$, SSB 인덱스 = 4 |
| **PSS 피크 수신 전력** | `115 dB` | 평균 잡음(72 dB) 대비 **+43 dB SNR 마진** |
| **RSRP** | `69 dB/RE` | `adjust_rxgain = -19 dB` |
| **초기 반송파 오프셋(CFO)** | `-3,707 Hz ~ -3,793 Hz` | B210 TCXO 오차 범위 내 일치 |

---

## 2. 프로토콜 거동: Random Access 절차 진입

SKT 셀과 달리 LG U+ 셀은 셀 차단(`cellBarred = notBarred`) 상태였으며, 단말이 SIB1을 수신하고 Random Access(초기 접속) 절차에 진입하였습니다.

```mermaid
sequenceDiagram
    participant UE as OAI NR-UE (USRP B210)
    participant gNB as LG U+ 상용 gNB
    
    gNB->>UE: SSB (PSS, SSS, PBCH MIB) 수신
    Note over UE: PCI 960 확정, MIB 복호 성공
    gNB->>UE: SIB1 (PDCCH CORESET 0 + PDSCH)
    Note over UE: 슬롯 스케줄러 스레드 전이 성공
    UE->>gNB: Msg1 (PRACH Preamble) 송신 (Slot 4, Symbol 8)
    gNB->>UE: Msg2 (Random Access Response)
    Note over UE: [PHY] Received a RAR-Msg2 but LDPC decode failed
    Note over UE: Response window timer expired -> RRC IDLE
```

### Msg2 RAR 복호 실패 원인 분석
- **현상**: 단말이 PRACH Msg1을 정상 송신하고 기지국의 응답(Msg2 RAR) 슬롯을 수신하였으나, PDSCH 데이터 블록 복호화 시 `LDPC decode failed` 에러 발생.
- **주요 원인**:
  1. **타이밍 어드밴스(Timing Advance, TA) 미반영**: 단말과 기지국 간 전파 지연으로 인한 상향링크 심볼 정렬 오차.
  2. **상향링크 전송 전력(TX Power) 부족**: 옥외 원거리 상용 기지국에 B210의 저출력 RF 송신 신호가 충분한 전력으로 도달하지 못했을 가능성.
  3. **수신 SNR 미달**: 상용 기지국 PDSCH 할당 자원의 간섭 및 신호 강도 부족으로 LDPC 반복 디코딩 임계값 초과 실패.
