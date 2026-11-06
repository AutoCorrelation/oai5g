# LLM Wiki Activity Log

본 문서는 위키에 수행된 모든 작업(Ingest, Query, Lint, Refactor)을 시간 순서대로 누적 기록하는 변경 이력입니다.
형식: `## [YYYY-MM-DD] <작업종류> | <작업 제목>`

---

## [2026-11-06] init | LLM Wiki 인프라 구축 및 규약 제정
- **목적**: `llm-wiki.md`의 아키텍처에 따라 지속 축적형 LLM 위키 지식 베이스 초기화.
- **구조 생성**:
  - `wiki/raw/`: 불변 원천 자료 보관 디렉토리
  - `wiki/sources/`: 원천 자료 요약 및 소화 문서
  - `wiki/concepts/`: 기술 개념, 알고리즘, 프로토콜 규격
  - `wiki/entities/`: 구체적 장비, 대상 통신사, 모듈
  - `wiki/synthesis/`: 비교 분석, 벤치마크, 합성 통찰
- **규약 제정**: [wiki/SCHEMA.md](file:///home/i2coinslab/workspace/oai5g/wiki/SCHEMA.md) 작성 (Frontmatter, Ingest/Query/Lint 운영 프로토콜).
- **색인 생성**: [wiki/index.md](file:///home/i2coinslab/workspace/oai5g/wiki/index.md) 생성.

---

## [2026-11-06] refactor | 단일 안테나(ANT 1) 및 서브샘플링 없는 FFT size 1024 모드 전환
- **목적**: 사용자의 요청에 따라 `-E`(3/4 서브샘플링)를 제거하고 1x1 단일 안테나, 정규 샘플링(30.72 Msps), FFT size 1024 기본 모드로 스캐너 스크립트 수정.
- **수정 파일**: `tools/scripts/scan_kt_frequencies.py`
  - `-E` 옵션을 기본 제거하고 `--threequarter-fs` 플래그로 선택 제어하도록 변경.
  - 기본 구동 모드: `threequarter_fs = 0`, `sample_rate = 30720000`, `ofdm_symbol_size = 1024`, `ant_rx = 1, ant_tx = 1`.
- **실증 검증 (성공)**:
  - KT 중심주파수 3547.500 MHz 대상 실시간 구동 검증 완료 (`logs/kt_scan_20261106_141026/`).
  - `ofdm_symbol_size 1024`, `sample_rate 30.72 MSps` 정상 적용 및 GSCN 7881, SSB offset 272, PCI 718 동기 성공.
- **위키 반영**: [wiki/entities/usrp-b210.md](file:///home/i2coinslab/workspace/oai5g/wiki/entities/usrp-b210.md)에 FFT 1024 vs FFT 768 모드 정리 업데이트.

---

## [2026-11-06] test | KT Band n78 20개 후보 주파수 실시간 OTA 전수 스위프 및 동기화 성공
- **목적**: KT 5G n78 대역(3.50~3.60 GHz) 20개 후보 주파수 전수 스위프를 통해 최적 중심주파수 및 기지국 파라미터 탐색.
- **실행 명령**: `python3 tools/scripts/scan_kt_frequencies.py --start-freq 3502500000 --end-freq 3597500000 -n 20 -d 8.0 -g 64.0`
- **측정 결과 (성공)**:
  - 20개 후보 중 **후보 10번 (3547.500 MHz)**에서 유일하게 완전 동기화(Initial Sync Successful) 달성.
  - 최적 중심 주파수: `3,547.500 MHz` (`3,547,500,000 Hz`)
  - 검출 GSCN: `7881` (SSB 주파수: 3,550.080 MHz)
  - SSB Subcarrier Offset: `272`
  - 물리 셀 ID (PCI): `325` ($N_{ID}^{(2)}=1, N_{ID}^{(1)}=108$)
  - PSS 상관 피크: 63 dB (잡음 53 dB 대비 +10 dB 마진)
  - 반송파 주파수 오프셋 (CFO): -3,143 Hz
  - 수신 RSRP: 16 dB/RE
  - 단말 상태: `[UE0] In synch, rx_offset 151394 samples`, `Initial sync successful, PCI: 325`
- **지식 축적**:
  - `wiki/raw/raw_kt_5g_sync_findings.md` 원천 보고서 생성.
  - `wiki/entities/kt-commercial-cell.md` 엔티티 생성.
  - `wiki/synthesis/korean-telco-3sa-n78-comparison.md` 국내 통신 3사(SKT, KT, LGU+) 상용망 동기화 종합 비교표 작성.

---

## [2026-11-06] test | LGU+ 3450.72 MHz (GSCN 7812) 실시간 OTA 자동 스캔 검증 성공
- **목적**: 기검증된 LGU+ 상용 신호를 대상으로 신규 개발한 자동 스위퍼 태스크(`scan_kt_frequencies.py`) 검증.
- **실행 명령**: `python3 tools/scripts/scan_kt_frequencies.py --custom-freqs 3450000000 -g 64 -d 15`
- **검증 결과 (성공)**:
  - 검출 GSCN: `7812` (SSB 중심 주파수: 3,450.72 MHz)
  - SSB Subcarrier Offset: `210`
  - 물리 셀 ID (PCI): `960`
  - PBCH 복호화: 성공 (SSB index 0)
  - PSS 상관 피크: 68 dB (평균 53 dB)
  - 잔류 주파수 오프셋 (CFO): -3,170 Hz
  - 동기 완료 상태: `SYNC_LOCKED` (`[UE0] In synch`, `Initial sync successful`) 확정.
- **아티팩트**: `logs/kt_scan_20261106_134059/` (원시 로그 및 JSON, Markdown 리포트)

---

## [2026-11-06] task | KT 5G NR Band n78 20개 후보 주파수 스위프 및 자동 동기화 태스크 생성
- **배경**: SKT(3.6552 GHz) 및 LGU+(3.4500 GHz) 검증에 이어 KT n78(3.50~3.60 GHz) 대역의 기지국 동기 신호 탐색을 자동화.
- **수행 내용**:
  - `tools/scripts/scan_kt_frequencies.py` 및 `scan_kt_frequencies.sh` 생성.
  - KT 100 MHz 대역을 5 MHz 간격 20개 후보 주파수(3502.5 ~ 3597.5 MHz)로 분할.
  - 각 주파수별 `nr-uesoftmodem` 순차 구동, 실시간 PHY 로그 정규표현식 파싱(GSCN, SSB Offset, PSS 피크, PCI, PBCH 디코딩, CFO).
  - 동기화 완료 중심주파수 식별 및 리포트/JSON 자동 생성 파이프라인 구축.
  - 위키 엔티티 문서 [wiki/entities/kt-commercial-cell-sweep.md](file:///home/i2coinslab/workspace/oai5g/wiki/entities/kt-commercial-cell-sweep.md) 작성 및 색인 반영.
- **원천 파일**: `wiki/raw/raw_oai_dl_sync_findings.md`
- **소화 결과물**:
  - **Source Digest**: `wiki/sources/src-oai-dl-sync-findings.md` 생성.
  - **Concepts**:
    - `wiki/concepts/lmmse-pbch-channel-estimation.md`: Wiener-Hopf 방정식, $60\times 240$ / $12\times 48$ 가중치 테이블, Q15 SIMD 가속, SNR 1.5~2.0 dB 이득 정리.
    - `wiki/concepts/nr-ue-dl-sync-pipeline.md`: GSCN $\rightarrow$ PSS $\rightarrow$ FFO $\rightarrow$ SSS $\rightarrow$ PBCH $\rightarrow$ MIB $\rightarrow$ SIB1 $\rightarrow$ RACH 10단계 파이프라인 및 진단 태그 정리.
  - **Entities**:
    - `wiki/entities/usrp-b210.md`: USB 3.0 버스 제약에 따른 3/4 서브샘플링(23.04 Msps) 필수성, TCXO 주파수 오프셋(-3.8 kHz) 정리.
    - `wiki/entities/sk-telecom-commercial-cell.md`: 3.6552 GHz (GSCN 7952, PCI 508) 실측 데이터 및 `cellBarred` 거동 정리.
    - `wiki/entities/lguplus-commercial-cell.md`: 3.4500 GHz (GSCN 7812, PCI 960) 실측 데이터, Msg1 PRACH 송신 및 Msg2 RAR LDPC 실패 원인 분석 정리.
  - **Synthesis**:
    - `wiki/synthesis/pbch-channel-estimation-comparison.md`: 3GPP EPA 모델 기반 FIR vs LMMSE BLER 정량 비교 (-12 dB: 62% $\rightarrow$ 1.4%).
- **색인 갱신**: `wiki/index.md`에 신규 7개 문서 카탈로그 등록 완료.
