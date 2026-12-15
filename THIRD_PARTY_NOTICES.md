# Third-party notices

| 구성 요소 | 버전 | 라이선스 | 들어가는 곳 |
|---|---|---|---|
| Lua | 5.4.7 (빌드 때 lua.org 에서 받아 SHA-256 확인) | MIT (Copyright © 1994–2024 Lua.org, PUC-Rio) | `SemantorytaBackendLua`, `semantoryta_lua54` — 설치 시 `share/semantoryta/licenses/Lua-LICENSE.txt` |
| Sandbox script (lang · vm · api · sdk) | 커밋 a7f99b9be4ab5816587d49e983256f91af732fc5 | **정해지지 않음** — Sandbox 저장소에 LICENSE 파일이 없다 | `Semantoryta::SandboxScriptLanguage` · `SandboxScriptProfile` (`backends/sandbox_ts`, 바꾼 점은 `PROVENANCE.md`) |
| doctest | 2.5.0 | MIT | 시험에만 (배포물에 없음) |
| Axiontela | 0.1.0 | Axiontela 저장소의 LICENSE | 링크 의존성 |

SandboxScript 백엔드를 포함한 바이너리를 외부에 재배포하기 전에 Sandbox 저작자가 라이선스를 정해야 한다
(같은 저작자의 저장소이지만 명시가 없다). 그때까지 `-DSEMANTORYTA_BACKEND_SANDBOXSCRIPT=OFF` 로 뺄 수 있다.
