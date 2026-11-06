# LLM Wiki Schema & Operational Guidelines

본 문서는 `llm-wiki.md`의 설계 원칙에 따라 구축된 **LLM Wiki 지식 베이스의 스키마 및 유지보수 규칙**입니다.
인공지능 에이전트(LLM)는 위키의 모든 페이지를 작성·갱신·상호 연결하며, 사용자는 원천 자료(Raw Sources)를 제공하고 질의 및 탐색을 주도합니다.

---

## 1. 3계층 아키텍처 (Three Layers)

```
oai5g/
├── wiki/
│   ├── SCHEMA.md          # [규약] 위키 구조, 메타데이터 규격, 에이전트 운영 프로토콜
│   ├── index.md           # [색인] 전 페이지 카탈로그 및 주제별 분류 허브
│   ├── log.md             # [기록] 날짜별 작업 내역(Ingest/Query/Lint) Append-Only 로그
│   │
│   ├── raw/               # [원천 계층] 불변(Immutable) 원천 데이터/문서 보관소
│   ├── sources/           # [위키 계층] 원천 자료별 구조화 요약 및 추출 지식
│   ├── concepts/          # [위키 계층] 이론, 알고리즘, 파이프라인, 표준 규격 페이지
│   ├── entities/          # [위키 계층] 구체적 장비, 통신사, 모듈, 코드 파일 페이지
│   └── synthesis/         # [위키 계층] 비교 분석, 벤치마크 결과, 종합 인사이트
```

1. **원천 계층 (`wiki/raw/`)**: 사용자가 수집한 연구 노트, 실험 로그, 논문, 아티팩트. LLM은 이 파일을 읽기만 하며 직접 수정하지 않습니다.
2. **위키 계층 (`wiki/sources/`, `wiki/concepts/`, `wiki/entities/`, `wiki/synthesis/`)**: LLM이 생성하고 유지보수하는 마크다운 지식 베이스. 지속적으로 상호 참조(Cross-reference)되고 갱신됩니다.
3. **스키마 및 색인 (`SCHEMA.md`, `index.md`, `log.md`)**: 위키의 구조를 통제하고 탐색 속도와 일관성을 보장합니다.

---

## 2. 문서 템플릿 및 Frontmatter 규격

Obsidian 및 Dataview와의 호환성을 위해 모든 위키 문서는 파일 최상단에 YAML Frontmatter를 포함합니다.

```yaml
---
title: "문서 제목"
type: concept | entity | source | synthesis
tags:
  - 5g-nr
  - phy
  - dl-sync
created: 2026-11-06
updated: 2026-11-06
sources:
  - "[[wiki/raw/sample.md]]"
aliases:
  - "별칭1"
  - "별칭2"
---
```

### 링크 규칙
- 내부 문서 연결 시 Obsidian 호환 위키링크(`[[concepts/lmmse-pbch-channel-estimation|LMMSE 채널 추정]]`) 또는 상대 마크다운 링크를 사용합니다.
- 실제 소스 코드나 외부 파일 참조 시 GitHub/파일 URL 형태(`[파일명](file:///절대경로#행번호)`)를 병기합니다.

---

## 3. 핵심 운영 프로토콜 (Operations)

### 3.1 수집 및 소화 (Ingest)
원천 자료(`wiki/raw/`)가 추가되었을 때 수행하는 절차:
1. **원천 자료 정밀 독해**: 불변 원천 파일을 읽고 사실(Facts), 수치 데이터, 실험 결과, 인과 관계 추출.
2. **소스 요약 페이지 작성**: `wiki/sources/src-<name>.md` 생성.
   - 핵심 요약 (TL;DR)
   - 주요 발견점 및 측정 데이터 표
   - 연관 개념 및 엔티티 링크
3. **지식망 확장 (Concept / Entity / Synthesis 업데이트)**:
   - 새로운 개념/알고리즘 $\rightarrow$ `wiki/concepts/`에 신규 생성 또는 기존 문서에 내용 통합.
   - 새로운 하드웨어/실험 대상 $\rightarrow$ `wiki/entities/`에 속성 및 관측값 업데이트.
   - 새로운 비교/결론 $\rightarrow$ `wiki/synthesis/`에 벤치마크 분석 추가.
4. **색인 갱신 (`wiki/index.md`)**: 새로 생성된 페이지들을 카테고리별로 등록하고 한 줄 설명 추가.
5. **작업 로그 기록 (`wiki/log.md`)**:
   - 형식: `## [YYYY-MM-DD] ingest | <작업 대상 문서 제목>`
   - 작업 내용, 생성/수정된 파일 목록 요약 기록.

### 3.2 질의 및 축적 (Query & Compound)
위키를 대상으로 질문을 받고 답변할 때 수행하는 절차:
1. `wiki/index.md`를 먼저 스캔하여 관련 있는 문서 경로를 특정.
2. 특정된 개념/엔티티/소스 페이지들을 정독하여 답변 합성.
3. **질의 결과의 환류(Compound)**: 만약 사용자의 질의와 그 답변이 새로운 통찰, 종합 비교, 또는 미래 가치가 높은 지식이라면 일회성 대화로 끝내지 않고 `wiki/synthesis/`에 새 문서로 저장한 후 색인/로그에 반영.

### 3.3 정밀 검증 (Lint)
위키의 무결성을 점검하는 정기 유지보수 절차:
1. **깨진 링크 검사**: `[[...]]` 링크가 가리키는 대상 파일이 존재하는지 검증.
2. **고립 문서(Orphan Page) 식별**: `index.md`나 다른 문서로부터 단 한 번도 링크되지 않은 문서 확인 및 연결.
3. **내용 모순(Contradiction) 확인**: 이전 소스와 최신 소스 간 데이터/주장의 불일치 여부 확인 후 업데이트.
4. **결손 개념 발굴**: 여러 문서에서 빈번히 언급되나 독립 페이지가 없는 주요 키워드 발굴 및 생성 제안.
5. `wiki/log.md`에 `## [YYYY-MM-DD] lint | 정기 무결성 검증 결과` 기록.
