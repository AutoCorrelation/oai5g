---
title: "KT 상용 5G NR n78 주파수 탐색 및 다운링크 동기화 설계"
type: entity
tags:
  - 5g-nr
  - telco
  - kt
  - n78
  - frequency-sweep
  - initial-sync
created: 2026-11-06
updated: 2026-11-06
sources:
  - "[[wiki/entities/sk-telecom-commercial-cell]]"
  - "[[wiki/entities/lguplus-commercial-cell]]"
aliases:
  - "KT 5G n78 Sweep"
  - "KT 주파수 스캔"
---

# KT 상용 5G NR n78 주파수 탐색 및 다운링크 동기화 설계

## 1. 개요 및 배경

국내 5G 이동통신 3사(LG U+, KT, SKT) 중 SKT(3.60~3.70 GHz)와 LG U+(3.42~3.52 GHz)는 사전 실측을 통해 중심 주파수, 검출 GSCN 및 SSB 서브캐리어 오프셋이 규명되었습니다.
본 문서는 **KT의 3GPP Band n78 할당 대역(3.50 GHz ~ 3.60 GHz, 100 MHz 폭)**을 대상으로, 20개의 후보 중심 주파수로 분할하여 순차적으로 다운링크 초기 동기화(Initial Sync)를 탐색하고 최적의 중심 주파수를 도출하는 자동화 스위프 설계입니다.

---

## 2. 주파수 분할 및 탐색 범위

- **KT 총 대역폭**: $3500.000\text{ MHz} \sim 3600.000\text{ MHz}$ ($100\text{ MHz}$)
- **후보 주파수 수**: 20개 지점
- **주파수 간격 ($\Delta f$)**: $5.000\text{ MHz}$
- **단말 수신 대역폭**: 51 PRB @ 30 kHz SCS = $18.36\text{ MHz}$
- **인접 후보 간 오버랩**: $18.36\text{ MHz} - 5.0\text{ MHz} = 13.36\text{ MHz}$ (약 72.8% 중첩)
  - $\rightarrow$ 대역 내 모든 SSB GSCN 래스터가 최소 2~3회 이상 수신 윈도우 내에 포착되므로 블라인드 사각지대 부재.

### 20개 후보 주파수 목록
| 번호 | 중심 주파수 (MHz) | 중심 주파수 (Hz) | 수신 주파수 범위 (MHz) |
| :---: | :---: | :---: | :---: |
| **01** | 3502.500 | 3,502,500,000 | 3493.32 ~ 3511.68 |
| **02** | 3507.500 | 3,507,500,000 | 3498.32 ~ 3516.68 |
| **03** | 3512.500 | 3,512,500,000 | 3503.32 ~ 3521.68 |
| **04** | 3517.500 | 3,517,500,000 | 3508.32 ~ 3526.68 |
| **05** | 3522.500 | 3,522,500,000 | 3513.32 ~ 3531.68 |
| **06** | 3527.500 | 3,527,500,000 | 3518.32 ~ 3536.68 |
| **07** | 3532.500 | 3,532,500,000 | 3523.32 ~ 3541.68 |
| **08** | 3537.500 | 3,537,500,000 | 3528.32 ~ 3546.68 |
| **09** | 3542.500 | 3,542,500,000 | 3533.32 ~ 3551.68 |
| **10** | 3547.500 | 3,547,500,000 | 3538.32 ~ 3556.68 |
| **11** | 3552.500 | 3,552,500,000 | 3543.32 ~ 3561.68 |
| **12** | 3557.500 | 3,557,500,000 | 3548.32 ~ 3566.68 |
| **13** | 3562.500 | 3,562,500,000 | 3553.32 ~ 3571.68 |
| **14** | 3567.500 | 3,567,500,000 | 3558.32 ~ 3576.68 |
| **15** | 3572.500 | 3,572,500,000 | 3563.32 ~ 3581.68 |
| **16** | 3577.500 | 3,577,500,000 | 3568.32 ~ 3586.68 |
| **17** | 3582.500 | 3,582,500,000 | 3573.32 ~ 3591.68 |
| **18** | 3587.500 | 3,587,500,000 | 3578.32 ~ 3596.68 |
| **19** | 3592.500 | 3,592,500,000 | 3583.32 ~ 3601.68 |
| **20** | 3597.500 | 3,597,500,000 | 3588.32 ~ 3606.68 |

---

## 3. 실행 도구 및 파라미터

- **도구 경로**: [tools/scripts/scan_kt_frequencies.py](file:///home/i2coinslab/workspace/oai5g/tools/scripts/scan_kt_frequencies.py)
- **래퍼 스크립트**: [tools/scripts/scan_kt_frequencies.sh](file:///home/i2coinslab/workspace/oai5g/tools/scripts/scan_kt_frequencies.sh)
- **주요 실행 파라미터**:
  - `-r 51`: 51 PRB (대역폭 18.36 MHz)
  - `--numerology 1`: 30 kHz SCS
  - `--band 78`: 3GPP Band n78
  - `-E`: 3/4 서브샘플링 (23.04 Msps)
  - `--ue-scan-carrier`: 대역폭 내 GSCN 자동 래스터 스캔
  - `--ue-fo-compensation`: PSS 기반 반송파 오프셋 하드웨어 보정
  - `--pbch-ch-est 1`: LMMSE 채널 추정 적용 (다중경로 1.5~2.0 dB 이득)
  - `--sss-threshold 800`: SSS 상관 임계값
  - `-d 10.0`: 후보 주파수당 체류 시간(Dwell Time) 10초

---

## 4. 실시간 로그 파싱 및 동기 완료 판정 기준

1. `Scanning GSCN: <gscn>, with SSB offset: <offset>`: 기지국 동기 래스터 탐색 확인.
2. `Peak found at pos <pos>, val = <val> dB power over signal avg <avg> dB`: PSS 검출 및 신호 마진 확인.
3. `Initial sync: pbch decoded sucessfully, ssb index <idx>`: Polar CRC 통과.
4. `Cell Detected with GSCN: <gscn>, SSB SC offset: <offset>, PSS Corr peak: <peak>`: 셀 식별 확정.
5. `Initial sync successful, PCI: <pci>` & `UE synchronized!`: 최종 동기화 완료 및 최적 중심 주파수 판정.
