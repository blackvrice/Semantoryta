#pragma once
// SandboxScript 바이트코드 (.sbc). ADR-0058, docs/19-SANDBOXSCRIPT.md 12장.
//
// 레지스터 기계: 함수마다 레지스터 표 (레지스터마다 타입) 와 8 바이트 고정 명령열. 값은 8 바이트 칸 하나 — 타입 해석은
// 검증기 (Verifier) 가 레지스터 타입으로 보장한다. 모든 레지스터는 프레임 시작에 0 (null · false · 0).
// 매개변수는 레지스터 0 … n-1, 호출 인자는 연속 레지스터 c … c+n-1. 점프 대상 · 32 비트 즉시값은 b | c << 16.
// 파일 (serialize) 은 리틀 엔디안, 머리 "SBXC" · 형식 · Host 표 버전 · 지문 + 표들. 체크섬 없음 (안전은 검증기 —
// ADR-0058 8).

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "semantoryta/sbs/foundation/types/Error.hpp"
#include "semantoryta/sbs/api/HostApi.hpp"
#include "semantoryta/sbs/api/SystemEvents.hpp"

namespace semantoryta::sbs::bc {

// 2 = 컴포넌트 표 · LOADK (v0.3 M3-T3), 3 = 시스템 표 (M4-T1), 4 = 콜백 · 구독 (M4-T2), 5 = 도메인 · onUpdate (M5-T3),
// 6 = INTR (v0.5 M8-T2 — ADR-0085), 7 = 함수 참조 Func · LOADFN (M8-T3), 8 = Map · Set (M8-T4), 9 = 컬렉션 Coll
// (M8-T5), 10 = onMigrate (v0.6 NG-04), 11 = 함수마다 줄 표 (v0.9 M6-T4 — ADR-0124), 12 = 지역 이름 표 (v0.9 ST-06-7)
// 13 = client onLateUpdate (v0.10 RT-06-7 — ADR-0140), 14 = client onAction (v0.10 RT-06-8 — ADR-0142), 15 = server
// onPrePhysics (v0.11 RT-06-2 — ADR-0148)
inline constexpr u32 kFormatVersion = 16; // 16 = client onRender (v0.11 RT-06-9 — ADR-0152)
inline constexpr u16 kNoReg = 0xFFFF;

// 상한 (믿지 않는 파일 — 읽기와 검증이 둘 다 본다)
inline constexpr u32 kMaxRegisters = 4096;
inline constexpr u32 kMaxParams = 64;
inline constexpr u32 kMaxInstructions = 1u << 20;
inline constexpr u32 kMaxPoolEntries = 0xFFFF; // u16 번호
inline constexpr u32 kMaxFunctions = 0xFFFF;
inline constexpr u32 kMaxTypes = 0xFFFF;
inline constexpr u32 kMaxFields = 256;
inline constexpr u32 kMaxImports = 1024;
inline constexpr u32 kMaxComponents = 1024;
inline constexpr u32 kMaxSystems = 1024;
inline constexpr u32 kMaxIntervalTicks = 65535;
inline constexpr u32 kMaxStringBytes = 1u << 20;

// Func (v0.5 M8-T3) = 함수 참조 — fieldTypes = 매개변수, elem = 결과. 레지스터에만 둔다 (원소 · 필드 · 상자 ·
// 매개변수 · 결과는 검증기가 거절). 값 = 함수 번호 + 1 (0 = 없음), LOADFN 만 만든다.
// Map · Set (v0.5 M8-T4) = 넣은 차례의 해시 컬렉션 (참조) — elem = 키 (i32 · f64 · bool · string),
// Map 의 값 = fieldTypes[0]. Coll (v0.5 M8-T5) = "sandbox" 컬렉션 — sub = CollKind (script/vm/Intrinsics), elem = 원소
enum class TypeKind : u8 { Void, I32, F64, Bool, String, Opaque, Array, Box, Struct, Func, Map, Set, Coll };

struct TypeDesc {
    TypeKind kind = TypeKind::Void;
    u32 elem = 0;                          // Array 원소 · Box 안쪽 · Func 결과
    api::AbiType abi = api::AbiType::Void; // Opaque
    std::vector<std::string> fieldNames;   // Struct — 이름 (바이트) 순으로 오름차순 (배치 — ADR-0058 4)
    std::vector<u32> fieldTypes;           // Struct 필드 · Func 매개변수
    u8 sub = 0;                            // Coll 의 종류 (CollKind)
};

// 레지스터 칸의 해석
enum class RegClass : u8 { Void, I32, F64, Bool, Ref, Opaque };

enum class Op : u8 {
    NOP,
    MOV,      // a ← b (같은 타입)
    LOADI,    // a(i32) ← 즉시값 b|c<<16
    LOADB,    // a(bool) ← b (0 · 1)
    LOADF,    // a(f64) ← numbers[b]
    LOADS,    // a(string) ← strings[b]
    LOADNULL, // a(참조) ← null
    // i32 (감싼다). REMI 는 0 이면 트랩, IDIV 는 0 이면 트랩 · 0 쪽으로 자름 · -2^31 / -1 = -2^31
    ADDI,
    SUBI,
    MULI,
    REMI,
    IDIV,
    ANDI,
    ORI,
    XORI,
    SHLI,
    SHRI,
    MINI,
    MAXI,
    NEGI,
    NOTI, // a ← -b · ~b
    // f64 (JS 와 같다 — REMF = fmod, POWF = pow)
    ADDF,
    SUBF,
    MULF,
    DIVF,
    REMF,
    POWF,
    NEGF,  // a ← -b
    MATHF, // a ← Math.f(b) 또는 Math.f(b, b+1) — c = kMathFunctions 의 자리 (arity 0 · 2 = 둘)
    // 변환
    I2F,   // a(f64) ← b(i32)
    F2I,   // a(i32) ← ToInt32(b) (JS — NaN · ±Inf → 0, 2^32 로 감싸기)
    F2IDX, // a(i32) ← b(f64) 가 정수 · i32 범위면 그대로, 아니면 트랩 (배열 첨자)
    // 비교 → bool (JS 의 NaN 규칙. > · >= 는 피연산자를 바꿔 LT · LE)
    EQI,
    LTI,
    LEI,
    EQF,
    LTF,
    LEF,
    EQB,
    EQS,
    LTS,
    LES,
    EQR,  // 참조가 같다 (null 끼리도 같다)
    EQO,  // 불투명 핸들이 같다
    NOTB, // a ← !b
    // 문자열 (불변 UTF-8)
    CONCAT, // a ← b + c
    TOSTRI, // a ← String(i32) (JS Number#toString)
    TOSTRF, // a ← String(f64) (JS Number#toString — 가장 짧은 왕복 표기)
    TOSTRB, // a ← "true" · "false"
    STRLEN, // a(i32) ← b.length — JS 와 같은 UTF-16 단위 수 (U+10000 이상은 2)
    // 배열
    NEWARR,  // a ← [] (a 의 타입)
    ARRLEN,  // a(i32) ← b.length
    ARRGET,  // a ← b[c] (범위 밖 · null 이면 트랩)
    ARRSET,  // a[b] ← c (범위 밖이면 트랩 — 늘리기는 ARRPUSH 만)
    ARRPUSH, // a(i32 새 길이 · kNoReg) ← b.push(c)
    // 구조체 · 상자
    NEWOBJ, // a ← { 0 … } (a 의 타입)
    GETF,   // a ← b.필드[c] (null 이면 트랩)
    SETF,   // a.필드[b] ← c
    BOX,    // a(Box X) ← b(X)
    UNBOX,  // a(X) ← b(Box X) (null 이면 트랩)
    // 흐름
    JMP,    // → b|c<<16
    JMPT,   // a 가 참이면 → b|c<<16
    JMPF,   // a 가 거짓이면 → b|c<<16
    CALL,   // a(결과 · kNoReg) ← functions[b](c …)
    CALLH,  // a(결과 · kNoReg) ← imports[b](c …) — Host 함수, 주인 (ctx) 이 첫 인자
    RET,    // void 함수
    RETV,   // return a
    TRAP,   // 트랩 (a = TrapCode)
    LOADK,  // a(ComponentRef) ← components[b] (v0.3 M3-T3 — 값은 fnv1a64(id) = stableId)
    INTR,   // a(결과 · kNoReg) ← kIntrinsics[c](b …) — VM 내장 (v0.5 M8-T2, script/vm/Intrinsics)
    LOADFN, // a(Func) ← functions[b] 의 참조 (v0.5 M8-T3 — 서명 = a 의 타입)
    BRK, // 디버그 중단점 (v0.9 ST-06-7) — 디버그 세션의 모듈 사본에만 놓인다 (원래 명령은 vm::CodePatches). 검증 거절
    Count,
};

enum class TrapCode : u16 {
    Unreachable = 1, // 함수 끝에 닿았다 (검사기가 막으므로 생기면 컴파일러 버그)
};

struct Insn {
    Op op = Op::NOP;
    u8 pad = 0; // 0 이어야 한다
    u16 a = 0;
    u16 b = 0;
    u16 c = 0;

    [[nodiscard]] u32 wide() const noexcept { return static_cast<u32>(b) | (static_cast<u32>(c) << 16); }
};
static_assert(sizeof(Insn) == 8);

// Host 함수 import — 이름으로 부른다 (ADR-0057 2). params 의 첫째는 주인 타입 (ctx)
struct HostImport {
    std::string id;
    std::vector<api::AbiType> params;
    api::AbiType result = api::AbiType::Void;
};

// 줄 표 한 칸 (형식 11 — v0.9 M6-T4): pc 부터 다음 칸 앞까지의 명령이 소스의 (줄, 열) 에서 왔다. 줄 · 열은 1 부터,
// 열 = 코드 포인트 (script/lang/Diagnostic 의 SourcePos 와 같은 단위 — 27 5장). 파일은 함수 이름의 앞 ("scripts/a.ts")
struct LineEntry {
    u32 pc = 0;
    u32 line = 1;
    u32 column = 1;

    friend bool operator==(const LineEntry&, const LineEntry&) = default;
};

// 지역 이름 한 칸 (형식 12 — v0.9 ST-06-7 디버거): 레지스터 reg 가 pc [begin, end) 에서 소스 이름 name 의 값이다
// (매개변수 · const · let · for-of 변수 — 임시 레지스터는 없다). 지역은 레지스터를 다시 쓰지 않는다 (코드 생성)
struct LocalName {
    u16 reg = 0;
    std::string name;
    u32 begin = 0;
    u32 end = 0;

    friend bool operator==(const LocalName&, const LocalName&) = default;
};
inline constexpr u32 kMaxLocalNameBytes = 256;

struct Function {
    std::string name;        // "scripts/a.ts:clamp" (진단 · 역어셈블)
    std::vector<u32> params; // 타입 번호
    u32 result = 0;          // 타입 번호 (Void 됨)
    std::vector<u32> regs;   // 레지스터마다 타입 — 앞 params.size() 개는 매개변수와 같다
    std::vector<Insn> code;
    std::vector<LineEntry> lines; // pc 오름차순 (같은 pc 없음 · pc < code 길이) — 비어도 된다 (손으로 만든 모듈)
    u32 line = 0;                 // 선언 자리 (함수 · 메서드 · 화살표 이름) — 0 = 모름 (형식 11)
    u32 column = 0;
    std::vector<LocalName> locals{}; // 형식 12 — 디버거가 레지스터를 이름으로 (비어도 된다). 실행 · 검증은 보지 않는다
};

// pc 의 소스 자리 — 줄 표에서 pc 이하의 마지막 칸 (없으면 nullptr)
[[nodiscard]] const LineEntry* findLine(const Function& f, u32 pc) noexcept;
// 함수 이름의 파일 부분 ("scripts/a.ts:clamp" → "scripts/a.ts") · 이름 부분 ("clamp"). ':' 가 없으면 파일 = "" · 이름 =
// 전체
[[nodiscard]] std::string_view functionFile(std::string_view name) noexcept;
[[nodiscard]] std::string_view functionShortName(std::string_view name) noexcept;

struct Export {
    std::string module; // "scripts/a.ts"
    std::string name;
    u32 function = 0;
};

// 이벤트 구독 하나 (ADR-0063) — 시스템마다 종류 차례 (api::kGameEventKinds), 종류마다 하나
struct EventSubscription {
    u8 kind = 0;                                // api::GameEventKind
    f64 minX = 0, minY = 0, maxX = 0, maxY = 0; // AreaEnter 만 (f32 로 반올림한 값)
    std::vector<std::string> all, any, none;    // 태그 이름 (콘텐츠 로드가 푼다) — Score 는 비어 있다
};

// 스크립트 시스템 하나 (export default defineSystem — ADR-0062 · 0063 · 0067). 콜백 = 함수 번호 (없으면
// api::kNoCallback): onTick · onStart · onStop = (ServerContext?) → void, onEvent = (ServerContext?, GameEvent?) → void
// — server 시스템, onUpdate = (ClientContext?) → void — client 시스템 (그 밖의 콜백 · 구독이 없다)
struct SystemDesc {
    std::string id;     // "rpg.mana.regen" — 표는 id 오름차순 (도메인과 무관하게 하나)
    std::string module; // 정의한 파일 "scripts/regen.ts"
    api::HostDomain domain = api::HostDomain::Server;
    u32 onUpdate = api::kNoCallback;
    u32 onTick = api::kNoCallback;
    u32 onStart = api::kNoCallback;
    u32 onStop = api::kNoCallback;
    u32 onMigrate = api::kNoCallback; // 형식 10 (v0.6 NG-04) — 세이브 마이그레이션 (단계 밖, (ServerContext?) → void)
    u32 onEvent = api::kNoCallback;
    u32 onLateUpdate = api::kNoCallback; // 형식 13 (v0.10 RT-06-7) — client, 모든 시스템의 onUpdate 뒤
    u32 onAction = api::kNoCallback;     // 형식 14 (v0.10 RT-06-8) — client, (ClientContext, ActionEvent) → void
    // 형식 15 (v0.11 RT-06-2) — server, 단계 8b (Movement 앞), (ServerContext?) → void
    u32 onPrePhysics = api::kNoCallback;
    // 형식 16 (v0.11 RT-06-9) — client, 모든 onLateUpdate 뒤 (그리기 명령만)
    u32 onRender = api::kNoCallback;
    u32 intervalTicks = 1; // onTick 이 없으면 1
    u32 eventsPerTick = 0; // onEvent 가 있으면 1 ~ api::kMaxEventsPerTick, 없으면 0
    std::vector<EventSubscription> events;
};

struct Module {
    u32 format = kFormatVersion;
    u32 hostApiVersion = api::kHostApiVersion;
    u64 hostApiFingerprint = 0;
    std::vector<TypeDesc> types;
    std::vector<std::string> strings;
    std::vector<f64> numbers;
    std::vector<HostImport> imports;
    std::vector<std::string> components; // 스크립트가 쓰는 컴포넌트 id ("rpg.mana") — LOADK 가 가리킨다
    std::vector<Function> functions;
    std::vector<Export> exports;
    std::vector<SystemDesc> systems; // id 오름차순 (v0.3 M4-T1)

    [[nodiscard]] const Export* findExport(std::string_view module, std::string_view name) const noexcept;
};

// 트랩 · 프로파일의 자리: 줄이 있으면 "scripts/a.ts:12:5 (clamp)", 없으면 "scripts/a.ts:clamp pc 3"
// (함수 번호가 틀리면 "함수 #n pc p")
[[nodiscard]] std::string describeSite(const Module& m, u32 function, u32 pc);
// 호출 경로 (트랩 — v0.9 M6-T4 조각 3): 안쪽부터 describeSite 를 " ← " 로 잇는다. 같은 파일이면 바깥 칸은 파일을 줄인다
// ("scripts/a.ts:10:20 (helper) ← :22:5 (onTick)"). sites = (함수, pc) 쌍
[[nodiscard]] std::string describePath(const Module& m, std::span<const std::pair<u32, u32>> sites);
// 함수 자리 (프로파일): 선언 자리가 있으면 "scripts/a.ts:8:3 (onTick)", 없으면 describeSite(m, function, 0)
[[nodiscard]] std::string describeFunction(const Module& m, u32 function);
[[nodiscard]] std::string_view opName(Op op) noexcept;
[[nodiscard]] RegClass regClass(const Module& m, u32 type) noexcept;
[[nodiscard]] std::string typeName(const Module& m, u32 type);

[[nodiscard]] std::vector<u8> serialize(const Module& m);
// 바이트열 → 모듈 (모양 · 상한만 본다 — 뜻은 verify). 남는 바이트 · 잘림 · 상한 넘음은 ParseError
[[nodiscard]] Expected<Module> deserialize(std::span<const u8> bytes);
// 사람이 읽는 목록 (시험의 기준)
[[nodiscard]] std::string disassemble(const Module& m);

} // namespace semantoryta::sbs::bc
