# semantoryta 명령줄

```
semantoryta <명령> [옵션]
```

| 명령 | 하는 일 |
|---|---|
| `run <file>` | 확장자로 백엔드를 고르고 (`--backend` 로 바꿈) 실행. 결과 값을 출력. 기본은 Restricted 컨텍스트 |
| `profile <file>` | `run` + 프로파일러 보고서 (`--trace out.json` = Chrome trace) |
| `compile <file>` | 컴파일만 (`ok: …` 또는 진단) |
| `validate <file>` | 컴파일 진단을 JSON 으로 (IDE 용) — 오류면 종료 코드 1 |
| `inspect <file>` | 크기 · SHA-256 · 백엔드 · 컴파일 결과 |
| `backends` | 등록된 백엔드 (이름 · 버전 · 확장자 · 라이선스) |
| `capabilities <backend>` | 능력표 |
| `generate-bindings [--format f] [--out p]` | 등록된 API 의 선언 (typescript, lua, luau, nova, c, json, markdown, ide) |
| `generate-docs [--out p]` | Markdown API 문서 |
| `isolation` | 이 플랫폼의 프로세스 격리 능력 |
| `version` | SDK · C ABI · 플러그인 ABI 버전 |

옵션: `--trusted` (신뢰된 컨텍스트), `--allow <perm>` (권한 추가, 여러 번), `--isolated` (Worker 프로세스에서),
`--call <fn>` · `--arg <json>` (실행 뒤 함수 호출), `--deterministic` · `--seed <n>`, `--backend <name>`.

Nova 파일: `validate main.nova` 는 `nova check` 진단을, `run main.nova --trusted` 는 `nova run` 을 부른다 (Nova 컴파일러:
`SEMANTORYTA_NOVA` 또는 PATH). Nova 의 컴파일러 · CLI 기능을 다시 구현하지 않는다.

예:

```powershell
semantoryta run mod.lua --call add --arg 2 --arg 3
semantoryta run untrusted.lua --isolated
semantoryta validate scripts/main.ts
semantoryta generate-bindings --format typescript --out api.d.ts
```
