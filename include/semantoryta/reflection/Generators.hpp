#pragma once
// 네이티브 API 메타데이터 · 선언 파일 생성 (Reflection 모듈). docs/API.md "Reflection".
//
// 입력은 BindingRegistry (실제로 등록된 API) 하나 — 선언 파일은 늘 등록된 것에서 만들어지므로 손으로 쓴 선언이 API 와
// 어긋나지 않는다. checkGenerated 로 저장소에 커밋된 생성 파일이 지금 API 와 같은지 검사한다 (CI · 테스트).
//
//   TypeScript  .d.ts                 — Sandbox Studio · IDE 자동완성 · 타입 검사
//   Lua         LuaLS 주석 (---@meta)   — lua-language-server 자동완성
//   Luau        .d.luau (declare)      — Luau 타입 검사기 [계획: Luau 백엔드 없음 — 선언만]
//   Nova        foreign c 블록          — Semantoryta C ABI 를 Nova 에서 부르는 선언 (nova check 로 검증)
//   C           헤더                   — 등록된 API 의 정규 이름 · 상수 (semantoryta_function_invoke 로 부른다)
//   JSON        API 메타데이터 · IDE 자동완성 메타데이터
//   Markdown    API 문서

#include <string>
#include <string_view>
#include <vector>

#include <semantoryta/binding/Binding.hpp>

namespace semantoryta::reflection {

struct GeneratorOptions {
    std::string title = "Semantoryta API";
    std::string apiVersion = "0.1";
    bool includeDeprecated = true;
};

[[nodiscard]] std::string generateTypeScript(const BindingRegistry& reg, const GeneratorOptions& o = {});
[[nodiscard]] std::string generateLuaAnnotations(const BindingRegistry& reg, const GeneratorOptions& o = {});
[[nodiscard]] std::string generateLuau(const BindingRegistry& reg, const GeneratorOptions& o = {});
[[nodiscard]] std::string generateNova(const BindingRegistry& reg, const GeneratorOptions& o = {});
[[nodiscard]] std::string generateCHeader(const BindingRegistry& reg, const GeneratorOptions& o = {});
[[nodiscard]] std::string generateJson(const BindingRegistry& reg, const GeneratorOptions& o = {});
[[nodiscard]] std::string generateCompletions(const BindingRegistry& reg, const GeneratorOptions& o = {});
[[nodiscard]] std::string generateMarkdown(const BindingRegistry& reg, const GeneratorOptions& o = {});

// Semantoryta C ABI 의 Nova foreign 선언 (등록된 API 와 상관없이 고정) — bindings/nova/semantoryta.nova 와 같다
[[nodiscard]] std::string novaCAbiDeclarations();

// "ts" · "lua" · "luau" · "nova" · "c" · "json" · "completions" · "md"
[[nodiscard]] Result<std::string> generate(std::string_view format, const BindingRegistry& reg,
                                           const GeneratorOptions& o = {});
[[nodiscard]] std::vector<std::string_view> generatorFormats();

struct GeneratedMismatch {
    u32 line = 0; // 처음 다른 줄 (1부터)
    std::string expected;
    std::string actual;
};
// 커밋된 파일 (actual) 이 지금 API 로 만든 것 (expected) 과 같은가 (줄 끝 \r\n · \n 차이는 무시)
[[nodiscard]] std::optional<GeneratedMismatch> checkGenerated(std::string_view expected, std::string_view actual);

// 스크립트 쪽 타입 이름 → 언어별 타입 (TypeScript · Lua · Luau)
[[nodiscard]] std::string tsType(std::string_view canonical);
[[nodiscard]] std::string luaType(std::string_view canonical);

} // namespace semantoryta::reflection
