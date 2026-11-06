---
title: "LLM Wiki Index"
type: index
updated: 2026-11-06
---

# LLM Wiki Index (지식 베이스 색인)

> 본 색인은 `llm-wiki.md` 원칙에 따라 구축된 지식 베이스의 모든 문서를 카테고리별로 일목요연하게 제공하는 중앙 허브입니다.
> 에이전트는 새로운 소스를 인제스트하거나 문서를 갱신할 때 본 색인을 동기화합니다.

- **위키 규약 및 지침**: [[SCHEMA|위키 스키마 & 운영 가이드 (SCHEMA.md)]]
- **작업 타임라인**: [[log|위키 변경 및 운영 기록 (log.md)]]

---

## 1. 원천 소스 요약 (Sources)

| 문서 링크 | 요약 설명 | 태그 |
| :--- | :--- | :--- |
| [[sources/src-oai-dl-sync-findings\|src-oai-dl-sync-findings]] | OAI 5G NR-UE 다운링크 동기화, LMMSE 개선 및 SKT/LGU+ 상용망 실측 종합 보고서 요약 | `#source-digest`, `#dl-sync`, `#pbch` |

---

## 2. 핵심 개념 및 이론 (Concepts)

| 문서 링크 | 요약 설명 | 태그 |
| :--- | :--- | :--- |
| [[concepts/lmmse-pbch-channel-estimation\|lmmse-pbch-channel-estimation]] | Wiener-Hopf 기반 주파수 상관 행렬, SIMD 최적화 및 PBCH 채널 추정 알고리즘 | `#phy`, `#channel-estimation`, `#lmmse` |
| [[concepts/nr-ue-dl-sync-pipeline\|nr-ue-dl-sync-pipeline]] | PSS/SSS 탐색부터 CFO 보정, PBCH Polar 복호화 및 RACH 진입까지의 전체 동기화 파이프라인 | `#phy`, `#dl-sync`, `#pss`, `#sss`, `#rach` |

---

## 3. 엔티티 및 하드웨어 (Entities)

| 문서 링크 | 요약 설명 | 태그 |
| :--- | :--- | :--- |
| [[entities/usrp-b210\|usrp-b210]] | 3/4 서브샘플링(23.04 Msps) 필수성과 TCXO 발진기 주파수 편차(-3.8 kHz)를 포함한 SDR 하드웨어 특성 | `#sdr`, `#usrp`, `#b210`, `#hardware` |
| [[entities/sk-telecom-commercial-cell\|sk-telecom-commercial-cell]] | n78 대역 3.6552 GHz (GSCN 7952, PCI 508) 기지국 실측 데이터 및 `cellBarred` 차단 거동 | `#telco`, `#skt`, `#n78`, `#commercial-cell` |
| [[entities/lguplus-commercial-cell\|lguplus-commercial-cell]] | n78 대역 3.4500 GHz (GSCN 7812, PCI 960) 기지국 실측, PRACH Msg1 송신 및 Msg2 RAR 수신 거동 | `#telco`, `#lguplus`, `#n78`, `#rach` |
| [[entities/kt-commercial-cell\|kt-commercial-cell]] | n78 대역 3.5475 GHz (GSCN 7881, PCI 325) 기지국 실측 데이터 및 동기화 특성 | `#telco`, `#kt`, `#n78`, `#commercial-cell` |
| [[entities/kt-commercial-cell-sweep\|kt-commercial-cell-sweep]] | KT n78 대역(3.50~3.60 GHz) 20개 후보 주파수 분할 스캔 및 다운링크 동기화 설계 | `#telco`, `#kt`, `#n78`, `#frequency-sweep` |

---

## 4. 종합 분석 및 벤치마크 (Synthesis)

| 문서 링크 | 요약 설명 | 태그 |
| :--- | :--- | :--- |
| [[synthesis/pbch-channel-estimation-comparison\|pbch-channel-estimation-comparison]] | 3GPP EPA 다중경로 채널에서 기존 FIR 대비 LMMSE의 SNR 1.5~2.0 dB 이득 및 BLER 정량 비교 | `#benchmark`, `#pbch`, `#lmmse` |
| [[synthesis/korean-telco-3sa-n78-comparison\|korean-telco-3sa-n78-comparison]] | 국내 이동통신 3사(SKT, KT, LGU+) Band n78 상용망 동기화 파라미터 종합 비교 분석 | `#telco`, `#comparison`, `#synthesis`, `#n78` |
