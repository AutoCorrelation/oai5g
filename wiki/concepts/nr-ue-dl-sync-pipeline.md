---
title: "NR-UE 다운링크 동기화 파이프라인"
type: concept
tags:
  - 5g-nr
  - phy
  - dl-sync
  - pss
  - sss
  - pbch
  - rach
created: 2026-11-06
updated: 2026-11-06
sources:
  - "[[wiki/sources/src-oai-dl-sync-findings]]"
aliases:
  - "DL Synchronization Pipeline"
  - "초기 셀 동기화 파이프라인"
---

# NR-UE 다운링크 동기화 파이프라인

## 1. 개요

5G NR 단말(UE)이 전원을 켜거나 셀 탐색(Initial Cell Search)을 수행할 때, 기지국(gNB)이 주기적으로 브로드캐스팅하는 SSB(Synchronization Signal Block)를 검출하여 프레임 타이밍, 물리 셀 식별자(PCI), 주파수 오프셋, 기본 시스템 정보(MIB)를 획득하는 일련의 물리/상위 계층 절차입니다.

---

## 2. 단계별 동기화 흐름

```mermaid
flowchart TD
    A["1. 캐리어 주파수 설정 & GSCN 스캔"] --> B["2. PSS 시간-주파수 상호상관 (137 RE)"]
    B -->|피크 검출| C["3. FFO(분수 주파수 오프셋) 추정 & RF LO 재튜닝"]
    C --> D["4. SSS 교차상관 & N_ID^(1) 검출"]
    D -->|N_ID^(cell) 확정| E["5. PBCH DM-RS 시퀀스 생성 & 채널 추정"]
    E -->|FIR 또는 LMMSE| F["6. PBCH Polar 디코딩 & CRC-24C 검사"]
    F -->|성공| G["7. MIB 파싱 (k_SSB, SIB1 구성 정보)"]
    G --> H{"cellBarred 여부"}
    H -->|barred| I["셀 탐색 폴백 (SKT 케이스)"]
    H -->|not barred| J["8. PDCCH 모니터링 (Type0-PDCCH / CORESET 0)"]
    J --> K["9. PDSCH SIB1 디코딩"]
    K --> L["10. Random Access (Msg1 PRACH 송신 & Msg2 RAR 수신)"]
```

### 상세 절차 설명

1. **GSCN 주파수 스캔**:
   - 3GPP TS 38.104에 정의된 동기 래스터(Global Synchronization Channel Number)를 탐색.
   - OAI CLI `--ue-scan-carrier` 옵션으로 대역 전체의 SSB 후보 위치 자동 순회.

2. **PSS 검출 ($N_{ID}^{(2)}$)**:
   - m-시퀀스 기반 길이 127인 3가지 PSS 신호($N_{ID}^{(2)} \in \{0, 1, 2\}$)와 수신 신호 간 시간 도메인 상호상관 연산 수행.
   - 상관 피크가 평균 잡음 대비 임계 마진(통상 30~40 dB 이상)을 초과할 때 동기 획득.

3. **반송파 주파수 오프셋(CFO) 추정 및 보정**:
   - PSS의 시간 영역 켤레 대칭성을 이용해 분수 주파수 오프셋(FFO, Fractional Frequency Offset)을 추정.
   - 추정된 주파수 오차를 USRP의 UHD RF LO 주파수(`nrue_ru_set_freq()`)에 직접 피드백하여 하드웨어 레벨에서 잔류 CFO 제거.

4. **SSS 검출 및 PCI 획득 ($N_{ID}^{(1)}$)**:
   - 골드 시퀀스 기반 336가지 SSS 신호와 주파수 영역 상관.
   - 물리 셀 ID 산출:
     $$N_{ID}^{\text{cell}} = 3 N_{ID}^{(1)} + N_{ID}^{(2)} \quad (0 \sim 1007)$$

5. **PBCH DM-RS 채널 추정**:
   - $N_{ID}^{\text{cell}}$ 및 SSB 인덱스로 초기화된 골드 시퀀스를 생성.
   - **기존 방식**: 3-tap FIR 선형 보간 필터.
   - **개선 방식**: [[concepts/lmmse-pbch-channel-estimation|LMMSE PBCH 채널 추정기]] 적용 (다중경로 환경에서 SNR 1.5~2.0 dB 이득).

6. **Polar 복호화 및 MIB 획득**:
   - PBCH 페이로드 디코딩 후 CRC-24C 무결성 확인.
   - MIB로부터 서브캐리어 오프셋($k_{\text{SSB}}$), SIB1 검색 공간(`pdcch-ConfigSIB1`), 하프프레임 비트 등을 취득.

7. **상위 계층 연계 및 RACH 절차**:
   - MIB 내 `cellBarred` 플래그 확인 (차단 시 동기 루프로 복귀).
   - 비차단 시 CORESET 0에서 DCI Format 1_0 수신 $\rightarrow$ PDSCH SIB1 복호 $\rightarrow$ PRACH Occasion 선정 및 Msg1 Preamble 송신.

---

## 3. 동기화 실패 사유 진단 코드

OAI 소스코드([nr_initial_sync.c](file:///home/i2coinslab/workspace/oai5g/openair1/PHY/NR_UE_TRANSPORT/nr_initial_sync.c))에 새로 도입된 세부 진단 로그:

| 진단 태그 | 실패 원인 및 세부 분석 |
| :--- | :--- |
| `[REASON: PSS_NOT_FOUND]` | PSS 피크 전력이 잡음 플로어 대비 미달. RF 안테나 이득 부족, 대역 불일치, 극심한 페이딩. |
| `[REASON: SSS_NOT_FOUND]` | PSS는 통과했으나 잔류 CFO가 크거나 위상 왜곡으로 인해 SSS 골드 시퀀스 매칭 실패. |
| `[REASON: POLAR_CRC_FAIL]` | PSS/SSS/PCI 획득은 성공했으나, 채널 추정 오류 또는 수신 SNR 미달로 Polar CRC 불일치 발생. (LMMSE 도입으로 대폭 개선된 단계) |
