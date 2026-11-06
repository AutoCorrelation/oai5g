---
title: "USRP B210 하드웨어 및 시스템 특성"
type: entity
tags:
  - sdr
  - usrp
  - b210
  - hardware
  - uhd
created: 2026-11-06
updated: 2026-11-06
sources:
  - "[[wiki/sources/src-oai-dl-sync-findings]]"
aliases:
  - "Ettus USRP B210"
  - "B210"
---

# USRP B210 하드웨어 및 시스템 특성

## 1. 개요

Ettus Research / NI의 USB 3.0 버스 구동 범용 소프트웨어 정의 라디오(SDR) 플랫폼입니다. OAI 5G NR-UE의 실시간 OTA(Over-the-Air) 실험 및 원시 I/Q 수집에 널리 활용됩니다.

- **RF 프론트엔드**: AD9361 RFIC (70 MHz ~ 6 GHz)
- **호스트 인터페이스**: USB 3.0 Type-B
- **안테나 포트**: RX2 (수신 전용 포트 사용 권장)

---

## 2. 5G NR 수신 시 핵심 특성 및 제약 사항

### 2.1 샘플링 레이트 및 FFT Size 모드

1. **Full Sampling 모드 (FFT Size 1024, 서브샘플링 없음 - 기본 권장)**:
   - `-E` 옵션을 부여하지 않은 상태(`threequarter_fs = 0`).
   - 샘플링 속도: **$30.72\text{ Msps}$** ($30,720,000\text{ samples/sec}$).
   - OFDM 심볼 크기(FFT Size): **`1024`**, CP 길이: $72 / 88$.
   - 3GPP 표준 100% 원본 해상도로 수신하며, USB 3.0 버스가 안정적일 때 가장 정확한 상관 및 채널 추정이 가능함.

2. **3/4 서브샘플링 모드 (FFT Size 768, `-E` 옵션)**:
   - `-E` 옵션을 명시할 때 적용(`threequarter_fs = 1`).
   - 샘플링 속도: **$23.04\text{ Msps}$**, FFT Size: **`768`**, CP 길이: $54 / 66$.
   - 호스트 PC의 USB 컨트롤러 대역폭이 불안정하여 샘플 드롭(`U` 마커)이 발생할 때 완충 대안으로 사용.

### 2.2 TCXO 발진기 주파수 오프셋
- **클록 소스**: B210 내장 온도보상 크리스털 오실레이터(TCXO, 약 2.5 ppm 규격).
- **실측 CFO**: 중심 주파수 $3.4 \sim 3.6 \text{ GHz}$ 대역 수신 시 기지국 기준 **약 $-3.7 \text{ kHz} \sim -4.0 \text{ kHz}$**의 초기 주파수 편차가 일관되게 발생.
- **수신 영향**:
  - OAI의 PSS 분수 주파수 오프셋(FFO) 추정기가 이 편차를 감지하고, UHD의 국부 발진기(LO)를 $-3.9 \text{ kHz}$ 보정하여 재튜닝함으로써 SSS 및 PBCH를 무결하게 수신할 수 있음.

---

## 3. 관련 도구 및 사용법

- **40ms I/Q 수집**: [dump_usrp_40ms.py](file:///home/i2coinslab/workspace/oai5g/tools/scripts/dump_usrp_40ms.py)
  - 23.04 Msps 기준 40ms 분량인 $1,228,800$ 샘플의 raw I/Q 스트림을 캡처하여 파일로 보관.
- **실시간 OTA CRC 평가**: [run_usrp_pbch_eval.py](file:///home/i2coinslab/workspace/oai5g/tools/scripts/run_usrp_pbch_eval.py)
  - B210 실시간 수신 신호의 PBCH CRC 성공률, 실패 원인 분류, RSRP, CFO를 실시간 로깅.
