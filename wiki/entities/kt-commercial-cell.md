---
title: "KT 상용 5G NR n78 셀 관측 특성"
type: entity
tags:
  - 5g-nr
  - telco
  - kt
  - n78
  - commercial-cell
created: 2026-11-06
updated: 2026-11-06
sources:
  - "[[wiki/raw/raw_kt_5g_sync_findings]]"
aliases:
  - "KT Commercial Cell"
  - "KT n78"
---

# KT 상용 5G NR n78 셀 관측 특성

## 1. 개요 및 RF 프로파일

국내 이동통신사 KT의 상용 5G 기지국(Sub-6 GHz Band n78, 할당대역 3.50~3.60 GHz)으로부터 20개 후보 주파수 자동 스위퍼를 통해 실시간 OTA로 탐색·동기화에 성공한 실측 데이터입니다.

- **원천 로그/데이터**: [logs/kt_scan_20261106_140347/candidate_10_3547.500MHz.log](file:///home/i2coinslab/workspace/oai5g/logs/kt_scan_20261106_140347/candidate_10_3547.500MHz.log)
- **원천 보고서**: [wiki/raw/raw_kt_5g_sync_findings.md](file:///home/i2coinslab/workspace/oai5g/wiki/raw/raw_kt_5g_sync_findings.md)

### 주요 RF 측정 파라미터
| 파라미터 | 측정값 | 설명 |
| :--- | :--- | :--- |
| **최적 중심 주파수** | `3.54750 GHz` (`3547.500 MHz`) | 20개 후보 중 유일하게 완전 동기화 달성 |
| **SSB 동기 래스터** | `GSCN 7881` | ARFCN 636672 (SSB 주파수 `3.55008 GHz`) |
| **SSB 서브캐리어 오프셋** | `272` | 캐리어 중심과 SSB 중심 간격 |
| **물리 셀 ID (PCI)** | `325` | $N_{ID}^{(2)}=1, N_{ID}^{(1)}=108$, SSB 인덱스 = 1 |
| **PSS 피크 상관 전력** | `63 dB` | 평균 잡음(53 dB) 대비 **+10 dB 마진** |
| **RSRP** | `16 dB/RE` | `adjust_rxgain = 34 dB` |
| **초기 반송파 오프셋(CFO)** | `-3,143 Hz` | B210 TCXO 오차 보정치 |

---

## 2. 동기화 프로토콜 거동

1. **GSCN 래스터 탐색**:
   - 중심주파수 3547.5 MHz (51 PRB 수신 대역) 설정 시 OAI 단말은 8개 GSCN(7876~7883)을 탐색.
   - GSCN 7881 (3550.08 MHz, Offset 272)에서 PSS 피크 검출.
2. **PBCH 디코딩 및 셀 확정**:
   - `Initial sync: pbch decoded sucessfully, ssb index 1` 달성.
   - Polar MIB 무결성 확인 및 물리 셀 ID **PCI 325** 확정.
3. **물리 계층 동기 완료**:
   - `[UE0] In synch, rx_offset 151394 samples`
   - `[UE 0] Measured Carrier Frequency offset -3143 Hz`
   - `Initial sync successful, PCI: 325`
