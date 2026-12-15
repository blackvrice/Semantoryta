#include "semantoryta/sbs/lang/Checker.hpp"
#include "semantoryta/sbs/api/Callbacks.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <optional>

#include "semantoryta/sbs/api/EngineComponents.hpp"
#include "semantoryta/sbs/lang/Parser.hpp"
#include "semantoryta/sbs/vm/Intrinsics.hpp"
#include "semantoryta/sbs/vm/Numbers.hpp"

namespace semantoryta::sbs {

namespace {

constexpr TypeId kNoExpect = 0xFFFF'FFFFu;
constexpr i32 kNoTarget = -1;     // import 대상 없음 (보고함)
constexpr i32 kSdkTarget = -2;    // "sandbox"
constexpr i32 kBrokenTarget = -3; // 파싱 오류 · 순환 — 이름은 Error 타입 (따로 보고하지 않는다)

struct ScopeEntry {
    std::string name;
    SymbolId sym = kNoSymbol;
};
struct Scope {
    std::vector<ScopeEntry> names;
    std::vector<std::string> pending; // 이 블록에서 아직 선언되지 않은 let · const (선언 전 사용 — S403)
};
struct ModuleScope {
    std::vector<ScopeEntry> values;
    std::vector<ScopeEntry> types;
};

// 문장의 흐름: exits = 다음 문장으로 떨어지지 않는다 (return · break · continue), returns = 모든 길이 return
struct Flow {
    bool exits = false;
    bool returns = false;
};
// 조건이 참 · 거짓일 때 null 이 아닌 것으로 좁혀지는 이름
struct Facts {
    std::vector<SymbolId> whenTrue;
    std::vector<SymbolId> whenFalse;
};

struct FnCtx {
    u32 module = 0;
    i32 function = -1; // -1 = 최상위 (const 초기값 · enum 값)
    TypeId result = TypeTable::kVoid;
    bool inferring = false;
    std::vector<TypeId> returns;
    u32 loops = 0;
    u32 breakable = 0;
    std::vector<Scope> scopes;
    std::vector<SymbolId> narrowed;
    std::vector<std::string> assignedNames;
};

struct ForbiddenName {
    std::string_view name;
    std::string_view message;
};
constexpr ForbiddenName kForbiddenValues[] = {
    {"Date", "벽시계는 없다 (결정론 — 04) — ctx.tick 을 쓴다"},
    {"performance", "벽시계는 없다 (결정론 — 04) — ctx.tick 을 쓴다"},
    {"console", "console 은 없다 — ctx.log 를 쓴다"},
    {"eval", "eval 은 없다"},
    {"Function", "Function 은 없다"},
    {"globalThis", "전역 객체는 없다"},
    {"window", "전역 객체는 없다"},
    {"require", "require 는 없다 — import { … } from \"…\""},
    {"process", "process 는 없다"},
    {"arguments", "arguments 는 없다 — 매개변수를 적는다"},
    {"JSON", "JSON 은 없다 [v0.3 뒤 검토]"},
    {"Object", "Object 는 없다"},
    {"Array", "Array 값은 없다 — 배열 리터럴 [ … ] 을 쓴다"},
    {"Number", "Number 는 없다 — toI32 · Math 를 쓴다"},
    {"String", "String 은 없다 — 템플릿 문자열을 쓴다"},
    {"Boolean", "Boolean 은 없다"},
    {"Symbol", "Symbol 은 없다"},
    {"Map", "Map 은 값이 아니다 — new Map<K, V>() 로 만든다"},
    {"Set", "Set 은 값이 아니다 — new Set<T>() 로 만든다"},
    {"Promise", "Promise 는 없다 — 시뮬레이션은 기다리지 않는다"},
    {"setTimeout", "타이머는 없다 — intervalTicks · ctx.tick 을 쓴다"},
    {"setInterval", "타이머는 없다 — intervalTicks · ctx.tick 을 쓴다"},
    {"parseInt", "parseInt 는 없다"},
    {"parseFloat", "parseFloat 는 없다"},
    {"isNaN", "isNaN 은 없다 — x !== x 로 본다"},
    {"isFinite", "isFinite 는 없다"},
};
constexpr ForbiddenName kForbiddenTypes[] = {
    {"any", "any 는 없다 — 타입을 적는다"},
    {"unknown", "unknown 은 없다 — 타입을 적는다"},
    {"never", "never 는 없다"},
    {"object", "object 는 없다 — interface 를 쓴다"},
    {"Object", "Object 는 없다 — interface 를 쓴다"},
    {"bigint", "bigint 는 없다 — number · i32"},
    {"symbol", "symbol 은 없다"},
    {"Function", "함수 타입은 없다"},
    {"ReadonlyArray", "ReadonlyArray 는 없다 [v0.3 뒤 검토]"},
    {"Readonly", "Readonly 는 없다 — 필드에 readonly 를 적는다"},
    {"Record", "Record 는 없다 — interface 를 쓴다"},
    {"Promise", "Promise 는 없다"},
};

const ScopeEntry* findEntry(const std::vector<ScopeEntry>& v, std::string_view name) {
    for (const ScopeEntry& e : v) {
        if (e.name == name) {
            return &e;
        }
    }
    return nullptr;
}

// i32 로 정확한 정수인가
bool fitsI32(f64 v) {
    return std::isfinite(v) && v == std::trunc(v) && v >= -2147483648.0 && v <= 2147483647.0;
}

i32 wrapI32(i64 v) {
    return static_cast<i32>(static_cast<u32>(static_cast<u64>(v)));
}

class Checker {
public:
    Checker(Program& p, DiagnosticList& d, std::span<const PackImports> imports) : P(p), D(d), m_imports(imports) {}

    // "sandbox" 에서 가져올 수 있는 이름 (값 · 타입 — 겹치면 하나, 이름 순) — 언어 서비스의 import 완성 (v0.9 M6-T8)
    [[nodiscard]] std::vector<std::string> sdkNames() {
        setupSdk();
        std::vector<std::string> out;
        for (const ScopeEntry& e : m_sdkValues) {
            out.push_back(e.name);
        }
        for (const ScopeEntry& e : m_sdkTypes) {
            out.push_back(e.name);
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }

    void run(std::span<const SourceFile> files) {
        parseAll(files);
        setupSdk();
        resolveImports();
        topoOrder();
        markLinked();
        for (const u32 mi : P.order) {
            if (P.modules[mi].parsed && m_linked[mi]) {
                declareModule(mi);
            }
        }
        for (const u32 mi : P.order) {
            if (!P.modules[mi].parsed || !m_linked[mi]) {
                continue;
            }
            for (u32 fi = 0; fi < P.functions.size(); ++fi) {
                if (P.functions[fi].module == mi) {
                    ensureFunction(fi);
                }
            }
        }
    }

private:
    // ---- 공통 ----------------------------------------------------------------------------------------------------
    ModuleSema& mod() { return P.modules[m_ctx.module]; }
    Ast& ast() { return mod().ast; }
    const Node& node(NodeId n) { return ast().node(n); }
    NodeSema& sema(NodeId n) { return mod().nodes[n]; }
    ConstValue& cval(NodeId n) { return mod().consts[n]; }
    TypeTable& T() { return P.types; }
    TypeId set(NodeId n, TypeId t) {
        sema(n).type = t;
        return t;
    }

    void err(const char* code, NodeId at, std::string message) {
        if (m_declaringState) { // defineState 는 defineComponent 와 같은 규칙 — 진단의 이름만 바꾼다
            for (usize at2 = message.find("defineComponent"); at2 != std::string::npos;
                 at2 = message.find("defineComponent", at2)) {
                message.replace(at2, 15, "defineState");
            }
        }
        D.error(code, mod().path, ast().node(at).pos, std::move(message));
    }
    bool m_declaringState = false;

    SymbolId newSymbol(Symbol s) {
        P.symbols.push_back(std::move(s));
        m_ready.push_back(false);
        return static_cast<SymbolId>(P.symbols.size() - 1);
    }
    Symbol& sym(SymbolId s) { return P.symbols[s]; }

    // ---- 1 파싱 --------------------------------------------------------------------------------------------------
    void parseAll(std::span<const SourceFile> files) {
        std::vector<const SourceFile*> sorted;
        for (const SourceFile& f : files) {
            sorted.push_back(&f);
        }
        std::sort(sorted.begin(), sorted.end(),
                  [](const SourceFile* a, const SourceFile* b) { return a->path < b->path; });
        for (usize i = 0; i < sorted.size(); ++i) {
            if (i > 0 && sorted[i]->path == sorted[i - 1]->path) {
                D.error("S416", sorted[i]->path, {}, "같은 경로의 스크립트가 둘이다");
                continue;
            }
            ModuleSema m;
            m.path = sorted[i]->path;
            const usize before = D.errorCount();
            m.ast = parseModule(sorted[i]->text, m.path, D);
            m.parsed = D.errorCount() == before;
            m.nodes.resize(m.ast.size());
            m.consts.resize(m.ast.size());
            P.modules.push_back(std::move(m));
        }
        m_mscopes.resize(P.modules.size());
        m_importTargets.resize(P.modules.size());
    }

    // ---- SDK · 전역 ----------------------------------------------------------------------------------------------
    void setupSdk() {
        auto addType = [&](std::string name, TypeId t) {
            Symbol s;
            s.kind = SymbolKind::Type;
            s.name = name;
            s.type = t;
            const SymbolId id = newSymbol(std::move(s));
            m_ready[id] = true;
            m_sdkTypes.push_back({std::move(name), id});
        };
        auto addBuiltin = [&](std::vector<ScopeEntry>& into, std::string name, Builtin b, TypeId t) {
            Symbol s;
            s.kind = SymbolKind::Builtin;
            s.name = name;
            s.builtin = b;
            s.type = t;
            const SymbolId id = newSymbol(std::move(s));
            m_ready[id] = true;
            into.push_back({std::move(name), id});
            return id;
        };
        addType("i32", TypeTable::kI32);
        for (const api::OpaqueTypeInfo& o : api::kOpaqueTypes) {
            addType(std::string(o.name), T().opaque(o.abi));
        }
        addBuiltin(m_sdkValues, "toI32", Builtin::ToI32, TypeTable::kError);
        addBuiltin(m_sdkValues, "idiv", Builtin::Idiv, TypeTable::kError);
        addBuiltin(m_globals, "Math", Builtin::MathNamespace, TypeTable::kError);
        const SymbolId nan = addBuiltin(m_globals, "NaN", Builtin::NaN, TypeTable::kNumber);
        sym(nan).value = numberConst(std::numeric_limits<f64>::quiet_NaN());
        const SymbolId inf = addBuiltin(m_globals, "Infinity", Builtin::Infinity, TypeTable::kNumber);
        sym(inf).value = numberConst(std::numeric_limits<f64>::infinity());
        // 컴포넌트 정의 (ADR-0059) — Vec2 는 vec2 필드의 값 타입 (ABI Vec2 — ADR-0057 4)
        m_vec2 = T().newStruct("Vec2");
        T().structOf(m_vec2).fields = {StructField{"x", TypeTable::kNumber, false},
                                       StructField{"y", TypeTable::kNumber, false}};
        addType("Vec2", m_vec2);
        addBuiltin(m_sdkValues, "defineComponent", Builtin::DefineComponent, TypeTable::kError);
        addBuiltin(m_sdkValues, "defineState", Builtin::DefineState, TypeTable::kError);
        addBuiltin(m_sdkValues, "field", Builtin::FieldNamespace, TypeTable::kError);
        addBuiltin(m_sdkValues, "defineSystem", Builtin::DefineSystem, TypeTable::kError);
        addBuiltin(m_sdkValues, "setUnion", Builtin::SetUnion, TypeTable::kError);
        addBuiltin(m_sdkValues, "setIntersection", Builtin::SetIntersection, TypeTable::kError);
        addBuiltin(m_sdkValues, "setDifference", Builtin::SetDifference, TypeTable::kError);
        // "sandbox" 컬렉션 (v0.5 M8-T5) — 값 (new Queue<T>()) · 타입 (Queue<T>) 이 같은 이름
        static constexpr std::pair<std::string_view, Builtin> kColls[] = {
            {"Stack", Builtin::CollStack},     {"Queue", Builtin::CollQueue},
            {"Deque", Builtin::CollDeque},     {"PriorityQueue", Builtin::CollPriorityQueue},
            {"MinHeap", Builtin::CollMinHeap}, {"MaxHeap", Builtin::CollMaxHeap},
            {"BitSet", Builtin::CollBitSet},   {"Graph", Builtin::CollGraph},
        };
        for (const auto& [cname, b] : kColls) {
            addBuiltin(m_sdkValues, std::string(cname), b, TypeTable::kError);
            addBuiltin(m_sdkTypes, std::string(cname), b, TypeTable::kError);
        }
        // 알고리즘 · 수학 (v0.5 M8-T6 — 19 25.5): 이름 → 내장 (clamp 의 i32 판은 검사기가 고른다)
        static constexpr std::pair<std::string_view, IntrinsicId> kFns[] = {
            {"sortNumbers", IntrinsicId::AlgoSortNumbers},
            {"binarySearch", IntrinsicId::AlgoBinarySearch},
            {"lowerBound", IntrinsicId::AlgoLowerBound},
            {"upperBound", IntrinsicId::AlgoUpperBound},
            {"sum", IntrinsicId::AlgoSum},
            {"average", IntrinsicId::AlgoAverage},
            {"minOf", IntrinsicId::AlgoMinOf},
            {"maxOf", IntrinsicId::AlgoMaxOf},
            {"countIf", IntrinsicId::AlgoCountIf},
            {"prefixSum", IntrinsicId::AlgoPrefixSum},
            {"rotate", IntrinsicId::AlgoRotate},
            {"unique", IntrinsicId::AlgoUnique},
            {"partition", IntrinsicId::AlgoPartition},
            {"shuffle", IntrinsicId::AlgoShuffle},
            {"clamp", IntrinsicId::MathClamp},
            {"lerp", IntrinsicId::MathLerp},
            {"inverseLerp", IntrinsicId::MathInverseLerp},
            {"smoothstep", IntrinsicId::MathSmoothstep},
            {"smootherstep", IntrinsicId::MathSmootherstep},
            {"repeat", IntrinsicId::MathRepeat},
            {"pingPong", IntrinsicId::MathPingPong},
            {"approximately", IntrinsicId::MathApproximately},
            {"degToRad", IntrinsicId::MathDegToRad},
            {"radToDeg", IntrinsicId::MathRadToDeg},
        };
        for (const auto& [fname, id] : kFns) {
            const SymbolId s = addBuiltin(m_sdkValues, std::string(fname), Builtin::SdkFunction, TypeTable::kError);
            sym(s).function = static_cast<u32>(id);
        }
        addBuiltin(m_sdkValues, "vec2", Builtin::Vec2Namespace, TypeTable::kError);
        // 시스템 이벤트 (ADR-0063) — enum GameEventKind (값 · 타입 이름공간) · 구조체 GameEvent (onEvent 의 e)
        const TypeId kindType = T().newEnum("GameEventKind");
        for (const api::GameEventKindInfo& k : api::kGameEventKinds) {
            T().enumOf(kindType).members.push_back({std::string(k.member), static_cast<i32>(k.kind)});
        }
        {
            Symbol s;
            s.kind = SymbolKind::Enum;
            s.name = "GameEventKind";
            s.type = kindType;
            const SymbolId id = newSymbol(std::move(s));
            m_ready[id] = true;
            m_sdkValues.push_back({"GameEventKind", id});
            m_sdkTypes.push_back({"GameEventKind", id});
        }
        // GameEvent (onEvent 의 e) · ActionEvent (onAction 의 a — v0.10 RT-06-8) — 칸 종류 표가 같다
        const auto fieldType = [&](api::GameEventField type) {
            TypeId t = TypeTable::kI32;
            switch (type) {
            case api::GameEventField::EntityOrNull:
                t = T().nullableOf(T().opaque(api::AbiType::Entity));
                break;
            case api::GameEventField::Kind:
                t = kindType;
                break;
            case api::GameEventField::I32:
                t = TypeTable::kI32;
                break;
            case api::GameEventField::Number:
                t = TypeTable::kNumber;
                break;
            case api::GameEventField::String:
                t = TypeTable::kString;
                break;
            case api::GameEventField::EntityList:
                t = T().arrayOf(T().opaque(api::AbiType::Entity));
                break;
            case api::GameEventField::Bool:
                t = TypeTable::kBool;
                break;
            }
            return t;
        };
        m_gameEvent = T().newStruct("GameEvent");
        for (const api::GameEventFieldInfo& f : api::kGameEventFields) {
            T().structOf(m_gameEvent).fields.push_back(StructField{std::string(f.name), fieldType(f.type), true});
        }
        addType("GameEvent", m_gameEvent);
        m_actionEvent = T().newStruct("ActionEvent");
        for (const api::GameEventFieldInfo& f : api::kActionEventFields) {
            T().structOf(m_actionEvent).fields.push_back(StructField{std::string(f.name), fieldType(f.type), true});
        }
        addType("ActionEvent", m_actionEvent);

        // 엔진 컴포넌트 (v0.5 M2-T1, ADR-0080 1 — script/api/EngineComponents 의 표): import { Transform } from
        // "sandbox" → 값 = ComponentRef<Transform> (LOADK 의 id 는 표의 id), 타입 = 데이터 구조체 (이름 순 필드).
        // P.components (스크립트가 정의한 것 — 카탈로그에 넣는다) 에는 넣지 않는다 — 심볼 · 타입의 인덱스에
        // kEngineComponentFlag
        for (usize i = 0; i < api::kEngineComponents.size(); ++i) {
            const api::EngineComponentAccess& e = api::kEngineComponents[i];
            const std::string name(e.scriptName);
            const TypeId data = T().newStruct(name);
            std::vector<StructField> fields;
            for (const api::ComponentFieldSchema& f : api::engineComponentSchema(e).fields) {
                fields.push_back(StructField{f.name, engineFieldType(f.kind), false});
            }
            T().structOf(data).fields = std::move(fields);
            const u32 index = kEngineComponentFlag | static_cast<u32>(i);
            Symbol s;
            s.kind = SymbolKind::Component;
            s.name = name;
            s.function = index;
            s.type = T().newComponentRef(data, index);
            const SymbolId id = newSymbol(std::move(s));
            m_ready[id] = true;
            m_sdkValues.push_back({name, id});
            addType(name, data);
        }
    }

    // 엔진 컴포넌트 필드의 스크립트 타입 (defineComponent 의 field.* 와 같은 대응)
    [[nodiscard]] TypeId engineFieldType(api::ComponentFieldKind k) const {
        switch (k) {
        case api::ComponentFieldKind::I32:
        case api::ComponentFieldKind::Enum:
            return TypeTable::kI32;
        case api::ComponentFieldKind::F32:
        case api::ComponentFieldKind::F64:
            return TypeTable::kNumber;
        case api::ComponentFieldKind::Bool:
            return TypeTable::kBool;
        case api::ComponentFieldKind::Vec2:
            return m_vec2;
        case api::ComponentFieldKind::Entity:
            break;
        }
        return TypeTable::kError; // 표에 Entity 필드는 없다 (시험이 지킨다)
    }

    static ConstValue numberConst(f64 v) {
        ConstValue c;
        c.kind = ConstValue::Kind::Number;
        c.number = v;
        return c;
    }
    static ConstValue i32Const(i32 v) {
        ConstValue c;
        c.kind = ConstValue::Kind::I32;
        c.int32 = v;
        return c;
    }

    // ---- 2 import 그래프 ----------------------------------------------------------------------------------------
    [[nodiscard]] i32 findModule(std::string_view path) const {
        const auto it = std::lower_bound(P.modules.begin(), P.modules.end(), path,
                                         [](const ModuleSema& m, std::string_view p) { return m.path < p; });
        if (it != P.modules.end() && it->path == path) {
            return static_cast<i32>(it - P.modules.begin());
        }
        return kNoTarget;
    }

    void resolveImports() {
        for (u32 mi = 0; mi < P.modules.size(); ++mi) {
            if (!P.modules[mi].parsed) {
                continue;
            }
            m_ctx.module = mi;
            const Ast& a = ast();
            for (const NodeId item : a.kids(a.root)) {
                if (a.node(item).kind != NodeKind::Import) {
                    continue;
                }
                const std::string_view spec = a.str(item);
                i32 target = kNoTarget;
                if (spec == "sandbox") {
                    target = kSdkTarget;
                } else if (spec.starts_with("@")) {
                    target = packImport(item, spec);
                } else {
                    // 의존 팩의 모듈 안의 상대 경로는 그 팩 안에서 푼다 ("@inv/scripts/a.ts" 의 "./b")
                    const std::string_view pack = foreignPackOf(mod().path);
                    const std::string prefix = pack.empty() ? std::string() : std::format("@{}/", pack);
                    std::string path = resolveImportPath(std::string_view(mod().path).substr(prefix.size()), spec);
                    if (!path.empty()) {
                        path = prefix + path;
                    }
                    if (path.empty()) {
                        err("S416", item,
                            std::format("import 경로 \"{}\" 를 쓸 수 없다 — \"./이름\" · \"../이름\" (확장자 없이, "
                                        "팩의 같은 폴더 "
                                        "트리 안) 또는 \"sandbox\"",
                                        spec));
                    } else if (const i32 t = findModule(path); t == kNoTarget) {
                        err("S416", item, std::format("\"{}\" 에 해당하는 스크립트 {} 가 없다", spec, path));
                    } else {
                        target = P.modules[static_cast<usize>(t)].parsed ? t : kBrokenTarget;
                    }
                }
                m_importTargets[mi].emplace_back(item, target);
            }
        }
    }

    // "@<팩>/<경로>" (v0.4 M4-T1, ADR-0075) — 가져오는 모듈의 팩이 그 팩에 직접 의존해야 한다
    i32 packImport(NodeId item, std::string_view spec) {
        const usize slash = spec.find('/');
        const std::string_view pack =
            spec.substr(1, slash == std::string_view::npos ? std::string_view::npos : slash - 1);
        const std::string_view rest = slash == std::string_view::npos ? std::string_view() : spec.substr(slash + 1);
        const std::string local =
            rest.empty() ? std::string() : resolveImportPath("scripts/index.ts", std::format("./{}", rest));
        const bool packOk = !pack.empty() && std::all_of(pack.begin(), pack.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        });
        if (!packOk || local.empty()) {
            err("S416", item,
                std::format("import 경로 \"{}\" 를 쓸 수 없다 — 다른 팩은 \"@<팩 id>/<scripts 안 경로>\" (확장자 없이)",
                            spec));
            return kNoTarget;
        }
        const std::string_view from = foreignPackOf(mod().path);
        const auto scope =
            std::find_if(m_imports.begin(), m_imports.end(), [&](const PackImports& s) { return s.pack == from; });
        const bool allowed = scope != m_imports.end() &&
                             std::find(scope->allowed.begin(), scope->allowed.end(), pack) != scope->allowed.end();
        if (!allowed) {
            err("S416", item,
                std::format(
                    "팩 '{}' 는 {}의 의존이 아니다 — pack.json 의 dependencies · requires 에 적은 팩만 가져온다", pack,
                    from.empty() ? std::string("이 팩") : std::format("팩 '{}'", from)));
            return kNoTarget;
        }
        const std::string path = std::format("@{}/{}", pack, local);
        const i32 t = findModule(path);
        if (t == kNoTarget) {
            err("S416", item, std::format("\"{}\" 에 해당하는 팩 '{}' 의 스크립트 {} 가 없다", spec, pack, local));
            return kNoTarget;
        }
        return P.modules[static_cast<usize>(t)].parsed ? t : kBrokenTarget;
    }

    // 링크할 모듈: 이 팩의 모듈 전부 + 거기서 import 로 닿는 의존 팩의 모듈 (ADR-0075 — 쓰지 않는 의존 코드는 넣지
    // 않는다)
    void markLinked() {
        m_linked.assign(P.modules.size(), false);
        std::vector<u32> stack;
        for (u32 mi = 0; mi < P.modules.size(); ++mi) {
            if (foreignPackOf(P.modules[mi].path).empty()) {
                stack.push_back(mi);
            }
        }
        while (!stack.empty()) {
            const u32 mi = stack.back();
            stack.pop_back();
            if (m_linked[mi]) {
                continue;
            }
            m_linked[mi] = true;
            for (const auto& [item, target] : m_importTargets[mi]) {
                if (target >= 0) {
                    stack.push_back(static_cast<u32>(target));
                }
            }
        }
    }

    // 위상 순서 (의존이 먼저). 순환이면 그 import 를 끊고 S416
    void topoOrder() {
        std::vector<u8> color(P.modules.size(), 0); // 0 흰 · 1 회색 · 2 검정
        for (u32 mi = 0; mi < P.modules.size(); ++mi) {
            visit(mi, color);
        }
    }
    void visit(u32 mi, std::vector<u8>& color) {
        if (color[mi] != 0) {
            return;
        }
        color[mi] = 1;
        for (auto& [item, target] : m_importTargets[mi]) {
            if (target < 0) {
                continue;
            }
            const u32 t = static_cast<u32>(target);
            if (color[t] == 1) {
                const u32 saved = m_ctx.module;
                m_ctx.module = mi;
                err("S416", item,
                    std::format(
                        "순환 import — {} 와 {} 가 서로를 (거쳐) 가져온다 (최상위가 선언뿐이라 순환이 필요 없다)",
                        P.modules[mi].path, P.modules[t].path));
                m_ctx.module = saved;
                target = kBrokenTarget;
                continue;
            }
            visit(t, color);
        }
        color[mi] = 2;
        P.order.push_back(mi);
    }

    // ---- 3 모듈 선언 ---------------------------------------------------------------------------------------------
    void bindModule(std::vector<ScopeEntry>& into, NodeId at, const std::string& name, SymbolId s, const char* what) {
        if (findEntry(into, name) != nullptr) {
            err("S402", at, std::format("{} '{}' 가 이 모듈에 이미 있다", what, name));
            return;
        }
        into.push_back({name, s});
    }

    SymbolId errorSymbol(const std::string& name) {
        Symbol s;
        s.kind = SymbolKind::Builtin;
        s.name = name;
        s.type = TypeTable::kError;
        const SymbolId id = newSymbol(std::move(s));
        m_ready[id] = true;
        return id;
    }

    void declareModule(u32 mi) {
        m_ctx = FnCtx{};
        m_ctx.module = mi;
        ModuleScope& ms = m_mscopes[mi];
        const NodeId root = ast().root;

        // import 묶기
        for (const auto& [item, target] : m_importTargets[mi]) {
            for (const NodeId nameNode : ast().kids(item)) {
                const std::string name(ast().str(nameNode));
                const NodeId aliasNode = ast().kid(nameNode, 0);
                const std::string local = aliasNode == kNoNode ? name : std::string(ast().str(aliasNode));
                if (target == kNoTarget || target == kBrokenTarget) {
                    const SymbolId e = errorSymbol(local);
                    bindModule(ms.values, nameNode, local, e, "이름");
                    ms.types.push_back({local, e});
                    continue;
                }
                const ScopeEntry* v = nullptr;
                const ScopeEntry* t = nullptr;
                if (target == kSdkTarget) {
                    v = findEntry(m_sdkValues, name);
                    t = findEntry(m_sdkTypes, name);
                } else {
                    const ModuleSema& from = P.modules[static_cast<usize>(target)];
                    for (const auto& [n, s] : from.exportValues) {
                        if (n == name) {
                            m_tmpEntry[0] = {n, s};
                            v = &m_tmpEntry[0];
                        }
                    }
                    for (const auto& [n, s] : from.exportTypes) {
                        if (n == name) {
                            m_tmpEntry[1] = {n, s};
                            t = &m_tmpEntry[1];
                        }
                    }
                }
                if (v == nullptr && t == nullptr) {
                    err("S416", nameNode, std::format("\"{}\" 는 '{}' 를 내보내지 않는다", ast().str(item), name));
                    const SymbolId e = errorSymbol(local);
                    ms.values.push_back({local, e});
                    ms.types.push_back({local, e});
                    continue;
                }
                if (v != nullptr) {
                    bindModule(ms.values, nameNode, local, v->sym, "이름");
                }
                if (t != nullptr) {
                    bindModule(ms.types, nameNode, local, t->sym, "타입");
                }
            }
        }

        // 최상위 이름
        std::vector<std::pair<NodeId, SymbolId>> aliases;
        std::vector<std::pair<NodeId, SymbolId>> interfaces;
        std::vector<u32> fns;
        std::vector<NodeId> defaults;
        for (const NodeId item : ast().kids(root)) {
            const Node& n = node(item);
            const std::string name(ast().str(item));
            const bool exported = (n.flags & NodeFlag::Exported) != 0;
            switch (n.kind) {
            case NodeKind::Function: {
                FunctionInfo f;
                f.name = name;
                f.module = mi;
                f.decl = item;
                P.functions.push_back(std::move(f));
                Symbol s;
                s.kind = SymbolKind::Function;
                s.name = name;
                s.module = mi;
                s.decl = item;
                s.function = static_cast<u32>(P.functions.size() - 1);
                const SymbolId id = newSymbol(std::move(s));
                m_ready[id] = true;
                bindModule(ms.values, item, name, id, "이름");
                if (exported) {
                    mod().exportValues.emplace_back(name, id);
                }
                fns.push_back(static_cast<u32>(P.functions.size() - 1));
                sema(item) = {TypeTable::kVoid, RefKind::Symbol, id};
                break;
            }
            case NodeKind::VarDecl: {
                Symbol s;
                s.kind = SymbolKind::ModuleConst;
                s.name = name;
                s.module = mi;
                s.decl = item;
                const SymbolId id = newSymbol(std::move(s));
                bindModule(ms.values, item, name, id, "이름");
                if (exported) {
                    mod().exportValues.emplace_back(name, id);
                }
                sema(item) = {TypeTable::kError, RefKind::Symbol, id};
                break;
            }
            case NodeKind::TypeAlias:
            case NodeKind::Interface: {
                Symbol s;
                s.kind = SymbolKind::Type;
                s.name = name;
                s.module = mi;
                s.decl = item;
                if (n.kind == NodeKind::Interface) {
                    s.type = T().newStruct(name);
                }
                const SymbolId id = newSymbol(std::move(s));
                bindModule(ms.types, item, name, id, "타입");
                if (exported) {
                    mod().exportTypes.emplace_back(name, id);
                }
                (n.kind == NodeKind::Interface ? interfaces : aliases).emplace_back(item, id);
                sema(item) = {TypeTable::kError, RefKind::Symbol, id};
                break;
            }
            case NodeKind::Enum: {
                Symbol s;
                s.kind = SymbolKind::Enum;
                s.name = name;
                s.module = mi;
                s.decl = item;
                s.type = T().newEnum(name);
                const SymbolId id = newSymbol(std::move(s));
                bindModule(ms.values, item, name, id, "이름");
                bindModule(ms.types, item, name, id, "타입");
                if (exported) {
                    mod().exportValues.emplace_back(name, id);
                    mod().exportTypes.emplace_back(name, id);
                }
                sema(item) = {sym(id).type, RefKind::Symbol, id};
                break;
            }
            case NodeKind::ExportDefault:
                defaults.push_back(item);
                break;
            default:
                break;
            }
        }

        // interface 필드 (재귀 interface 는 구조체를 먼저 만들었으니 서로를 가리킬 수 있다)
        for (const auto& [item, id] : interfaces) {
            m_ready[id] = true;
            std::vector<StructField> fields;
            for (const NodeId prop : ast().kids(item)) {
                const std::string fname(ast().str(prop));
                bool dup = false;
                for (const StructField& f : fields) {
                    dup = dup || f.name == fname;
                }
                if (dup) {
                    err("S402", prop, std::format("필드 '{}' 가 두 번 있다", fname));
                    continue;
                }
                StructField f;
                f.name = fname;
                f.type = resolveType(ast().kid(prop, 0), false);
                f.readonly = (node(prop).flags & NodeFlag::Readonly) != 0;
                fields.push_back(std::move(f));
            }
            T().structOf(sym(id).type).fields = std::move(fields);
        }
        for (const auto& [item, id] : aliases) {
            (void)item;
            resolveAlias(id);
        }
        for (const u32 fi : fns) {
            declareSignature(fi);
        }
        // enum 과 최상위 const 는 소스 순서대로 (서로의 앞 것을 쓸 수 있다)
        for (const NodeId item : ast().kids(root)) {
            if (node(item).kind == NodeKind::Enum) {
                declareEnum(item, sema(item).refIndex);
            } else if (node(item).kind == NodeKind::VarDecl) {
                declareModuleConst(item);
            }
        }
        // export default defineSystem — 모듈의 함수 서명 · const 가 다 정해진 뒤 (메서드 몸은 4 에서)
        for (usize i = 0; i < defaults.size(); ++i) {
            if (i > 0) {
                err("S426", defaults[i], "export default 는 모듈에 하나 — 시스템마다 파일을 나눈다");
                continue;
            }
            declareSystem(defaults[i]);
        }
    }

    TypeId resolveAlias(SymbolId id) {
        Symbol& s = sym(id);
        if (m_ready[id]) {
            return s.type;
        }
        if (m_resolving.size() <= id) {
            m_resolving.resize(id + 1, false);
        }
        if (m_resolving[id]) {
            const u32 saved = m_ctx.module;
            m_ctx.module = s.module;
            err("S417", s.decl, std::format("타입 별칭 '{}' 가 자기 자신을 가리킨다 (순환)", s.name));
            m_ctx.module = saved;
            s.type = TypeTable::kError;
            m_ready[id] = true;
            return TypeTable::kError;
        }
        m_resolving[id] = true;
        const u32 saved = m_ctx.module;
        m_ctx.module = s.module;
        const TypeId t = resolveType(ast().kid(s.decl, 0), false);
        m_ctx.module = saved;
        sym(id).type = t;
        m_ready[id] = true;
        m_resolving[id] = false;
        return t;
    }

    void declareEnum(NodeId item, SymbolId id) {
        const TypeId et = sym(id).type;
        m_ready[id] = true; // 멤버 값이 앞 멤버를 쓸 수 있다 (E.A) — 아직 없는 멤버는 S406
        i64 next = 0;
        for (const NodeId member : ast().kids(item)) {
            const std::string mname(ast().str(member));
            EnumType& e = T().enumOf(et);
            bool dup = false;
            for (const EnumMemberInfo& m : e.members) {
                dup = dup || m.name == mname;
            }
            if (dup) {
                err("S402", member, std::format("enum 멤버 '{}' 가 두 번 있다", mname));
                continue;
            }
            const NodeId init = ast().kid(member, 0);
            if (init != kNoNode) {
                expr(init, TypeTable::kI32);
                const ConstValue& c = cval(init);
                if ((c.kind == ConstValue::Kind::I32) || (c.kind == ConstValue::Kind::Number && fitsI32(c.number))) {
                    next = c.kind == ConstValue::Kind::I32 ? c.int32 : static_cast<i64>(c.number);
                } else if (!T().isError(sema(init).type)) {
                    err("S418", init, "enum 값은 i32 범위의 정수 상수식이다 (문자열 enum 은 없다)");
                }
            }
            if (next > std::numeric_limits<i32>::max()) {
                err("S418", member, "enum 값이 i32 를 넘는다");
                next = 0;
            }
            T().enumOf(et).members.push_back({mname, static_cast<i32>(next)});
            ++next;
        }
    }

    void declareSignature(u32 fi) {
        FunctionInfo& f = P.functions[fi];
        const NodeId decl = f.decl;
        const auto kids = ast().kids(decl);
        // 자식: Param… , 반환 타입|kNoNode, Block
        const usize paramCount = kids.size() - 2;
        std::vector<TypeId> params;
        std::vector<SymbolId> paramSyms;
        for (usize i = 0; i < paramCount; ++i) {
            const NodeId p = kids[i];
            const std::string pname(ast().str(p));
            bool dup = false;
            for (const SymbolId s : paramSyms) {
                dup = dup || sym(s).name == pname;
            }
            if (dup) {
                err("S402", p, std::format("매개변수 '{}' 가 두 번 있다", pname));
            }
            TypeId pt = TypeTable::kError;
            if (ast().kid(p, 0) == kNoNode) {
                err("S414", p, std::format("매개변수 '{}' 에 타입을 적는다 (x: number)", pname));
            } else {
                pt = resolveType(ast().kid(p, 0), false);
            }
            Symbol s;
            s.kind = SymbolKind::Param;
            s.name = pname;
            s.type = pt;
            s.module = f.module;
            s.decl = p;
            s.mutableVar = true;
            const SymbolId sid = newSymbol(std::move(s));
            m_ready[sid] = true;
            sema(p) = {pt, RefKind::Symbol, sid};
            params.push_back(pt);
            paramSyms.push_back(sid);
        }
        FunctionInfo& g = P.functions[fi];
        g.params = std::move(params);
        g.paramSymbols = std::move(paramSyms);
        const NodeId ret = kids[paramCount];
        if (ret != kNoNode) {
            g.result = resolveType(ret, true);
            g.resultDeclared = true;
        }
    }

    void declareModuleConst(NodeId item) {
        const SymbolId id = sema(item).refIndex;
        const NodeId typeNode = ast().kid(item, 0);
        const NodeId init = ast().kid(item, 1);
        if (init != kNoNode && isDefineComponentCall(init)) {
            m_declaringState = isSdkBuiltin(ast().kid(init, 0), Builtin::DefineState);
            declareComponent(item, id, typeNode, init, m_declaringState);
            m_declaringState = false;
            return;
        }
        TypeId declared = kNoExpect;
        if (typeNode != kNoNode) {
            declared = resolveType(typeNode, false);
        }
        TypeId t = TypeTable::kError;
        if (init != kNoNode) {
            const TypeId it = expr(init, declared);
            t = declared == kNoExpect ? it : declared;
            if (declared != kNoExpect) {
                assignTo(init, it, declared);
            }
            const ConstValue& c = cval(init);
            const TypeKind k = T().kind(T().nonNull(t));
            if (T().isError(it)) {
                // 이미 보고했다
            } else if (k == TypeKind::Array || k == TypeKind::Struct) {
                err("S415", init,
                    "최상위 const 는 기본 타입 (number · i32 · boolean · string · enum) 상수만 — 표 · 구조체 상수는 "
                    "[v0.3 뒤 검토], 함수 안에서 만든다");
                t = TypeTable::kError;
            } else if (!c.has()) {
                err("S415", init,
                    "최상위 const 는 상수식이다 (리터럴 · 연산 · 앞의 const · enum 값) — 틱을 넘는 상태는 "
                    "컴포넌트에");
            } else {
                sym(id).value = c;
            }
        }
        sym(id).type = t;
        sema(item).type = t;
        m_ready[id] = true;
    }

    // ---- defineSystem (ADR-0062 · 0063, 19 17 · 18장) -------------------------------------------------------------
    // export default defineSystem({ id, domain?, intervalTicks?, eventsPerTick?, events?, onTick · onStart · onStop ·
    // onEvent · onUpdate }) — 값은 상수, 콜백은 메서드 하나가 함수 하나 (Program::functions). 정의에 오류가 있어도
    // 메서드 몸은 검사한다. domain 은 메서드보다 먼저 읽는다 (ctx 의 타입을 정하므로 — 키 순서와 무관)
    void declareSystem(NodeId item) {
        const NodeId init = ast().kid(item, 0);
        if (init != kNoNode && node(init).kind == NodeKind::Call && node(ast().kid(init, 0)).kind == NodeKind::Ident &&
            ast().str(ast().kid(init, 0)) == "defineSystem" &&
            !isSdkBuiltin(ast().kid(init, 0), Builtin::DefineSystem)) {
            err("S401", ast().kid(init, 0), "없는 이름 'defineSystem' — import { defineSystem } from \"sandbox\"");
            return;
        }
        if (init == kNoNode || node(init).kind != NodeKind::Call ||
            !isSdkBuiltin(ast().kid(init, 0), Builtin::DefineSystem)) {
            err("S423", item, "export default 는 defineSystem({ … }) 만 — 다른 것은 export function · const 로");
            return;
        }
        const auto kids = ast().kids(init);
        if (kids.size() != 2 || node(kids[1]).kind != NodeKind::ObjectLit) {
            err("S426", init, "defineSystem({ id, onTick(ctx) { … } }) — 객체 리터럴 하나를 넘긴다");
            return;
        }
        SystemDecl sd;
        sd.module = mod().path;
        sd.line = node(init).pos.line;
        sd.column = node(init).pos.column;
        sd.decl = init;
        bool ok = true;
        bool haveId = false;
        NodeId intervalAt = kNoNode;
        NodeId eventsAt = kNoNode;
        NodeId perTickAt = kNoNode;
        std::vector<std::string> seen;
        NodeId domainAt = kNoNode;
        for (const NodeId p : ast().kids(kids[1])) {
            if (ast().str(p) == "domain" && node(p).kind == NodeKind::Property &&
                (node(p).flags & NodeFlag::Shorthand) == 0) {
                const NodeId value = ast().kid(p, 0);
                if (node(value).kind == NodeKind::String && ast().str(value) == "client") {
                    sd.domain = api::HostDomain::Client;
                }
            }
        }
        const bool client = sd.domain == api::HostDomain::Client;
        bool wrongCallback = false; // 도메인에 맞지 않는 콜백을 이미 알렸다
        for (const NodeId p : ast().kids(kids[1])) {
            const std::string key(ast().str(p));
            const bool method = node(p).kind == NodeKind::Method;
            if (std::find(seen.begin(), seen.end(), key) != seen.end()) {
                err("S402", p, std::format("키 '{}' 가 두 번 있다", key));
                ok = false;
                continue;
            }
            seen.push_back(key);
            // Runtime v2 의 예약 콜백 (v0.5 M2-T7 — api::kCallbacks, ADR-0086 6): 이 도메인에서 아직 없는 이름은 지금
            // 쓰지 못한다 — 나중에 생길 때 기존 스크립트의 뜻이 바뀌지 않게
            if (key == "onPostPhysics") {
                err("S426", p,
                    "onPostPhysics 는 두지 않는다 — onTick 이 이미 물리 뒤 (단계 16b, docs/22-RUNTIME-V2.md 3.1)");
                ok = false;
                wrongCallback = true; // 빠진 콜백 오류를 겹치지 않게
                continue;
            }
            if (const api::CallbackInfo* cb = api::findCallback(key, client);
                cb != nullptr && cb->status == api::CallbackStatus::Planned) {
                err("S426", p,
                    std::format("{} 는 {} 시스템의 예약된 콜백 이름이다 — [계획 {}] {} (docs/22-RUNTIME-V2.md 3.1)",
                                key, client ? "client" : "server", cb->since, cb->doc));
                ok = false;
                wrongCallback = true; // 빠진 콜백 오류를 겹치지 않게
                continue;
            }
            if (api::findCallback(key, client) == nullptr && api::isCallbackName(key)) {
                const api::CallbackInfo* other = api::findCallback(key, !client);
                if (other != nullptr && other->status == api::CallbackStatus::Planned) {
                    err("S426", p,
                        std::format("{} 는 {} 시스템의 예약된 콜백 이름이다 — [계획 {}] (docs/22-RUNTIME-V2.md 3.1)",
                                    key, client ? "server" : "client", other->since));
                    ok = false;
                    wrongCallback = true;
                    continue;
                }
            }
            u32* const callback = key == "onTick"         ? &sd.onTick
                                  : key == "onStart"      ? &sd.onStart
                                  : key == "onStop"       ? &sd.onStop
                                  : key == "onMigrate"    ? &sd.onMigrate
                                  : key == "onEvent"      ? &sd.onEvent
                                  : key == "onUpdate"     ? &sd.onUpdate
                                  : key == "onLateUpdate" ? &sd.onLateUpdate
                                  : key == "onAction"     ? &sd.onAction
                                  : key == "onPrePhysics" ? &sd.onPrePhysics
                                  : key == "onRender"     ? &sd.onRender
                                                          : nullptr;
            if (callback != nullptr) {
                if (!method) {
                    err("S426", p,
                        std::format("{} 은 메서드로 적는다 — {}(ctx) {{ … }} (공용 코드는 최상위 function 을 부른다)",
                                    key, key));
                    ok = false;
                    continue;
                }
                // onStart · onStop 은 두 도메인 (client 는 세션 수명주기 — v0.10 RT-06-7, ADR-0140)
                const bool clientOnly =
                    key == "onUpdate" || key == "onLateUpdate" || key == "onAction" || key == "onRender";
                const bool serverOnly =
                    key == "onTick" || key == "onMigrate" || key == "onPrePhysics"; // onEvent 는 두 도메인 (ADR-0141)
                if ((clientOnly && !client) || (serverOnly && client)) {
                    // 몸은 그래도 검사한다 — 도메인에 맞는 ctx 로 (오류를 겹치지 않게)
                    err("S426", p,
                        clientOnly
                            ? std::format("{} 는 domain: \"client\" 시스템의 콜백이다 — 서버 시스템은 onTick", key)
                            : std::format("client 시스템의 콜백은 onUpdate · onLateUpdate · onStart · onStop · onEvent "
                                          "· onAction 이다 — {} 는 서버 시스템에 (ADR-0067)",
                                          key));
                    ok = false;
                    wrongCallback = true;
                }
                *callback = declareSystemMethod(p, ok,
                                                key == "onEvent"    ? m_gameEvent
                                                : key == "onAction" ? m_actionEvent
                                                                    : TypeTable::kError,
                                                client);
                continue;
            }
            if (method) {
                err("S426", p,
                    std::format("defineSystem 의 메서드는 onTick · onPrePhysics · onStart · onStop · onEvent · "
                                "onMigrate · onUpdate · onLateUpdate · onAction 뿐이다 ('{}')",
                                key));
                ok = false;
                continue;
            }
            if (node(p).kind != NodeKind::Property || (node(p).flags & NodeFlag::Shorthand) != 0) {
                err("S426", p, std::format("defineSystem 의 '{}' 는 키: 상수 로 적는다", key));
                ok = false;
                continue;
            }
            const NodeId value = ast().kid(p, 0);
            if (key == "id" || key == "domain") {
                const TypeId t = expr(value, TypeTable::kString);
                if (T().isError(t) || !assignTo(value, t, TypeTable::kString)) {
                    ok = false;
                    continue;
                }
                if (cval(value).kind != ConstValue::Kind::String) {
                    err("S426", value, std::format("{} 는 문자열 상수다", key));
                    ok = false;
                    continue;
                }
                const std::string& text = cval(value).string;
                if (key == "domain") {
                    domainAt = p;
                    if (text != "server" && text != "client") {
                        err("S426", value, std::format("domain '{}' — \"server\" (기본값) 또는 \"client\"", text));
                        ok = false;
                    }
                    if (text == "client" && !client) {
                        // 메서드의 ctx 타입을 먼저 정해야 해서 리터럴만 본다
                        err("S426", value, "domain 은 문자열 리터럴로 적는다 — domain: \"client\"");
                        ok = false;
                    }
                    continue;
                }
                sd.id = text;
                haveId = true;
                if (!api::isValidComponentId(sd.id)) {
                    err("S426", value,
                        std::format(
                            "id '{}' — 이름공간.이름 (소문자 · 숫자 · _ · 점, 점 하나 이상: \"rpg.mana.regen\")",
                            sd.id));
                    ok = false;
                } else if (api::isEngineComponentNamespace(sd.id)) {
                    err("S426", value,
                        std::format("id '{}' 는 엔진 이름공간이다 — 게임 · 스튜디오 이름공간을 쓴다", sd.id));
                    ok = false;
                } else {
                    for (const SystemDecl& other : P.systems) {
                        if (other.id == sd.id) {
                            err("S426", value,
                                std::format("시스템 id '{}' 가 이미 {}:{} 에 있다", sd.id, other.module, other.line));
                            ok = false;
                        }
                    }
                }
            } else if (key == "intervalTicks" || key == "eventsPerTick") {
                const bool interval = key == "intervalTicks";
                const u32 hi = interval ? kMaxSystemIntervalTicks : api::kMaxEventsPerTick;
                (interval ? intervalAt : perTickAt) = p;
                const auto v = constI32Arg(value, key, "S426");
                if (!v) {
                    ok = false;
                } else if (*v < 1 || static_cast<u32>(*v) > hi) {
                    err("S426", value, std::format("{} 는 1 ~ {} — {} 이다", key, hi, *v));
                    ok = false;
                } else {
                    (interval ? sd.intervalTicks : sd.eventsPerTick) = static_cast<u32>(*v);
                }
            } else if (key == "events") {
                eventsAt = p;
                ok = declareSystemEvents(value, sd) && ok;
            } else if (key == "stage") {
                err("S426", p,
                    "단계는 고정이다 (onTick 16b · 나머지 17d — 순서는 팩 순서 · 시스템 id, ADR-0062 · 0063)");
                ok = false;
            } else {
                err("S426", p,
                    std::format(
                        "defineSystem 에 '{}' 키는 없다 — id · domain · intervalTicks · eventsPerTick · events · "
                        "onTick · onStart · onStop · onEvent · onMigrate · onUpdate · onLateUpdate · onAction",
                        key));
                expr(value, kNoExpect);
                ok = false;
            }
        }
        if (!haveId) {
            err("S426", init, "defineSystem 에 id 가 없다 (\"rpg.mana.regen\")");
            ok = false;
        }
        const auto none = [](u32 f) { return f == api::kNoCallback; };
        if (client) {
            // client 시스템 = 프레임 콜백 (onUpdate · onLateUpdate) + 세션 수명주기 (onStart · onStop) + 복제된 서버
            // 이벤트 (onEvent — eventsPerTick 은 프레임마다) — 틱 주기는 서버의 것 (ADR-0067 · 0140 · 0141)
            if (intervalAt != kNoNode) {
                err("S426", intervalAt, "intervalTicks 는 서버 시스템의 것이다 — client 시스템은 매 프레임 onUpdate");
                ok = false;
            }
            if (none(sd.onUpdate) && none(sd.onLateUpdate) && none(sd.onStart) && none(sd.onStop) && none(sd.onEvent) &&
                none(sd.onAction) && none(sd.onRender) && !wrongCallback) {
                err("S426", domainAt != kNoNode ? domainAt : init,
                    "client 시스템에 콜백이 없다 — onUpdate(ctx) { … } · onLateUpdate · onStart · onStop · onEvent · "
                    "onAction 중 하나 이상");
                ok = false;
            }
            // client 에는 타이머가 없다 — onEvent 가 받을 것은 구독뿐
            if (!none(sd.onEvent) && eventsAt == kNoNode) {
                err("S426", domainAt != kNoNode ? domainAt : init,
                    "client 시스템의 onEvent 는 events 구독이 있어야 한다 — events: { death: {}, … } (타이머는 "
                    "서버만)");
                ok = false;
            }
        } else if (none(sd.onTick) && none(sd.onStart) && none(sd.onStop) && none(sd.onEvent) && none(sd.onUpdate) &&
                   none(sd.onLateUpdate) && none(sd.onAction) && none(sd.onMigrate) && none(sd.onPrePhysics) &&
                   none(sd.onRender)) {
            err("S426", init,
                "defineSystem 에 콜백이 없다 — onTick · onPrePhysics · onStart · onStop · onEvent · onMigrate 중 하나 "
                "이상");
            ok = false;
        }
        // 아래는 server 시스템의 규칙 — client 시스템은 위에서 키마다 한 번 알렸다
        if (!client && intervalAt != kNoNode && none(sd.onTick)) {
            err("S426", intervalAt, "intervalTicks 는 onTick 의 주기다 — onTick 이 없다");
            ok = false;
        }
        // onEvent 만 있고 events 가 없어도 된다 — 타이머 (ctx.after · every) 의 만기를 받는다 (v0.10 RT-06-10, 서버만)
        if (eventsAt != kNoNode && none(sd.onEvent)) {
            err("S426", eventsAt, "events 를 받을 onEvent(ctx, e) { … } 가 없다");
            ok = false;
        }
        if (perTickAt != kNoNode && none(sd.onEvent)) {
            err("S426", perTickAt, "eventsPerTick 은 onEvent 의 예산이다 — onEvent 가 없다");
            ok = false;
        }
        if (!none(sd.onEvent) && sd.eventsPerTick == 0) {
            sd.eventsPerTick = api::kDefaultEventsPerTick;
        }
        // 의존 팩의 시스템은 그 팩이 돌린다 — 여기서 링크한 모듈의 것은 시스템 표에 넣지 않는다 (ADR-0075)
        if (ok && foreignPackOf(mod().path).empty()) {
            P.systems.push_back(std::move(sd));
        }
    }

    // events: { death: { tags? }, spawn: { tags? }, areaEnter: { min: [x, y], max: [x, y], tags? }, score: {},
    // action: {}, signal: {} } — 종류마다 하나, 결과는 종류 차례
    bool declareSystemEvents(NodeId v, SystemDecl& sd) {
        if (node(v).kind != NodeKind::ObjectLit) {
            err("S426", v,
                "events 는 { death: {}, spawn: {}, areaEnter: { min, max }, score: {}, action: {}, signal: {} } 객체 "
                "리터럴이다");
            expr(v, kNoExpect);
            return false;
        }
        bool ok = true;
        std::vector<std::string> seen;
        for (const NodeId p : ast().kids(v)) {
            const std::string key(ast().str(p));
            if (node(p).kind != NodeKind::Property || (node(p).flags & NodeFlag::Shorthand) != 0) {
                err("S426", p, std::format("events 의 '{}' 는 키: {{ … }} 로 적는다", key));
                ok = false;
                continue;
            }
            const api::GameEventKindInfo* k = api::findGameEventKind(key);
            if (k == nullptr) {
                err("S426", p,
                    std::format("이벤트 '{}' 는 없다 — death · spawn · areaEnter · score · action · signal · "
                                "collisionEnter · collisionExit · triggerEnter · triggerExit",
                                key));
                ok = false;
                continue;
            }
            if (k->kind == api::GameEventKind::Timer) {
                err("S426", p,
                    "timer 는 구독하지 않는다 — ctx.after · every 의 만기는 그 타이머를 만든 시스템의 onEvent 로 온다 "
                    "(docs/19-SANDBOXSCRIPT.md 18장)");
                ok = false;
                continue;
            }
            if (k->kind == api::GameEventKind::AreaEnter && sd.domain == api::HostDomain::Client) {
                err("S426", p,
                    "client 시스템은 areaEnter 를 받지 않는다 — 서버 시스템이 받아 신호 · 컴포넌트로 알린다 (client 는 "
                    "death · spawn · score · action · signal — ADR-0141)");
                ok = false;
                continue;
            }
            if (std::find(seen.begin(), seen.end(), key) != seen.end()) {
                err("S402", p, std::format("키 '{}' 가 두 번 있다", key));
                ok = false;
                continue;
            }
            seen.push_back(key);
            const NodeId obj = ast().kid(p, 0);
            if (node(obj).kind != NodeKind::ObjectLit) {
                err("S426", obj, std::format("{} 의 구독은 {{ … }} 객체 리터럴이다", key));
                expr(obj, kNoExpect);
                ok = false;
                continue;
            }
            SystemEventDecl e;
            e.kind = static_cast<u8>(k->kind);
            bool good = true;
            bool haveMin = false;
            bool haveMax = false;
            std::vector<std::string> inner;
            for (const NodeId q : ast().kids(obj)) {
                const std::string qk(ast().str(q));
                if (node(q).kind != NodeKind::Property || (node(q).flags & NodeFlag::Shorthand) != 0) {
                    err("S426", q, std::format("{} 의 '{}' 는 키: 상수 로 적는다", key, qk));
                    good = false;
                    continue;
                }
                if (std::find(inner.begin(), inner.end(), qk) != inner.end()) {
                    err("S402", q, std::format("키 '{}' 가 두 번 있다", qk));
                    good = false;
                    continue;
                }
                inner.push_back(qk);
                const NodeId qv = ast().kid(q, 0);
                if (qk == "tags" && k->tags) {
                    good = tagFilter(qv, e) && good;
                } else if (k->area && (qk == "min" || qk == "max")) {
                    const auto pt = constPoint(qv, std::format("{}.{}", key, qk));
                    if (!pt) {
                        good = false;
                    } else if (qk == "min") {
                        e.minX = pt->first;
                        e.minY = pt->second;
                        haveMin = true;
                    } else {
                        e.maxX = pt->first;
                        e.maxY = pt->second;
                        haveMax = true;
                    }
                } else {
                    err("S426", q,
                        std::format("{} 에 '{}' 는 없다 — {}", key, qk,
                                    k->area ? "min · max · tags"
                                            : (k->tags ? "tags" : std::format("키 없음 ({}: {{}})", key))));
                    expr(qv, kNoExpect);
                    good = false;
                }
            }
            if (k->area && good && (!haveMin || !haveMax)) {
                err("S426", obj, std::format("{} 는 min: [x, y] · max: [x, y] 를 적는다", key));
                good = false;
            }
            if (k->area && good && (e.minX > e.maxX || e.minY > e.maxY)) {
                err("S426", obj, std::format("{} 의 min 이 max 보다 크다", key));
                good = false;
            }
            if (good) {
                sd.events.push_back(std::move(e));
            }
            ok = ok && good;
        }
        if (ok && sd.events.empty()) {
            err("S426", v,
                "events 에 구독이 없다 — death · spawn · areaEnter · score · action · signal · collisionEnter · "
                "collisionExit · triggerEnter · triggerExit");
            ok = false;
        }
        std::sort(sd.events.begin(), sd.events.end(),
                  [](const SystemEventDecl& a, const SystemEventDecl& b) { return a.kind < b.kind; });
        return ok;
    }

    // [x, y] — 유한한 수 상수 둘 (f32 로 반올림 — 위치가 f32 다)
    std::optional<std::pair<f64, f64>> constPoint(NodeId v, const std::string& what) {
        if (node(v).kind != NodeKind::ArrayLit || ast().kids(v).size() != 2) {
            err("S426", v, std::format("{} 는 [x, y] — 수 상수 둘이다", what));
            if (node(v).kind != NodeKind::ArrayLit) {
                expr(v, kNoExpect);
            }
            return std::nullopt;
        }
        f64 xy[2] = {0, 0};
        for (usize i = 0; i < 2; ++i) {
            const auto c = constNumberArg(ast().kids(v)[i], what, "S426");
            if (!c) {
                return std::nullopt;
            }
            if (std::fabs(*c) > static_cast<f64>(std::numeric_limits<f32>::max())) {
                err("S426", ast().kids(v)[i], std::format("{} 이 f32 범위 밖이다", what));
                return std::nullopt;
            }
            xy[i] = api::roundToF32(*c);
        }
        return std::pair{xy[0], xy[1]};
    }

    // tags: { all?: ["a"], any?: […], none?: […] } — 문자열 상수 (콘텐츠 태그 이름 — 있는지는 콘텐츠 로드가 본다, V7)
    bool tagFilter(NodeId v, SystemEventDecl& e) {
        if (node(v).kind != NodeKind::ObjectLit) {
            err("S426", v, "tags 는 { all: [\"prey\"], any: […], none: […] } 객체 리터럴이다");
            expr(v, kNoExpect);
            return false;
        }
        bool ok = true;
        std::vector<std::string> seen;
        for (const NodeId p : ast().kids(v)) {
            const std::string key(ast().str(p));
            std::vector<std::string>* list = key == "all"    ? &e.all
                                             : key == "any"  ? &e.any
                                             : key == "none" ? &e.none
                                                             : nullptr;
            if (node(p).kind != NodeKind::Property || (node(p).flags & NodeFlag::Shorthand) != 0 || list == nullptr) {
                err("S426", p, std::format("tags 의 키는 all · any · none 뿐이다 ('{}')", key));
                ok = false;
                continue;
            }
            if (std::find(seen.begin(), seen.end(), key) != seen.end()) {
                err("S402", p, std::format("키 '{}' 가 두 번 있다", key));
                ok = false;
                continue;
            }
            seen.push_back(key);
            const NodeId arr = ast().kid(p, 0);
            if (node(arr).kind != NodeKind::ArrayLit) {
                err("S426", arr, std::format("tags.{} 는 태그 이름 배열이다 ([\"prey\"])", key));
                expr(arr, kNoExpect);
                ok = false;
                continue;
            }
            if (ast().kids(arr).size() > api::kMaxEventTags) {
                err("S426", arr, std::format("tags.{} 는 {} 개까지", key, api::kMaxEventTags));
                ok = false;
                continue;
            }
            for (const NodeId t : ast().kids(arr)) {
                const TypeId tt = expr(t, TypeTable::kString);
                if (T().isError(tt) || !assignTo(t, tt, TypeTable::kString)) {
                    ok = false;
                    continue;
                }
                if (cval(t).kind != ConstValue::Kind::String || cval(t).string.empty()) {
                    err("S426", t, "태그 이름은 빈 문자열이 아닌 상수다");
                    ok = false;
                    continue;
                }
                list->push_back(cval(t).string);
            }
        }
        return ok;
    }

    // 시스템 메서드 → 함수 하나. 서명: onTick · onStart · onStop = (ctx?) — 타입을 적지 않으면 ServerContext, onEvent =
    // (ctx?, e?) — e 는 GameEvent, client 시스템의 메서드 = (ctx?) — ClientContext. 반환 void. 서명이 틀리면 ok = false
    // (몸은 그래도 검사한다 — 적은 타입으로)
    // 콜백 메서드의 몸에서 ctx 로 바로 부른 Host 함수의 Capability (v0.10 RT-06-7 — 22 3.2 의 검사기 겹). 도우미
    // 함수 · 화살표 함수 안의 호출은 어느 콜백인지 모른다 — 실행 검사 (호출 토큰, ADR-0137) 가 본다
    void checkCallbackCapability(NodeId at, const api::HostFunction& h) {
        if (m_ctx.function < 0) {
            return;
        }
        const FunctionInfo& f = P.functions[static_cast<usize>(m_ctx.function)];
        if (f.callbackCaps == 0 || (f.callbackCaps & api::capBit(h.capability)) != 0) {
            return;
        }
        const usize colon = f.name.rfind(':');
        const std::string_view callback =
            colon == std::string::npos ? std::string_view(f.name) : std::string_view(f.name).substr(colon + 1);
        err("S404", at,
            std::format(
                "{} 는 {} 에서 부를 수 없다 — Capability {} 를 그 콜백이 허락하지 않는다 (docs/22-RUNTIME-V2.md "
                "3.2)",
                h.id, callback, api::capabilityName(h.capability)));
    }

    // second = 둘째 매개변수의 타입 (onEvent 의 GameEvent · onAction 의 ActionEvent), kError = ctx 하나
    u32 declareSystemMethod(NodeId m, bool& ok, TypeId second, bool client) {
        const bool event = second != TypeTable::kError;
        FunctionInfo f;
        f.name = std::string(ast().str(m));
        f.module = m_ctx.module;
        f.decl = m;
        f.result = TypeTable::kVoid;
        f.resultDeclared = true;
        const auto kids = ast().kids(m);
        const usize paramCount = kids.size() - 2;
        const usize maxParams = event ? 2 : 1;
        const TypeId ctxType = T().opaque(client ? api::AbiType::ClientContext : api::AbiType::ServerContext);
        f.callbackCaps = api::callbackCapabilities(f.name, client); // 몸의 ctx 호출을 S404 로 (v0.10 RT-06-7)
        if (paramCount > maxParams) {
            err("S426", kids[maxParams],
                event ? std::format("{} 의 매개변수는 (ctx, {}) 둘이다", f.name, second == m_actionEvent ? "a" : "e")
                      : std::format("{} 의 매개변수는 ctx 하나다", f.name));
            ok = false;
        }
        for (usize i = 0; i < paramCount; ++i) {
            const NodeId p = kids[i];
            const TypeId want = i == 0 ? ctxType : second;
            TypeId pt = want;
            if (ast().kid(p, 0) != kNoNode) {
                pt = resolveType(ast().kid(p, 0), false);
                if (!T().isError(pt) && pt != want && i < maxParams) {
                    err("S426", p,
                        std::format("{} 의 {} 는 {} 다 — {} 이다", f.name, i == 0 ? "ctx" : "e", T().name(want),
                                    T().name(pt)));
                    pt = TypeTable::kError;
                    ok = false;
                }
            }
            if (i >= maxParams) {
                pt = TypeTable::kError;
            }
            Symbol s;
            s.kind = SymbolKind::Param;
            s.name = std::string(ast().str(p));
            s.type = pt;
            s.module = f.module;
            s.decl = p;
            s.mutableVar = true;
            const SymbolId sid = newSymbol(std::move(s));
            m_ready[sid] = true;
            sema(p) = {pt, RefKind::Symbol, sid};
            f.params.push_back(pt);
            f.paramSymbols.push_back(sid);
        }
        if (const NodeId ret = kids[paramCount]; ret != kNoNode) {
            const TypeId rt = resolveType(ret, true);
            if (!T().isError(rt) && rt != TypeTable::kVoid) {
                err("S426", ret, std::format("{} 는 값을 돌려주지 않는다 (void) — {} 이다", f.name, T().name(rt)));
                f.result = rt; // 몸의 return 이 이어서 S412 를 내지 않게
                ok = false;
            }
        }
        P.functions.push_back(std::move(f));
        return static_cast<u32>(P.functions.size() - 1);
    }

    // ---- defineComponent (ADR-0059, 19 15장) -----------------------------------------------------------------------
    // 조용한 찾기 (최상위 문맥 — 모듈 이름공간 · 전역). 없으면 보통 길이 S401 을 낸다
    bool isSdkBuiltin(NodeId n, Builtin b) {
        if (node(n).kind != NodeKind::Ident) {
            return false;
        }
        const std::string_view name = ast().str(n);
        const ScopeEntry* e = findEntry(m_mscopes[m_ctx.module].values, name);
        if (e == nullptr) {
            e = findEntry(m_globals, name);
        }
        return e != nullptr && sym(e->sym).kind == SymbolKind::Builtin && sym(e->sym).builtin == b;
    }
    bool isDefineComponentCall(NodeId init) {
        return node(init).kind == NodeKind::Call && (isSdkBuiltin(ast().kid(init, 0), Builtin::DefineComponent) ||
                                                     isSdkBuiltin(ast().kid(init, 0), Builtin::DefineState));
    }

    std::optional<f64> constNumberArg(NodeId v, std::string_view what, const char* code = "S424") {
        const TypeId t = expr(v, TypeTable::kNumber);
        if (T().isError(t) || !assignTo(v, t, TypeTable::kNumber)) {
            return std::nullopt;
        }
        const ConstValue& c = cval(v);
        if (!c.has() || !std::isfinite(c.asNumber())) {
            err(code, v, std::format("{} 는 유한한 수 상수다", what));
            return std::nullopt;
        }
        return c.asNumber();
    }
    std::optional<i32> constI32Arg(NodeId v, std::string_view what, const char* code = "S424") {
        const TypeId t = expr(v, TypeTable::kI32);
        if (T().isError(t) || !assignTo(v, t, TypeTable::kI32)) {
            return std::nullopt;
        }
        const ConstValue& c = cval(v);
        if (c.kind == ConstValue::Kind::I32) {
            return c.int32;
        }
        if (c.kind == ConstValue::Kind::Number && fitsI32(c.number)) {
            return static_cast<i32>(c.number);
        }
        err(code, v, std::format("{} 는 i32 정수 상수다", what));
        return std::nullopt;
    }
    std::optional<bool> constBoolArg(NodeId v, std::string_view what) {
        const TypeId t = expr(v, TypeTable::kBool);
        if (T().isError(t) || !assignTo(v, t, TypeTable::kBool)) {
            return std::nullopt;
        }
        if (cval(v).kind != ConstValue::Kind::Bool) {
            err("S424", v, std::format("{} 는 boolean 상수다 (true · false)", what));
            return std::nullopt;
        }
        return cval(v).boolean;
    }

    // { min, max } — 둘 다 적는다
    bool rangeArg(NodeId v, bool integer, api::ComponentFieldSchema& f) {
        if (node(v).kind != NodeKind::ObjectLit) {
            err("S424", v, "범위는 { min: …, max: … } 객체 리터럴이다");
            expr(v, kNoExpect);
            return false;
        }
        std::optional<f64> lo;
        std::optional<f64> hi;
        bool ok = true;
        for (const NodeId p : ast().kids(v)) {
            const std::string_view key = ast().str(p);
            if (node(p).kind != NodeKind::Property || (node(p).flags & NodeFlag::Shorthand) != 0 ||
                (key != "min" && key != "max")) {
                err("S424", p, std::format("범위의 키는 min · max 뿐이다 ('{}')", key));
                ok = false;
                continue;
            }
            std::optional<f64>& slot = key == "min" ? lo : hi;
            if (slot) {
                err("S402", p, std::format("키 '{}' 가 두 번 있다", key));
                ok = false;
                continue;
            }
            const NodeId value = ast().kid(p, 0);
            if (integer) {
                if (const auto x = constI32Arg(value, std::format("범위 {}", key))) {
                    slot = static_cast<f64>(*x);
                }
            } else {
                slot = constNumberArg(value, std::format("범위 {}", key));
            }
            ok = ok && slot.has_value();
        }
        if (!ok) {
            return false;
        }
        if (!lo || !hi) {
            err("S424", v, "범위는 min 과 max 를 둘 다 적는다");
            return false;
        }
        if (*lo > *hi) {
            err("S424", v, std::format("범위 min {} 이 max {} 보다 크다", *lo, *hi));
            return false;
        }
        f.hasRange = true;
        f.min = *lo;
        f.max = *hi;
        return true;
    }

    // field.종류(…) 하나 → 필드 스키마 (이름은 부르는 쪽이 채운다)
    std::optional<api::ComponentFieldSchema> fieldDef(NodeId v, TypeId& valueType) {
        using K = api::ComponentFieldKind;
        if (node(v).kind != NodeKind::Call || node(ast().kid(v, 0)).kind != NodeKind::Member ||
            !isSdkBuiltin(ast().kid(ast().kid(v, 0), 0), Builtin::FieldNamespace)) {
            err("S424", v, "필드는 field.i32 · f32 · f64 · bool · vec2 · entity · enumOf (…) 로 적는다");
            if (node(v).kind != NodeKind::Call) {
                expr(v, kNoExpect);
            }
            return std::nullopt;
        }
        const NodeId callee = ast().kid(v, 0);
        const std::string_view kind = ast().str(callee);
        const auto kids = ast().kids(v);
        const std::vector<NodeId> args(kids.begin() + 1, kids.end());
        api::ComponentFieldSchema f;
        auto argCount = [&](usize minArgs, usize maxArgs) {
            if (args.size() < minArgs || args.size() > maxArgs) {
                const std::string want =
                    minArgs == maxArgs ? std::format("{}", maxArgs) : std::format("{} ~ {}", minArgs, maxArgs);
                err("S405", v, std::format("field.{} 는 인자 {} 개 — {} 개를 넘겼다", kind, want, args.size()));
                return false;
            }
            return true;
        };
        bool ok = true;
        if (kind == "i32" || kind == "f32" || kind == "f64") {
            const bool integer = kind == "i32";
            f.kind = integer ? K::I32 : (kind == "f32" ? K::F32 : K::F64);
            valueType = integer ? TypeTable::kI32 : TypeTable::kNumber;
            if (!argCount(0, 2)) {
                return std::nullopt;
            }
            if (!args.empty()) {
                if (integer) {
                    const auto x = constI32Arg(args[0], "기본값");
                    ok = x.has_value();
                    f.defaultValue = x ? static_cast<f64>(*x) : 0.0;
                } else {
                    const auto x = constNumberArg(args[0], "기본값");
                    ok = x.has_value();
                    f.defaultValue = x.value_or(0.0);
                }
            }
            if (args.size() == 2) {
                ok = rangeArg(args[1], integer, f) && ok;
            }
            if (!ok) {
                return std::nullopt;
            }
            if (f.kind == K::F32) {
                if (std::fabs(f.defaultValue) > static_cast<f64>(std::numeric_limits<f32>::max())) {
                    err("S424", args[0], std::format("기본값 {} 이 f32 범위 밖이다", f.defaultValue));
                    return std::nullopt;
                }
                f.defaultValue = api::roundToF32(f.defaultValue);
            }
            if (f.hasRange && !(f.defaultValue >= f.min && f.defaultValue <= f.max)) {
                err("S424", args.empty() ? v : args[0],
                    std::format("기본값 {} 이 범위 [{}, {}] 밖이다{}", f.defaultValue, f.min, f.max,
                                args.empty() ? " — 기본값을 적는다" : ""));
                return std::nullopt;
            }
        } else if (kind == "bool") {
            f.kind = K::Bool;
            valueType = TypeTable::kBool;
            if (!argCount(0, 1)) {
                return std::nullopt;
            }
            if (!args.empty()) {
                const auto x = constBoolArg(args[0], "기본값");
                ok = x.has_value();
                f.defaultValue = x.value_or(false) ? 1.0 : 0.0;
            }
        } else if (kind == "vec2") {
            f.kind = K::Vec2;
            valueType = m_vec2;
            if (!argCount(0, 2)) {
                return std::nullopt;
            }
            f64* const slots[] = {&f.defaultValue, &f.defaultY};
            for (usize i = 0; i < args.size(); ++i) {
                const auto x = constNumberArg(args[i], i == 0 ? "x" : "y");
                if (!x) {
                    ok = false;
                    continue;
                }
                if (std::fabs(*x) > static_cast<f64>(std::numeric_limits<f32>::max())) {
                    err("S424", args[i], std::format("{} 이 f32 범위 밖이다 (vec2 = f32 둘)", *x));
                    ok = false;
                    continue;
                }
                *slots[i] = api::roundToF32(*x);
            }
        } else if (kind == "entity") {
            f.kind = K::Entity;
            valueType = T().nullableOf(T().opaque(api::AbiType::Entity));
            if (!argCount(0, 0)) {
                return std::nullopt;
            }
        } else if (kind == "enumOf") {
            f.kind = K::Enum;
            if (!argCount(1, 1)) {
                return std::nullopt;
            }
            const TypeId t = expr(args[0], kNoExpect);
            if (T().isError(t)) {
                return std::nullopt;
            }
            if (T().kind(t) != TypeKind::Enum || cval(args[0]).kind != ConstValue::Kind::I32) {
                err("S424", args[0], "field.enumOf 의 인자는 enum 멤버다 (E.A — 기본값이자 필드의 타입)");
                return std::nullopt;
            }
            valueType = t;
            const EnumType& e = T().enumOf(t);
            f.enumName = e.name;
            for (const EnumMemberInfo& m : e.members) {
                f.enumMembers.emplace_back(m.name, m.value);
            }
            f.defaultValue = static_cast<f64>(cval(args[0]).int32);
        } else {
            err("S406", callee,
                std::format("field 에는 '{}' 가 없다 — i32 · f32 · f64 · bool · vec2 · entity · enumOf", kind));
            for (const NodeId a : args) {
                expr(a, kNoExpect);
            }
            return std::nullopt;
        }
        if (!ok) {
            return std::nullopt;
        }
        return f;
    }

    // 정의 모양: { id, version?, fields, persistent?, replicated?, editorVisible?, serverOnly? } — 모두 상수
    void declareComponent(NodeId item, SymbolId id, NodeId typeNode, NodeId init, bool state) {
        auto fail = [&] {
            sym(id).type = TypeTable::kError;
            sema(item).type = TypeTable::kError;
            m_ready[id] = true;
        };
        if (typeNode != kNoNode) {
            err("S424", typeNode, "defineComponent 의 const 에는 타입을 적지 않는다 (정의가 타입을 정한다)");
        }
        const auto kids = ast().kids(init);
        if (kids.size() != 2 || node(kids[1]).kind != NodeKind::ObjectLit) {
            err("S424", init, "defineComponent({ id, version, fields: { … } }) — 객체 리터럴 하나를 넘긴다");
            for (usize i = 1; i < kids.size(); ++i) {
                expr(kids[i], kNoExpect);
            }
            fail();
            return;
        }
        const NodeId def = kids[1];
        api::ComponentSchema schema;
        schema.module = mod().path;
        schema.line = node(init).pos.line;
        schema.column = node(init).pos.column;
        bool ok = typeNode == kNoNode;
        bool haveId = false;
        bool haveFields = false;
        std::optional<bool> replicated;
        std::vector<std::string> seen;
        std::vector<std::pair<api::ComponentFieldSchema, TypeId>> fields;
        for (const NodeId p : ast().kids(def)) {
            const std::string key(ast().str(p));
            if (node(p).kind != NodeKind::Property || (node(p).flags & NodeFlag::Shorthand) != 0) {
                err("S424", p, std::format("defineComponent 의 '{}' 는 키: 상수 로 적는다", key));
                ok = false;
                continue;
            }
            if (std::find(seen.begin(), seen.end(), key) != seen.end()) {
                err("S402", p, std::format("키 '{}' 가 두 번 있다", key));
                ok = false;
                continue;
            }
            seen.push_back(key);
            const NodeId value = ast().kid(p, 0);
            if (key == "id") {
                const TypeId t = expr(value, TypeTable::kString);
                if (T().isError(t) || !assignTo(value, t, TypeTable::kString)) {
                    ok = false;
                    continue;
                }
                if (cval(value).kind != ConstValue::Kind::String) {
                    err("S424", value, "id 는 문자열 상수다");
                    ok = false;
                    continue;
                }
                schema.id = cval(value).string;
                haveId = true;
                if (!api::isValidComponentId(schema.id)) {
                    err("S424", value,
                        std::format("id '{}' — 이름공간.이름 (소문자 · 숫자 · _ · 점, 점 하나 이상: \"rpg.mana\")",
                                    schema.id));
                    ok = false;
                } else if (api::isEngineComponentNamespace(schema.id)) {
                    err("S424", value,
                        std::format("id '{}' 는 엔진 이름공간이다 — 게임 · 스튜디오 이름공간을 쓴다 (\"rpg.mana\")",
                                    schema.id));
                    ok = false;
                } else {
                    for (const ComponentDecl& other : P.components) {
                        if (other.schema.id == schema.id) {
                            err("S424", value,
                                std::format("컴포넌트 id '{}' 가 이미 {}:{} 에 있다", schema.id, other.schema.module,
                                            other.schema.line));
                            ok = false;
                        }
                    }
                }
            } else if (key == "version") {
                const auto v = constI32Arg(value, "version");
                if (!v) {
                    ok = false;
                } else if (*v < 1 || static_cast<u32>(*v) > api::kMaxComponentVersion) {
                    err("S424", value, std::format("version 은 1 ~ {} — {} 이다", api::kMaxComponentVersion, *v));
                    ok = false;
                } else {
                    schema.version = static_cast<u16>(*v);
                }
            } else if (key == "persistent" || key == "replicated" || key == "editorVisible" || key == "serverOnly") {
                const auto b = constBoolArg(value, key);
                if (!b) {
                    ok = false;
                    continue;
                }
                if (key == "persistent") {
                    schema.persistent = *b;
                } else if (key == "replicated") {
                    replicated = *b;
                } else if (key == "editorVisible") {
                    schema.editorVisible = *b;
                } else {
                    schema.serverOnly = *b;
                }
            } else if (key == "fields") {
                haveFields = true;
                if (node(value).kind != NodeKind::ObjectLit) {
                    err("S424", value, "fields 는 { 이름: field.종류(…), … } 객체 리터럴이다");
                    expr(value, kNoExpect);
                    ok = false;
                    continue;
                }
                for (const NodeId fp : ast().kids(value)) {
                    const std::string fname(ast().str(fp));
                    if (node(fp).kind != NodeKind::Property || (node(fp).flags & NodeFlag::Shorthand) != 0) {
                        err("S424", fp, std::format("필드 '{}' 는 이름: field.종류(…) 로 적는다", fname));
                        ok = false;
                        continue;
                    }
                    bool dup = false;
                    for (const auto& entry : fields) {
                        dup = dup || entry.first.name == fname;
                    }
                    if (dup) {
                        err("S402", fp, std::format("필드 '{}' 가 두 번 있다", fname));
                        ok = false;
                        continue;
                    }
                    if (!api::isValidFieldName(fname)) {
                        err("S424", fp, std::format("필드 이름 '{}' 는 식별자다 ([A-Za-z_][A-Za-z0-9_]*)", fname));
                        ok = false;
                        continue;
                    }
                    TypeId vt = TypeTable::kError;
                    auto f = fieldDef(ast().kid(fp, 0), vt);
                    if (!f) {
                        ok = false;
                        continue;
                    }
                    f->name = fname;
                    set(fp, vt);
                    fields.emplace_back(std::move(*f), vt);
                }
                if (fields.size() > api::kMaxComponentFields) {
                    err("S424", value,
                        std::format("필드는 {} 개까지 — {} 개다", api::kMaxComponentFields, fields.size()));
                    ok = false;
                }
            } else {
                err("S424", p,
                    std::format("defineComponent 에 '{}' 는 없다 — id · version · fields · persistent · replicated · "
                                "editorVisible · serverOnly",
                                key));
                expr(value, kNoExpect);
                ok = false;
            }
        }
        if (!haveId && std::find(seen.begin(), seen.end(), "id") == seen.end()) {
            err("S424", def, "defineComponent 에 id 를 적는다 (\"rpg.mana\")");
            ok = false;
        }
        if (!haveFields) {
            err("S424", def, "defineComponent 에 fields 를 적는다 ({ current: field.f32(100) })");
            ok = false;
        }
        if (schema.serverOnly && replicated.value_or(false)) {
            err("S424", def, "serverOnly 컴포넌트는 복제하지 않는다 — replicated 를 빼거나 false 로");
            ok = false;
        }
        schema.replicated = replicated.value_or(!schema.serverOnly);
        if (!ok) {
            fail();
            return;
        }
        // 이름 순 (ADR-0059 2 — 선언 순서를 바꿔도 같은 컴포넌트)
        std::sort(fields.begin(), fields.end(),
                  [](const auto& a, const auto& b) { return a.first.name < b.first.name; });
        const TypeId data = T().newStruct(sym(id).name);
        std::vector<StructField> sf;
        for (auto& entry : fields) {
            sf.push_back(StructField{entry.first.name, entry.second, false});
            schema.fields.push_back(std::move(entry.first));
        }
        T().structOf(data).fields = std::move(sf);
        schema.state = state;
        ComponentDecl d;
        d.schema = std::move(schema);
        d.symbol = id;
        d.dataType = data;
        d.module = m_ctx.module;
        d.decl = item;
        P.components.push_back(std::move(d));
        const u32 index = static_cast<u32>(P.components.size() - 1);
        const TypeId ref = T().newComponentRef(data, index); // ComponentRef<T> — ctx.read · has · query · write 의 인자
        Symbol& s = sym(id);
        s.kind = SymbolKind::Component;
        s.function = index;
        s.type = ref;
        sema(item).type = ref;
        m_ready[id] = true;
    }

    // ---- 타입 풀기 ------------------------------------------------------------------------------------------------
    TypeId resolveType(NodeId n, bool allowVoid) {
        if (n == kNoNode) {
            return TypeTable::kError;
        }
        const Node& tn = node(n);
        switch (tn.kind) {
        case NodeKind::NullType:
            return set(n, (tn.flags & NodeFlag::Undefined) != 0 ? TypeTable::kUndefined : TypeTable::kNull);
        case NodeKind::ArrayType: {
            const TypeId e = resolveType(ast().kid(n, 0), false);
            return set(n, T().arrayOf(e));
        }
        case NodeKind::UnionType: {
            TypeId inner = kNoExpect;
            bool hasNull = false;
            bool hasUndefined = false;
            bool bad = false;
            for (const NodeId k : ast().kids(n)) {
                const TypeId t = resolveType(k, false);
                if (T().isNullLiteral(t)) {
                    (T().isUndefinedFlavor(t) ? hasUndefined : hasNull) = true;
                } else if (T().kind(t) == TypeKind::Nullable) {
                    (T().isUndefinedFlavor(t) ? hasUndefined : hasNull) = true;
                    bad = bad || (inner != kNoExpect && inner != T().nonNull(t));
                    inner = T().nonNull(t);
                } else if (inner == kNoExpect || inner == t) {
                    inner = t;
                } else if (!T().isError(t) && !T().isError(inner)) {
                    bad = true;
                }
            }
            if (bad) {
                err("S417", n, "유니언은 T | null 만 — 서로 다른 타입의 유니언은 없다 (enum · 구조체로)");
                return set(n, TypeTable::kError);
            }
            if (hasNull && hasUndefined) {
                err("S331", n, "T | null | undefined 는 없다 — null 과 undefined 중 하나만 (ADR-0085 5)");
                return set(n, TypeTable::kError);
            }
            if (inner == kNoExpect) {
                return set(n, hasUndefined ? TypeTable::kUndefined : TypeTable::kNull);
            }
            if (hasUndefined) {
                return set(n, T().optionalOf(inner));
            }
            return set(n, hasNull ? T().nullableOf(inner) : inner);
        }
        case NodeKind::ObjectType: {
            const TypeId st = T().newStruct("");
            std::vector<StructField> fields;
            for (const NodeId prop : ast().kids(n)) {
                StructField f;
                f.name = std::string(ast().str(prop));
                bool dup = false;
                for (const StructField& g : fields) {
                    dup = dup || g.name == f.name;
                }
                if (dup) {
                    err("S402", prop, std::format("필드 '{}' 가 두 번 있다", f.name));
                    continue;
                }
                f.type = resolveType(ast().kid(prop, 0), false);
                f.readonly = (node(prop).flags & NodeFlag::Readonly) != 0;
                fields.push_back(std::move(f));
            }
            T().structOf(st).fields = std::move(fields);
            return set(n, st);
        }
        case NodeKind::TypeName:
            break;
        default:
            return set(n, TypeTable::kError); // 파서가 이미 보고했다 (오류 마디)
        }
        const std::string_view name = ast().str(n);
        const auto args = ast().kids(n);
        auto noArgs = [&](TypeId t) {
            if (!args.empty()) {
                err("S417", n, std::format("'{}' 는 타입 인자를 받지 않는다", name));
            }
            return set(n, t);
        };
        if (name == "number") {
            return noArgs(TypeTable::kNumber);
        }
        if (name == "boolean") {
            return noArgs(TypeTable::kBool);
        }
        if (name == "string") {
            return noArgs(TypeTable::kString);
        }
        if (name == "void") {
            if (!allowVoid) {
                err("S417", n, "void 는 반환 타입에만");
                return set(n, TypeTable::kError);
            }
            return set(n, TypeTable::kVoid);
        }
        if (name == "Array") {
            if (args.size() != 1) {
                err("S417", n, "Array 는 타입 인자 하나 (Array<T>)");
                return set(n, TypeTable::kError);
            }
            return set(n, T().arrayOf(resolveType(args[0], false)));
        }
        if (name == "Map" || name == "Set") {
            const usize want = name == "Map" ? 2 : 1;
            if (args.size() != want) {
                err("S417", n, name == "Map" ? "Map 은 타입 인자 둘 (Map<K, V>)" : "Set 은 타입 인자 하나 (Set<T>)");
                return set(n, TypeTable::kError);
            }
            const TypeId key = resolveType(args[0], false);
            if (!T().isKeyType(key)) {
                err("S404", args[0],
                    std::format(
                        "{} 의 키는 i32 · number · string · boolean · enum — {} 는 아니다 (Entity · 구조체 키는 "
                        "[계획])",
                        name, T().name(key)));
                return set(n, TypeTable::kError);
            }
            if (name == "Set") {
                return set(n, T().setOf(key));
            }
            const TypeId value = resolveType(args[1], false);
            if (T().isNullLiteral(value)) {
                err("S414", args[1], "Map 의 값 타입이 null · undefined 만이다");
                return set(n, TypeTable::kError);
            }
            return set(n, T().mapOf(key, value));
        }
        if (name == "bool") {
            err("S401", n, "타입 'bool' 은 없다 — TS 이름은 boolean");
            return set(n, TypeTable::kError);
        }
        if (const ScopeEntry* e = findEntry(m_mscopes[m_ctx.module].types, name)) {
            if (const Builtin b = sym(e->sym).builtin; b >= Builtin::CollStack && b <= Builtin::CollGraph) {
                return set(n, collType(n, b, args));
            }
            const Symbol& s = sym(e->sym);
            TypeId t = s.type;
            if (s.kind == SymbolKind::Type && s.decl != kNoNode && node0Kind(s) == NodeKind::TypeAlias) {
                t = resolveAlias(e->sym);
            }
            return noArgs(t);
        }
        for (const ForbiddenName& f : kForbiddenTypes) {
            if (f.name == name) {
                err("S413", n, std::string(f.message));
                return set(n, TypeTable::kError);
            }
        }
        if (findEntry(m_sdkTypes, name) != nullptr) {
            err("S401", n, std::format("없는 타입 '{}' — import {{ {} }} from \"sandbox\"", name, name));
        } else {
            err("S401", n, std::format("없는 타입 '{}'", name));
        }
        return set(n, TypeTable::kError);
    }

    // 심볼의 선언 마디 종류 (그 심볼의 모듈에서)
    NodeKind node0Kind(const Symbol& s) { return P.modules[s.module].ast.node(s.decl).kind; }

    // ---- 4 함수 몸 ----------------------------------------------------------------------------------------------
    void ensureFunction(u32 fi) {
        FunctionInfo& f = P.functions[fi];
        if (f.state != FunctionInfo::State::Pending) {
            return;
        }
        f.state = FunctionInfo::State::Checking;
        FnCtx saved = std::move(m_ctx);
        m_ctx = FnCtx{};
        m_ctx.module = f.module;
        m_ctx.function = static_cast<i32>(fi);
        m_ctx.inferring = !f.resultDeclared;
        m_ctx.result = f.resultDeclared ? f.result : TypeTable::kVoid;
        const NodeId decl = f.decl;
        const auto kids = ast().kids(decl);
        const NodeId body = kids.back();
        collectAssigned(body);
        Scope fnScope;
        for (const SymbolId p : f.paramSymbols) {
            Symbol& s = sym(p);
            s.maybeAssigned = isAssignedName(s.name);
            fnScope.names.push_back({s.name, p});
        }
        m_ctx.scopes.push_back(std::move(fnScope));
        // 몸 블록은 매개변수와 같은 범위 (function f(a) { let a } 는 JS 문법 오류)
        const Flow flow = blockStatements(body, /*newScope=*/false);
        FunctionInfo& g = P.functions[fi];
        if (m_ctx.inferring) {
            TypeId r = TypeTable::kVoid;
            bool bad = false;
            for (usize i = 0; i < m_ctx.returns.size(); ++i) {
                r = i == 0 ? m_ctx.returns[0] : unify(r, m_ctx.returns[i], bad);
            }
            if (bad) {
                err("S412", decl, std::format("함수 '{}' 의 return 타입이 서로 다르다 — 반환 타입을 적는다", g.name));
                r = TypeTable::kError;
            }
            g.result = r;
        }
        if (g.result != TypeTable::kVoid && !T().isError(g.result) && !flow.returns) {
            err("S412", decl,
                std::format("함수 '{}' 가 모든 길에서 값을 돌려주지 않는다 ({})", g.name, T().name(g.result)));
        }
        g.state = FunctionInfo::State::Done;
        m_ctx = std::move(saved);
    }

    void collectAssigned(NodeId n) {
        if (n == kNoNode) {
            return;
        }
        const Node& x = node(n);
        if ((x.kind == NodeKind::Assign || x.kind == NodeKind::Update)) {
            const NodeId target = ast().kid(n, 0);
            if (target != kNoNode && node(target).kind == NodeKind::Ident) {
                m_ctx.assignedNames.emplace_back(ast().str(target));
            }
        }
        for (const NodeId k : ast().kids(n)) {
            collectAssigned(k);
        }
    }
    bool isAssignedName(std::string_view name) const {
        return std::find(m_ctx.assignedNames.begin(), m_ctx.assignedNames.end(), name) != m_ctx.assignedNames.end();
    }

    // ---- 범위 · 이름 --------------------------------------------------------------------------------------------
    void pushScope(NodeId blockLike) {
        Scope s;
        if (blockLike != kNoNode) {
            prescan(blockLike, s);
        }
        m_ctx.scopes.push_back(std::move(s));
    }
    // 블록 바로 아래의 let · const 이름 (선언 전 사용을 알아보려고)
    void prescan(NodeId block, Scope& s) {
        for (const NodeId k : ast().kids(block)) {
            if (k == kNoNode) {
                continue;
            }
            if (node(k).kind == NodeKind::VarDecl) {
                s.pending.emplace_back(ast().str(k));
            } else if (node(k).kind == NodeKind::Case) {
                prescan(k, s);
            }
        }
    }
    void popScope() { m_ctx.scopes.pop_back(); }

    void declareLocal(NodeId at, const std::string& name, SymbolId id) {
        Scope& s = m_ctx.scopes.back();
        if (findEntry(s.names, name) != nullptr) {
            err("S402", at, std::format("'{}' 가 이 범위에 이미 있다", name));
        }
        s.names.push_back({name, id});
        const auto it = std::find(s.pending.begin(), s.pending.end(), name);
        if (it != s.pending.end()) {
            s.pending.erase(it);
        }
    }

    // 값 이름 찾기. 없으면 kNoSymbol (부른 쪽이 보고)
    SymbolId lookupValue(NodeId at, std::string_view name, bool& reported) {
        reported = false;
        for (auto it = m_ctx.scopes.rbegin(); it != m_ctx.scopes.rend(); ++it) {
            if (const ScopeEntry* e = findEntry(it->names, name)) {
                return e->sym;
            }
            if (std::find(it->pending.begin(), it->pending.end(), name) != it->pending.end()) {
                err("S403", at, std::format("'{}' 를 선언하기 전에 쓴다", name));
                reported = true;
                return kNoSymbol;
            }
        }
        // 화살표 몸 (v0.5 M8-T3): 바깥 함수의 지역 이름은 캡처 — 없다 (S304). 모듈 이름보다 먼저 본다 (JS 는 가까운
        // 지역 이름을 잡는다)
        for (auto outer = m_arrowOuter.rbegin(); outer != m_arrowOuter.rend(); ++outer) {
            for (const Scope& sc : (*outer)->scopes) {
                if (findEntry(sc.names, name) != nullptr) {
                    err("S304", at,
                        std::format("화살표 함수는 바깥 지역 이름 '{}' 를 쓸 수 없다 (캡처 없음 — 클로저는 [계획]) — "
                                    "최상위 const · 함수를 쓰거나 최상위 function 으로 옮긴다",
                                    name));
                    reported = true;
                    return kNoSymbol;
                }
            }
        }
        if (const ScopeEntry* e = findEntry(m_mscopes[m_ctx.module].values, name)) {
            if (m_ctx.function < 0 && !m_ready[e->sym]) {
                err("S403", at, std::format("'{}' 를 선언하기 전에 쓴다 (최상위 const 는 위에서부터)", name));
                reported = true;
                return kNoSymbol;
            }
            return e->sym;
        }
        if (const ScopeEntry* e = findEntry(m_globals, name)) {
            return e->sym;
        }
        return kNoSymbol;
    }

    void unknownValue(NodeId at, std::string_view name) {
        for (const ForbiddenName& f : kForbiddenValues) {
            if (f.name == name) {
                err("S413", at, std::string(f.message));
                return;
            }
        }
        if (findEntry(m_sdkValues, name) != nullptr) {
            err("S401", at, std::format("없는 이름 '{}' — import {{ {} }} from \"sandbox\"", name, name));
        } else if (findEntry(m_mscopes[m_ctx.module].types, name) != nullptr ||
                   findEntry(m_sdkTypes, name) != nullptr) {
            err("S411", at, std::format("'{}' 는 타입이다 — 값으로 쓸 수 없다", name));
        } else {
            err("S401", at, std::format("없는 이름 '{}'", name));
        }
    }

    // 좁히기 안내의 낱말 — T | undefined 는 undefined, 그 밖은 null
    [[nodiscard]] std::string_view nullWord(TypeId t) { return T().isUndefinedFlavor(t) ? "undefined" : "null"; }

    [[nodiscard]] bool isNarrowed(SymbolId s) const {
        return std::find(m_ctx.narrowed.begin(), m_ctx.narrowed.end(), s) != m_ctx.narrowed.end();
    }
    [[nodiscard]] bool narrowable(SymbolId s) {
        const Symbol& x = sym(s);
        return (x.kind == SymbolKind::ModuleConst || x.kind == SymbolKind::Local || x.kind == SymbolKind::Param) &&
               !x.maybeAssigned && T().kind(x.type) == TypeKind::Nullable;
    }

    // ---- 문장 ----------------------------------------------------------------------------------------------------
    Flow blockStatements(NodeId block, bool newScope) {
        const usize narrowMark = m_ctx.narrowed.size();
        if (newScope) {
            pushScope(block);
        } else {
            prescan(block, m_ctx.scopes.back());
        }
        Flow flow;
        for (const NodeId s : ast().kids(block)) {
            if (s == kNoNode) {
                continue;
            }
            const Flow f = statement(s);
            if (!flow.exits) {
                flow = f;
            }
        }
        if (newScope) {
            popScope();
        }
        m_ctx.narrowed.resize(narrowMark);
        return flow;
    }

    Flow statement(NodeId s) {
        const Node& n = node(s);
        switch (n.kind) {
        case NodeKind::Block:
            return blockStatements(s, true);
        case NodeKind::Empty:
            return {};
        case NodeKind::ExprStmt: {
            const NodeId e = ast().kid(s, 0);
            if (e != kNoNode) {
                expr(e, kNoExpect);
            }
            return {};
        }
        case NodeKind::VarDecl:
            localVar(s, /*forOfType=*/kNoExpect);
            return {};
        case NodeKind::If:
            return ifStatement(s);
        case NodeKind::While: {
            const usize mark = m_ctx.narrowed.size();
            const Facts f = condition(ast().kid(s, 0));
            applyFacts(f.whenTrue);
            loopBody(ast().kid(s, 1));
            m_ctx.narrowed.resize(mark);
            return {};
        }
        case NodeKind::DoWhile: {
            loopBody(ast().kid(s, 0));
            condition(ast().kid(s, 1));
            return {};
        }
        case NodeKind::For:
            return forStatement(s);
        case NodeKind::ForOf:
            return forOfStatement(s);
        case NodeKind::Break:
            if (m_ctx.breakable == 0) {
                err("S419", s, "break 는 반복문 · switch 안에서만");
            }
            return {true, false};
        case NodeKind::Continue:
            if (m_ctx.loops == 0) {
                err("S419", s, "continue 는 반복문 안에서만");
            }
            return {true, false};
        case NodeKind::Return:
            return returnStatement(s);
        case NodeKind::Switch:
            return switchStatement(s);
        default:
            return {};
        }
    }

    void loopBody(NodeId body) {
        ++m_ctx.loops;
        ++m_ctx.breakable;
        if (body != kNoNode) {
            statement(body);
        }
        --m_ctx.loops;
        --m_ctx.breakable;
    }

    void applyFacts(const std::vector<SymbolId>& syms) {
        for (const SymbolId s : syms) {
            m_ctx.narrowed.push_back(s);
        }
    }

    Flow ifStatement(NodeId s) {
        const usize mark = m_ctx.narrowed.size();
        const Facts f = condition(ast().kid(s, 0));
        applyFacts(f.whenTrue);
        const Flow thenFlow = ast().kid(s, 1) == kNoNode ? Flow{} : statement(ast().kid(s, 1));
        m_ctx.narrowed.resize(mark);
        Flow elseFlow;
        const NodeId elseNode = ast().kid(s, 2);
        if (elseNode != kNoNode) {
            applyFacts(f.whenFalse);
            elseFlow = statement(elseNode);
            m_ctx.narrowed.resize(mark);
        }
        // 한쪽이 빠져나가면 뒤의 문장은 다른 쪽의 사실을 안다 (if (x === null) return)
        if (thenFlow.exits && !elseFlow.exits) {
            applyFacts(f.whenFalse);
        } else if (elseFlow.exits && !thenFlow.exits && elseNode != kNoNode) {
            applyFacts(f.whenTrue);
        }
        if (elseNode == kNoNode) {
            return {};
        }
        return {thenFlow.exits && elseFlow.exits, thenFlow.returns && elseFlow.returns};
    }

    Flow forStatement(NodeId s) {
        pushScope(kNoNode);
        const usize mark = m_ctx.narrowed.size();
        const NodeId init = ast().kid(s, 0);
        if (init != kNoNode) {
            statement(init);
        }
        const NodeId cond = ast().kid(s, 1);
        Facts f;
        if (cond != kNoNode) {
            f = condition(cond);
        }
        applyFacts(f.whenTrue);
        ++m_ctx.loops;
        ++m_ctx.breakable;
        if (const NodeId update = ast().kid(s, 2); update != kNoNode) {
            statement(update);
        }
        if (const NodeId body = ast().kid(s, 3); body != kNoNode) {
            statement(body);
        }
        --m_ctx.loops;
        --m_ctx.breakable;
        m_ctx.narrowed.resize(mark);
        popScope();
        return {};
    }

    Flow forOfStatement(NodeId s) {
        const NodeId decl = ast().kid(s, 0);
        const NodeId iter = ast().kid(s, 1);
        TypeId elem = TypeTable::kError;
        // Map · Set 의 반복 (v0.5 M8-T4): for (const x of set) · for (const k of m.keys()) · for (const v of
        // m.values()) — 커서로 살아 있는 항목을 돈다 (넣은 차례, 반복 중 넣은 것은 보이고 지운 것은 건너뛴다 — JS)
        if (const std::optional<std::pair<TypeId, u32>> c = collectionIter(iter)) {
            sema(s).ref = RefKind::CollLoop;
            sema(s).refIndex = c->second;
            pushScope(kNoNode);
            if (decl != kNoNode) {
                localVar(decl, c->first);
            }
            loopBody(ast().kid(s, 2));
            popScope();
            return {};
        }
        const TypeId it = expr(iter, kNoExpect);
        if (T().kind(it) == TypeKind::Array) {
            elem = T().info(it).elem;
        } else if (T().kind(it) == TypeKind::Map) {
            err("S404", iter,
                "Map 의 for-of 는 [k, v] 쌍을 돈다 (튜플 · 구조 분해는 [계획]) — for (const k of m.keys()) 와 "
                "m.get(k)");
        } else if (T().kind(it) == TypeKind::Nullable) {
            err("S407", iter,
                std::format("{} 일 수 있다 ({}) — if (x !== {}) 로 좁힌다", nullWord(it), T().name(it), nullWord(it)));
        } else if (!T().isError(it)) {
            err("S422", iter,
                std::format("for-of 는 배열만 돈다 — {} 는 아니다 (질의는 ctx.query(…) — Entity[])", T().name(it)));
        }
        pushScope(kNoNode);
        if (decl != kNoNode) {
            localVar(decl, elem);
        }
        loopBody(ast().kid(s, 2));
        popScope();
        return {};
    }

    Flow returnStatement(NodeId s) {
        const NodeId value = ast().kid(s, 0);
        if (m_ctx.function < 0) {
            return {true, true};
        }
        if (m_ctx.inferring) {
            if (value == kNoNode) {
                m_ctx.returns.push_back(TypeTable::kVoid);
            } else {
                const TypeId t = expr(value, kNoExpect);
                if (t == TypeTable::kVoid) {
                    err("S412", value, "값이 없는 식을 돌려준다");
                }
                m_ctx.returns.push_back(T().isNullLiteral(t) ? TypeTable::kError : t);
                if (T().isNullLiteral(t)) {
                    err("S414", value, "null 을 돌려주는 함수는 반환 타입을 적는다 (T | null)");
                }
            }
            return {true, true};
        }
        if (m_ctx.result == TypeTable::kVoid) {
            if (value != kNoNode) {
                err("S412", value, "void 함수는 값을 돌려주지 않는다");
                expr(value, kNoExpect);
            }
            return {true, true};
        }
        if (value == kNoNode) {
            if (!T().isError(m_ctx.result)) {
                err("S412", s, std::format("값을 돌려줘야 한다 ({})", T().name(m_ctx.result)));
            }
            return {true, true};
        }
        const TypeId t = expr(value, m_ctx.result);
        assignTo(value, t, m_ctx.result);
        return {true, true};
    }

    Flow switchStatement(NodeId s) {
        const auto kids = ast().kids(s);
        const NodeId disc = kids[0];
        const TypeId dt = expr(disc, kNoExpect);
        const TypeKind dk = T().kind(dt);
        if (!T().isError(dt) && !T().isNumeric(dt) && dk != TypeKind::String) {
            err("S422", disc, std::format("switch 는 정수 · 문자열 · enum 으로 — {} 는 아니다", T().name(dt)));
        }
        pushScope(s);
        ++m_ctx.breakable;
        bool hasDefault = false;
        bool allReturn = true;
        for (usize i = 1; i < kids.size(); ++i) {
            const NodeId c = kids[i];
            const auto ck = ast().kids(c);
            const NodeId test = ck[0];
            if (test == kNoNode) {
                hasDefault = true;
            } else {
                const TypeId tt = expr(test, dt);
                if (!comparable(tt, dt)) {
                    err("S404", test,
                        std::format("case 의 타입 {} 이 switch 의 {} 와 맞지 않다", T().name(tt), T().name(dt)));
                }
            }
            Flow flow;
            for (usize k = 1; k < ck.size(); ++k) {
                if (ck[k] == kNoNode) {
                    continue;
                }
                const Flow f = statement(ck[k]);
                if (!flow.exits) {
                    flow = f;
                }
            }
            const bool empty = ck.size() == 1;
            const bool last = i + 1 == kids.size();
            if (!empty && !flow.exits && !last) {
                err("S420", c, "case 가 다음 case 로 떨어진다 — break · return 을 적는다 (빈 case 만 묶을 수 있다)");
            }
            if (!empty || last) {
                allReturn = allReturn && flow.returns;
            }
        }
        --m_ctx.breakable;
        popScope();
        return {false, hasDefault && allReturn};
    }

    void localVar(NodeId s, TypeId forOfType) {
        const Node& n = node(s);
        const std::string name(ast().str(s));
        const bool isConst = (n.flags & NodeFlag::Const) != 0;
        const NodeId typeNode = ast().kid(s, 0);
        const NodeId init = ast().kid(s, 1);
        TypeId t = TypeTable::kError;
        ConstValue value;
        if (forOfType != kNoExpect) {
            t = forOfType;
        } else {
            TypeId declared = kNoExpect;
            if (typeNode != kNoNode) {
                declared = resolveType(typeNode, false);
            }
            if (init == kNoNode) {
                if (!isConst) {
                    err("S414", s, std::format("'{}' 에 초기값을 준다 (let x: T = …)", name));
                }
                t = declared == kNoExpect ? TypeTable::kError : declared;
            } else {
                const TypeId it = expr(init, declared);
                if (declared != kNoExpect) {
                    assignTo(init, it, declared);
                    t = declared;
                } else if (T().isNullLiteral(it)) {
                    err("S414", init,
                        std::format("null 로 시작하는 '{}' 는 타입을 적는다 (let x: T | null = null)", name));
                } else if (it == TypeTable::kVoid) {
                    err("S422", init, "값이 없는 식 (void) 으로 변수를 만들 수 없다");
                } else {
                    t = it;
                }
                if (isConst) {
                    value = cval(init);
                    // i32 로 적은 상수는 i32 값으로 (coerce 가 바꿨다)
                }
            }
        }
        Symbol sy;
        sy.kind = SymbolKind::Local;
        sy.name = name;
        sy.type = t;
        sy.module = m_ctx.module;
        sy.decl = s;
        sy.mutableVar = !isConst && forOfType == kNoExpect;
        sy.maybeAssigned = sy.mutableVar && isAssignedName(name);
        if (forOfType != kNoExpect && !isConst) {
            sy.mutableVar = true;
            sy.maybeAssigned = isAssignedName(name);
        }
        sy.value = value;
        const SymbolId id = newSymbol(std::move(sy));
        m_ready[id] = true;
        declareLocal(s, name, id);
        sema(s) = {t, RefKind::Symbol, id};
    }

    // ---- 조건 · 좁히기 ---------------------------------------------------------------------------------------------
    Facts condition(NodeId n) {
        Facts f = logical(n);
        const TypeId t = sema(n).type;
        if (t != TypeTable::kBool && !T().isError(t)) {
            err("S408", n,
                std::format("조건은 boolean 이다 — {} 는 아니다 (x !== null · x !== 0 처럼 쓴다)", T().name(t)));
        }
        return f;
    }

    // 논리식을 검사하며 좁히기 사실을 낸다 (&& · || · ! · === null · !== null · 괄호). 그 밖은 expr
    Facts logical(NodeId n) {
        const Node& x = node(n);
        Facts f;
        if (x.kind == NodeKind::Paren) {
            f = logical(ast().kid(n, 0));
            set(n, sema(ast().kid(n, 0)).type);
            cval(n) = cval(ast().kid(n, 0));
            return f;
        }
        if (x.kind == NodeKind::Unary && x.op == Tok::Bang) {
            const NodeId a = ast().kid(n, 0);
            Facts inner = logical(a);
            requireBool(a);
            set(n, TypeTable::kBool);
            if (cval(a).kind == ConstValue::Kind::Bool) {
                ConstValue c;
                c.kind = ConstValue::Kind::Bool;
                c.boolean = !cval(a).boolean;
                cval(n) = c;
            }
            f.whenTrue = std::move(inner.whenFalse);
            f.whenFalse = std::move(inner.whenTrue);
            return f;
        }
        if (x.kind == NodeKind::Binary && (x.op == Tok::AmpAmp || x.op == Tok::PipePipe)) {
            const NodeId a = ast().kid(n, 0);
            const NodeId b = ast().kid(n, 1);
            const Facts fa = logical(a);
            requireBool(a);
            const usize mark = m_ctx.narrowed.size();
            applyFacts(x.op == Tok::AmpAmp ? fa.whenTrue : fa.whenFalse);
            const Facts fb = logical(b);
            requireBool(b);
            m_ctx.narrowed.resize(mark);
            set(n, TypeTable::kBool);
            if (cval(a).kind == ConstValue::Kind::Bool && cval(b).kind == ConstValue::Kind::Bool) {
                ConstValue c;
                c.kind = ConstValue::Kind::Bool;
                c.boolean =
                    x.op == Tok::AmpAmp ? (cval(a).boolean && cval(b).boolean) : (cval(a).boolean || cval(b).boolean);
                cval(n) = c;
            }
            if (x.op == Tok::AmpAmp) {
                f.whenTrue = fa.whenTrue;
                f.whenTrue.insert(f.whenTrue.end(), fb.whenTrue.begin(), fb.whenTrue.end());
            } else {
                f.whenFalse = fa.whenFalse;
                f.whenFalse.insert(f.whenFalse.end(), fb.whenFalse.begin(), fb.whenFalse.end());
            }
            return f;
        }
        expr(n, kNoExpect);
        // x !== null · null !== x · x === null
        if (x.kind == NodeKind::Binary && (x.op == Tok::NotEqEq || x.op == Tok::EqEqEq)) {
            NodeId a = ast().kid(n, 0);
            NodeId b = ast().kid(n, 1);
            if (node(a).kind == NodeKind::Null) {
                std::swap(a, b);
            }
            if (node(b).kind == NodeKind::Null && node(a).kind == NodeKind::Ident && sema(a).ref == RefKind::Symbol &&
                narrowable(sema(a).refIndex)) {
                (x.op == Tok::NotEqEq ? f.whenTrue : f.whenFalse).push_back(sema(a).refIndex);
            }
        }
        return f;
    }

    void requireBool(NodeId n) {
        const TypeId t = sema(n).type;
        if (t != TypeTable::kBool && !T().isError(t)) {
            err("S422", n,
                std::format("&& · || · ! 는 boolean 에만 — {} 는 아니다 (x !== null · x !== 0 처럼 쓴다)",
                            T().name(t)));
        }
    }

    // ---- 넣기 · 맞추기 --------------------------------------------------------------------------------------------
    // number 상수 (정수 · i32 범위) 를 i32 로 — 리터럴 · 상수식이 i32 자리에 들어갈 때
    bool coerceToI32(NodeId n) {
        ConstValue& c = cval(n);
        if (c.kind == ConstValue::Kind::Number && fitsI32(c.number) && sema(n).type == TypeTable::kNumber) {
            c = i32Const(static_cast<i32>(c.number));
            set(n, TypeTable::kI32);
            return true;
        }
        return false;
    }

    bool assignTo(NodeId at, TypeId src, TypeId dst) {
        if (T().assignable(src, dst)) {
            return true;
        }
        const TypeId dstInner = T().nonNull(dst);
        if (dstInner == TypeTable::kI32 && src == TypeTable::kNumber) {
            if (coerceToI32(at)) {
                return true;
            }
            const ConstValue& c = cval(at);
            if (c.kind == ConstValue::Kind::Number) {
                err("S409", at, std::format("{} 는 i32 가 아니다 (정수 · -2^31 ~ 2^31-1 만)", c.number));
            } else {
                err("S409", at, "number 를 i32 자리에 넣을 수 없다 — toI32(x) 로 바꾼다 (JS ToInt32)");
            }
            return false;
        }
        err("S404", at, std::format("타입이 맞지 않다 — {} 를 {} 자리에 넣을 수 없다", T().name(src), T().name(dst)));
        return false;
    }

    TypeId unify(TypeId a, TypeId b, bool& bad) {
        if (a == b) {
            return a;
        }
        if (T().isError(a) || T().isError(b)) {
            return TypeTable::kError;
        }
        if (T().isNullLiteral(a) || T().isNullLiteral(b)) {
            const TypeId lit = T().isNullLiteral(a) ? a : b;
            const TypeId other = T().isNullLiteral(a) ? b : a;
            if (T().isNullLiteral(other) ||
                (T().kind(other) == TypeKind::Nullable && T().isUndefinedFlavor(other) != T().isUndefinedFlavor(lit))) {
                bad = true; // null 과 undefined 를 섞는다
                return TypeTable::kError;
            }
            return T().isUndefinedFlavor(lit) ? T().optionalOf(other) : T().nullableOf(other);
        }
        if (T().isNumeric(a) && T().isNumeric(b)) {
            const bool ai = T().kind(a) != TypeKind::Number;
            const bool bi = T().kind(b) != TypeKind::Number;
            return ai && bi ? TypeTable::kI32 : TypeTable::kNumber;
        }
        if (T().kind(a) == TypeKind::Nullable || T().kind(b) == TypeKind::Nullable) {
            const bool ua = T().kind(a) == TypeKind::Nullable && T().isUndefinedFlavor(a);
            const bool ub = T().kind(b) == TypeKind::Nullable && T().isUndefinedFlavor(b);
            const bool na = T().kind(a) == TypeKind::Nullable && !ua;
            const bool nb = T().kind(b) == TypeKind::Nullable && !ub;
            if ((ua || ub) && (na || nb)) {
                bad = true;
                return TypeTable::kError;
            }
            const TypeId inner = unify(T().nonNull(a), T().nonNull(b), bad);
            return ua || ub ? T().optionalOf(inner) : T().nullableOf(inner);
        }
        if (T().assignable(a, b)) {
            return b;
        }
        if (T().assignable(b, a)) {
            return a;
        }
        bad = true;
        return TypeTable::kError;
    }

    bool comparable(TypeId a, TypeId b) {
        if (T().isError(a) || T().isError(b)) {
            return true;
        }
        if (T().isNumeric(a) && T().isNumeric(b)) {
            // 서로 다른 enum 은 비교하지 않는다 (TS 오류)
            return !(T().kind(a) == TypeKind::Enum && T().kind(b) == TypeKind::Enum && a != b);
        }
        return T().assignable(a, b) || T().assignable(b, a) ||
               (T().kind(a) == TypeKind::Nullable && T().assignable(b, T().nonNull(a))) ||
               (T().kind(b) == TypeKind::Nullable && T().assignable(a, T().nonNull(b)));
    }

    // ---- 식 --------------------------------------------------------------------------------------------------------
    TypeId expr(NodeId n, TypeId expected) {
        if (n == kNoNode) {
            return TypeTable::kError;
        }
        const Node& x = node(n);
        switch (x.kind) {
        case NodeKind::Number: {
            if (expected != kNoExpect && T().nonNull(expected) == TypeTable::kI32 && fitsI32(x.number)) {
                cval(n) = i32Const(static_cast<i32>(x.number));
                return set(n, TypeTable::kI32);
            }
            cval(n) = numberConst(x.number);
            return set(n, TypeTable::kNumber);
        }
        case NodeKind::String: {
            ConstValue c;
            c.kind = ConstValue::Kind::String;
            c.string = std::string(ast().str(n));
            cval(n) = std::move(c);
            return set(n, TypeTable::kString);
        }
        case NodeKind::Bool: {
            ConstValue c;
            c.kind = ConstValue::Kind::Bool;
            c.boolean = (x.flags & NodeFlag::True) != 0;
            cval(n) = c;
            return set(n, TypeTable::kBool);
        }
        case NodeKind::Null:
            return set(n, (x.flags & NodeFlag::Undefined) != 0 ? TypeTable::kUndefined : TypeTable::kNull);
        case NodeKind::Template: {
            for (const NodeId k : ast().kids(n)) {
                if (node(k).kind == NodeKind::String) {
                    continue;
                }
                const TypeId t = expr(k, kNoExpect);
                if (!isPrimitive(t)) {
                    err("S422", k,
                        std::format("템플릿에는 number · i32 · boolean · string · enum 만 — {} 는 아니다",
                                    T().name(t)));
                }
            }
            return set(n, TypeTable::kString);
        }
        case NodeKind::Ident:
            return identValue(n);
        case NodeKind::New:
            return set(n, newExpr(n, expected));
        case NodeKind::Arrow:
            err("S304", n,
                "화살표 함수는 내장 메서드의 콜백 인자로만 (xs.map(x => …)) — 그 밖은 최상위 function (함수 값 · "
                "클로저는 [계획])");
            return set(n, TypeTable::kError);
        case NodeKind::Paren: {
            const NodeId inner = ast().kid(n, 0);
            const NodeKind ik = inner == kNoNode ? NodeKind::Null : node(inner).kind;
            if (ik == NodeKind::Binary || ik == NodeKind::Unary || ik == NodeKind::Paren) {
                const Node& in = node(inner);
                if (in.op == Tok::AmpAmp || in.op == Tok::PipePipe || in.op == Tok::Bang) {
                    logical(n);
                    return sema(n).type;
                }
            }
            const TypeId t = expr(inner, expected);
            cval(n) = cval(inner);
            return set(n, t);
        }
        case NodeKind::AsConst: {
            const TypeId t = expr(ast().kid(n, 0), expected);
            cval(n) = cval(ast().kid(n, 0));
            return set(n, t);
        }
        case NodeKind::Unary:
            return unary(n, expected);
        case NodeKind::Binary:
            return binary(n, expected);
        case NodeKind::Assign:
            return assign(n);
        case NodeKind::Update: {
            const NodeId target = ast().kid(n, 0);
            const TypeId t = place(target);
            if (!T().isError(t) && T().kind(t) != TypeKind::I32 && T().kind(t) != TypeKind::Number) {
                err("S422", n, std::format("++ · -- 는 i32 · number 에만 — {} 는 아니다", T().name(t)));
            }
            return set(n, t);
        }
        case NodeKind::Conditional: {
            const usize mark = m_ctx.narrowed.size();
            const Facts f = condition(ast().kid(n, 0));
            applyFacts(f.whenTrue);
            const TypeId a = expr(ast().kid(n, 1), expected);
            m_ctx.narrowed.resize(mark);
            applyFacts(f.whenFalse);
            const TypeId b = expr(ast().kid(n, 2), expected);
            m_ctx.narrowed.resize(mark);
            bool bad = false;
            TypeId t = unify(a, b, bad);
            if (bad) {
                err("S404", n, std::format("? : 의 두 쪽 타입이 다르다 ({} · {})", T().name(a), T().name(b)));
                t = TypeTable::kError;
            }
            return set(n, t);
        }
        case NodeKind::Call:
            return call(n);
        case NodeKind::Member:
            return member(n);
        case NodeKind::Index: {
            const TypeId ot = expr(ast().kid(n, 0), kNoExpect);
            const NodeId idx = ast().kid(n, 1);
            const TypeId it = expr(idx, kNoExpect);
            if (!T().isError(it) && !T().isNumeric(it)) {
                err("S422", idx, std::format("첨자는 i32 · number — {} 는 아니다", T().name(it)));
            }
            if (T().kind(ot) == TypeKind::Array) {
                return set(n, T().info(ot).elem);
            }
            if (T().kind(ot) == TypeKind::Nullable) {
                err("S407", n,
                    std::format("{} 일 수 있다 ({}) — if (x !== {}) 로 좁힌다", nullWord(ot), T().name(ot),
                                nullWord(ot)));
            } else if (!T().isError(ot)) {
                err("S406", n,
                    std::format("{} 에는 [ ] 가 없다 (배열만 — 문자열 첨자는 [v0.3 뒤 검토])", T().name(ot)));
            }
            return set(n, TypeTable::kError);
        }
        case NodeKind::ArrayLit:
            return arrayLiteral(n, expected);
        case NodeKind::ObjectLit:
            return objectLiteral(n, expected);
        default:
            return set(n, TypeTable::kError); // 파서가 보고한 오류 마디 등
        }
    }

    bool isPrimitive(TypeId t) {
        const TypeKind k = T().kind(t);
        return k == TypeKind::Error || k == TypeKind::I32 || k == TypeKind::Number || k == TypeKind::Bool ||
               k == TypeKind::String || k == TypeKind::Enum;
    }

    TypeId identValue(NodeId n) {
        const std::string_view name = ast().str(n);
        bool reported = false;
        const SymbolId id = lookupValue(n, name, reported);
        if (id == kNoSymbol) {
            if (!reported) {
                unknownValue(n, name);
            }
            return set(n, TypeTable::kError);
        }
        sema(n).ref = RefKind::Symbol;
        sema(n).refIndex = id;
        const Symbol& s = sym(id);
        switch (s.kind) {
        case SymbolKind::Local:
        case SymbolKind::Param:
        case SymbolKind::ModuleConst: {
            cval(n) = s.value;
            if (isNarrowed(id)) {
                return set(n, T().nonNull(s.type));
            }
            return set(n, s.type);
        }
        case SymbolKind::Function:
            err("S411", n, std::format("함수 '{}' 는 값이 아니다 — 부르기만 한다 (함수 값 · 클로저 없음)", name));
            return set(n, TypeTable::kError);
        case SymbolKind::Enum:
            err("S411", n, std::format("enum '{}' 는 값이 아니다 — {}.멤버 로 쓴다", name, name));
            return set(n, TypeTable::kError);
        case SymbolKind::Type:
            err("S411", n, std::format("'{}' 는 타입이다 — 값으로 쓸 수 없다", name));
            return set(n, TypeTable::kError);
        case SymbolKind::Component:
            return set(n, s.type); // ComponentRef<T> (코드 생성 = LOADK)
        case SymbolKind::Builtin:
            if (s.builtin == Builtin::NaN || s.builtin == Builtin::Infinity) {
                cval(n) = s.value;
                return set(n, TypeTable::kNumber);
            }
            if (s.builtin == Builtin::None) {
                return set(n, TypeTable::kError); // 가져오지 못한 이름 — 이미 보고했다
            }
            if (s.builtin == Builtin::DefineState) {
                err("S425", n, std::format("'{}' 는 최상위 const 의 초기값으로만 쓴다 (export const Round = …)", name));
                return set(n, TypeTable::kError);
            }
            if (s.builtin == Builtin::DefineComponent || s.builtin == Builtin::FieldNamespace) {
                err("S425", n, std::format("'{}' 는 최상위 const 의 defineComponent({{ … }}) 안에서만 쓴다", name));
                return set(n, TypeTable::kError);
            }
            if (s.builtin == Builtin::DefineSystem) {
                err("S427", n, "defineSystem 은 export default defineSystem({ … }) 으로만 쓴다");
                return set(n, TypeTable::kError);
            }
            err("S411", n, std::format("'{}' 는 값이 아니다 — 부르거나 멤버를 쓴다", name));
            return set(n, TypeTable::kError);
        }
        return set(n, TypeTable::kError);
    }

    TypeId unary(NodeId n, TypeId expected) {
        const Node& x = node(n);
        const NodeId a = ast().kid(n, 0);
        if (x.op == Tok::Bang) {
            logical(n);
            return sema(n).type;
        }
        const TypeId t = expr(a, x.op == Tok::Tilde ? kNoExpect : expected);
        if (T().isError(t)) {
            return set(n, TypeTable::kError);
        }
        if (!T().isNumeric(t)) {
            err("S422", n, std::format("단항 {} 는 i32 · number 에만 — {} 는 아니다", tokName(x.op), T().name(t)));
            return set(n, TypeTable::kError);
        }
        const bool isInt = T().kind(t) != TypeKind::Number;
        const ConstValue& c = cval(a);
        if (x.op == Tok::Tilde) {
            if (c.has()) {
                cval(n) = i32Const(~(c.kind == ConstValue::Kind::I32 ? c.int32 : toInt32(c.number)));
            }
            return set(n, TypeTable::kI32);
        }
        // - · + : i32 는 감싼다 (-(-2^31) = -2^31 — ADR-0056 3)
        if (c.has()) {
            if (isInt) {
                cval(n) = i32Const(x.op == Tok::Minus ? wrapI32(-static_cast<i64>(c.int32)) : c.int32);
            } else {
                cval(n) = numberConst(x.op == Tok::Minus ? -c.number : c.number);
            }
        }
        return set(n, isInt ? TypeTable::kI32 : TypeTable::kNumber);
    }

    static i32 toInt32(f64 v) { return vm::toInt32(v); } // 실행과 같은 함수 (script/vm/Numbers)

    TypeId binary(NodeId n, TypeId expected) {
        const Node& x = node(n);
        const Tok op = x.op;
        if (op == Tok::AmpAmp || op == Tok::PipePipe) {
            logical(n);
            return sema(n).type;
        }
        const NodeId a = ast().kid(n, 0);
        const NodeId b = ast().kid(n, 1);
        if (op == Tok::QuestionQuestion) {
            const TypeId lt = expr(a, expected);
            if (T().isError(lt)) {
                expr(b, kNoExpect);
                return set(n, TypeTable::kError);
            }
            if (T().kind(lt) != TypeKind::Nullable) {
                err("S422", n, std::format("?? 의 왼쪽이 null 일 수 없다 ({})", T().name(lt)));
            }
            const TypeId inner = T().nonNull(lt);
            const TypeId rt = expr(b, inner);
            if (T().assignable(rt, inner) || (inner == TypeTable::kI32 && coerceToI32(b))) {
                return set(n, inner);
            }
            if (T().assignable(rt, lt)) {
                return set(n, lt);
            }
            err("S404", b, std::format("?? 의 오른쪽 {} 이 왼쪽 {} 와 맞지 않다", T().name(rt), T().name(lt)));
            return set(n, TypeTable::kError);
        }
        const bool arithmetic = op == Tok::Plus || op == Tok::Minus || op == Tok::Star || op == Tok::Percent;
        const TypeId pass = arithmetic && expected != kNoExpect && T().nonNull(expected) == TypeTable::kI32
                                ? TypeTable::kI32
                                : kNoExpect;
        TypeId lt = expr(a, pass);
        TypeId rt = expr(b, pass);
        if (T().isError(lt) || T().isError(rt)) {
            return set(n, op == Tok::EqEqEq || op == Tok::NotEqEq || op == Tok::Less || op == Tok::Greater ||
                                  op == Tok::LessEq || op == Tok::GreaterEq
                              ? TypeTable::kBool
                              : TypeTable::kError);
        }
        // i32 와 정수 상수를 섞으면 상수를 i32 로 (a + 1 은 i32)
        auto isIntLike = [&](TypeId t) { return T().kind(t) == TypeKind::I32 || T().kind(t) == TypeKind::Enum; };
        if (isIntLike(lt) && rt == TypeTable::kNumber && coerceToI32(b)) {
            rt = TypeTable::kI32;
        } else if (isIntLike(rt) && lt == TypeTable::kNumber && coerceToI32(a)) {
            lt = TypeTable::kI32;
        }
        const ConstValue& ca = cval(a);
        const ConstValue& cb = cval(b);
        const bool constant = ca.has() && cb.has();

        if (op == Tok::EqEqEq || op == Tok::NotEqEq || op == Tok::EqEq || op == Tok::NotEq) {
            if (!comparable(lt, rt)) {
                err("S422", n, std::format("{} 와 {} 는 비교할 수 없다", T().name(lt), T().name(rt)));
            }
            if (constant) {
                ConstValue c;
                c.kind = ConstValue::Kind::Bool;
                bool eq = false;
                if (ca.kind == ConstValue::Kind::String || cb.kind == ConstValue::Kind::String) {
                    eq = ca.kind == cb.kind && ca.string == cb.string;
                } else if (ca.kind == ConstValue::Kind::Bool || cb.kind == ConstValue::Kind::Bool) {
                    eq = ca.kind == cb.kind && ca.boolean == cb.boolean;
                } else {
                    eq = ca.asNumber() == cb.asNumber();
                }
                c.boolean = (op == Tok::EqEqEq || op == Tok::EqEq) ? eq : !eq;
                cval(n) = c;
            }
            return set(n, TypeTable::kBool);
        }
        if (op == Tok::Less || op == Tok::Greater || op == Tok::LessEq || op == Tok::GreaterEq) {
            const bool ok =
                (T().isNumeric(lt) && T().isNumeric(rt)) || (lt == TypeTable::kString && rt == TypeTable::kString);
            if (!ok) {
                err("S422", n,
                    std::format("{} 는 두 수 · 두 문자열에만 — {} · {}", tokName(op), T().name(lt), T().name(rt)));
            } else if (constant && ca.kind != ConstValue::Kind::String) {
                const f64 l = ca.asNumber();
                const f64 r = cb.asNumber();
                ConstValue c;
                c.kind = ConstValue::Kind::Bool;
                c.boolean = op == Tok::Less ? l < r : op == Tok::Greater ? l > r : op == Tok::LessEq ? l <= r : l >= r;
                cval(n) = c;
            }
            return set(n, TypeTable::kBool);
        }
        if (op == Tok::Plus && (lt == TypeTable::kString || rt == TypeTable::kString)) {
            if (!isPrimitive(lt) || !isPrimitive(rt)) {
                err("S422", n, std::format("문자열 + 는 기본 타입과만 — {} · {}", T().name(lt), T().name(rt)));
            } else if (constant && ca.kind == ConstValue::Kind::String && cb.kind == ConstValue::Kind::String) {
                ConstValue c;
                c.kind = ConstValue::Kind::String;
                c.string = ca.string + cb.string;
                cval(n) = std::move(c);
            }
            // 숫자 → 문자열은 상수로 접지 않는다 (JS 의 Number#toString 은 VM 이 — vm/Numbers)
            return set(n, TypeTable::kString);
        }
        if (!T().isNumeric(lt) || !T().isNumeric(rt)) {
            err("S422", n, std::format("{} 는 i32 · number 에만 — {} · {}", tokName(op), T().name(lt), T().name(rt)));
            return set(n, TypeTable::kError);
        }
        const bool bothInt = isIntLike(lt) && isIntLike(rt);
        const bool bitwise = op == Tok::Amp || op == Tok::Pipe || op == Tok::Caret || op == Tok::Shl || op == Tok::Shr;
        TypeId result = TypeTable::kNumber;
        if (bitwise || (arithmetic && bothInt)) {
            result = TypeTable::kI32;
        }
        if (constant && !foldArithmetic(n, op, ca, cb, result == TypeTable::kI32)) {
            return set(n, TypeTable::kError); // 보고했다 (i32 % 0)
        }
        return set(n, result);
    }

    // 상수 접기. 상수로 오류면 보고하고 false
    bool foldArithmetic(NodeId n, Tok op, const ConstValue& ca, const ConstValue& cb, bool intResult) {
        if (intResult) {
            const i32 l = ca.kind == ConstValue::Kind::I32 ? ca.int32 : toInt32(ca.number);
            const i32 r = cb.kind == ConstValue::Kind::I32 ? cb.int32 : toInt32(cb.number);
            i32 v = 0;
            switch (op) {
            case Tok::Plus:
                v = wrapI32(static_cast<i64>(l) + r);
                break;
            case Tok::Minus:
                v = wrapI32(static_cast<i64>(l) - r);
                break;
            case Tok::Star:
                v = wrapI32(static_cast<i64>(l) * r);
                break;
            case Tok::Percent:
                if (r == 0) {
                    err("S409", n, "i32 를 0 으로 나눈 나머지 (실행하면 트랩)");
                    return false;
                }
                v = r == -1 ? 0 : l % r;
                break;
            case Tok::Amp:
                v = l & r;
                break;
            case Tok::Pipe:
                v = l | r;
                break;
            case Tok::Caret:
                v = l ^ r;
                break;
            case Tok::Shl:
                v = static_cast<i32>(static_cast<u32>(l) << (static_cast<u32>(r) & 31u));
                break;
            case Tok::Shr:
                v = l >> (static_cast<u32>(r) & 31u);
                break;
            default:
                return true;
            }
            cval(n) = i32Const(v);
            return true;
        }
        const f64 l = ca.asNumber();
        const f64 r = cb.asNumber();
        f64 v = 0;
        switch (op) {
        case Tok::Plus:
            v = l + r;
            break;
        case Tok::Minus:
            v = l - r;
            break;
        case Tok::Star:
            v = l * r;
            break;
        case Tok::Slash:
            v = l / r;
            break;
        case Tok::Percent:
            v = std::fmod(l, r);
            break;
        case Tok::StarStar:
            v = vm::jsPow(l, r); // 실행과 같은 규칙 (pow(1, NaN) = NaN — C 의 pow 와 다르다)
            break;
        default:
            return true;
        }
        cval(n) = numberConst(v);
        return true;
    }

    // 대입할 자리의 타입 (이름 · 필드 · 원소). 대입할 수 없으면 보고하고 Error
    TypeId place(NodeId target) {
        const Node& t = node(target);
        if (t.kind == NodeKind::Ident) {
            const TypeId ty = expr(target, kNoExpect);
            if (sema(target).ref != RefKind::Symbol) {
                return ty;
            }
            const Symbol& s = sym(sema(target).refIndex);
            if (s.kind == SymbolKind::ModuleConst) {
                err("S410", target, std::format("최상위 const '{}' 에 대입할 수 없다", s.name));
                return TypeTable::kError;
            }
            if (!s.mutableVar) {
                err("S410", target, std::format("const '{}' 에 대입할 수 없다 — let 으로 선언한다", s.name));
                return TypeTable::kError;
            }
            return s.type; // 좁힌 타입이 아니라 선언 타입에 넣는다
        }
        if (t.kind == NodeKind::Member) {
            const TypeId ty = expr(target, kNoExpect);
            const NodeSema& ms = sema(target);
            if (ms.ref == RefKind::Field) {
                const TypeId ot = sema(ast().kid(target, 0)).type;
                if (T().kind(ot) == TypeKind::Struct && T().structOf(ot).fields[ms.refIndex].readonly) {
                    err("S410", target, std::format("readonly 필드 '{}' 에 대입할 수 없다", ast().str(target)));
                    return TypeTable::kError;
                }
                return ty;
            }
            if (!T().isError(ty)) {
                err("S410", target, std::format("'{}' 에는 대입할 수 없다 (읽기 전용)", ast().str(target)));
            }
            return TypeTable::kError;
        }
        if (t.kind == NodeKind::Index) {
            return expr(target, kNoExpect);
        }
        return TypeTable::kError;
    }

    TypeId assign(NodeId n) {
        const Node& x = node(n);
        const NodeId target = ast().kid(n, 0);
        const NodeId value = ast().kid(n, 1);
        const TypeId tt = place(target);
        if (x.op == Tok::Assign) {
            const TypeId vt = expr(value, T().isError(tt) ? kNoExpect : tt);
            if (!T().isError(tt)) {
                assignTo(value, vt, tt);
            }
            return set(n, TypeTable::kVoid);
        }
        // 복합 대입: a op= b 는 a = a op b 와 같은 타입 규칙
        const TypeId vt =
            expr(value, T().isError(tt) || T().nonNull(tt) != TypeTable::kI32 ? kNoExpect : TypeTable::kI32);
        if (T().isError(tt) || T().isError(vt)) {
            return set(n, TypeTable::kVoid);
        }
        const Tok op = x.op;
        if (op == Tok::AmpAmpAssign || op == Tok::PipePipeAssign) {
            if (tt != TypeTable::kBool || vt != TypeTable::kBool) {
                err("S422", n, "&&= · ||= 는 boolean 에만");
            }
            return set(n, TypeTable::kVoid);
        }
        if (op == Tok::QuestionQuestionAssign) {
            if (T().kind(tt) != TypeKind::Nullable) {
                err("S422", n, std::format("?\?= 의 왼쪽이 null 일 수 없다 ({})", T().name(tt)));
            } else if (!T().assignable(vt, tt) && !(T().nonNull(tt) == TypeTable::kI32 && coerceToI32(value))) {
                assignTo(value, vt, tt);
            }
            return set(n, TypeTable::kVoid);
        }
        if (op == Tok::PlusAssign && tt == TypeTable::kString) {
            if (!isPrimitive(vt)) {
                err("S422", n, std::format("문자열 += 는 기본 타입과만 — {}", T().name(vt)));
            }
            return set(n, TypeTable::kVoid);
        }
        if (!T().isNumeric(tt) || !T().isNumeric(vt) || T().kind(tt) == TypeKind::Enum) {
            err("S422", n, std::format("{} 는 i32 · number 에만 — {} · {}", tokName(op), T().name(tt), T().name(vt)));
            return set(n, TypeTable::kVoid);
        }
        const bool targetInt = tt == TypeTable::kI32;
        const bool valueInt = T().kind(vt) != TypeKind::Number || coerceToI32(value);
        const bool producesInt =
            op == Tok::AmpAssign || op == Tok::PipeAssign || op == Tok::CaretAssign || op == Tok::ShlAssign ||
            op == Tok::ShrAssign ||
            ((op == Tok::PlusAssign || op == Tok::MinusAssign || op == Tok::StarAssign || op == Tok::PercentAssign) &&
             valueInt);
        if (targetInt && !producesInt) {
            err("S409", n, std::format("i32 에 {} 의 결과 (number) 를 넣을 수 없다 — toI32(…) 로", tokName(op)));
        }
        return set(n, TypeTable::kVoid);
    }

    // 컴포넌트 Host 항목 (ctx.read · has · query · write — ADR-0060): 컴포넌트 인자가 T 를 정하고, 나머지 매개변수 ·
    // 결과의 T · T | null 이 그 값 구조체다
    TypeId componentHostCall(NodeId n, const api::HostFunction& h) {
        const auto kids = ast().kids(n);
        const usize argc = kids.size() - 1;
        if (argc != h.paramCount) {
            err("S405", n, std::format("{} 는 인자 {} 개 — {} 개를 넘겼다", h.id, h.paramCount, argc));
            argsLoose(n);
            return TypeTable::kError;
        }
        u8 ci = 0;
        while (h.params[ci] != api::AbiType::Component) {
            ++ci;
        }
        const NodeId refArg = kids[ci + 1];
        const TypeId rt = expr(refArg, kNoExpect);
        TypeId data = TypeTable::kError;
        if (!T().isError(rt)) {
            if (T().kind(rt) == TypeKind::Component) {
                data = T().info(rt).elem;
                // 월드 상태 (v0.10 RT-06-10, ADR-0139): defineState 의 것은 ctx.state · setState 로만, 그 둘은 상태만.
                // 엔진 컴포넌트 (v0.5 M2-T1 · T2): 쓰기는 접근 표가 허락한 것만, 클라이언트는 복제하는 것만 읽는다
                const u32 refIndex = T().info(rt).index;
                const bool isState = (refIndex & kEngineComponentFlag) == 0 && refIndex < P.components.size() &&
                                     P.components[refIndex].schema.state;
                if (api::isStateFunction(h) != isState) {
                    err("S404", refArg,
                        isState ? std::format("{} 에 월드 상태 (defineState) 를 넘겼다 — 상태는 ctx.state(…) · "
                                              "ctx.setState(…, 값) 으로 읽고 쓴다 (개체에 붙지 않는다)",
                                              h.id)
                                : std::format("{} 는 월드 상태 (defineState 의 const) 만 받는다 — 컴포넌트는 "
                                              "ctx.read · ctx.write 로",
                                              h.id));
                    data = TypeTable::kError;
                } else if (const u32 index = refIndex; (index & kEngineComponentFlag) != 0) {
                    const api::EngineComponentAccess& e = api::kEngineComponents[index & ~kEngineComponentFlag];
                    if (h.effect == api::HostEffect::Structural) {
                        // 붙이기 · 떼기 (v0.5 M2-T3) 는 스크립트 컴포넌트만 — 엔진 컴포넌트는 접근 표에 권한이 없다
                        err("S404", refArg,
                            std::format("엔진 컴포넌트 {} ({}) 는 붙이거나 떼지 않는다 — 스크립트 컴포넌트만 ([계획])",
                                        e.scriptName, e.id));
                        data = TypeTable::kError;
                    } else if (h.effect == api::HostEffect::Write && e.write != api::EngineWrite::Server) {
                        err("S404", refArg,
                            std::format("엔진 컴포넌트 {} ({}) 는 스크립트가 쓰지 않는다 — 엔진 관리 (접근 표)",
                                        e.scriptName, e.id));
                        data = TypeTable::kError;
                    } else if (h.domain == api::HostDomain::Client && e.read == api::EngineRead::Server) {
                        err("S404", refArg,
                            std::format("엔진 컴포넌트 {} ({}) 는 서버에서만 읽는다 (클라이언트에 복제하지 않는다)",
                                        e.scriptName, e.id));
                        data = TypeTable::kError;
                    }
                }
            } else {
                err("S404", refArg,
                    std::format("{} 의 {} 는 컴포넌트 참조 (defineComponent 의 const) 다 — {} 를 넘겼다", h.id,
                                h.paramNames[ci], T().name(rt)));
            }
        }
        for (u8 i = 0; i < h.paramCount; ++i) {
            if (i == ci) {
                continue;
            }
            const TypeId pt = h.params[i] == api::AbiType::ComponentData ? data : abiType(h.params[i]);
            const NodeId arg = kids[i + 1];
            const TypeId at = expr(arg, T().isError(pt) ? kNoExpect : pt);
            if (!T().isError(pt) && !T().isError(at)) {
                assignTo(arg, at, pt);
            }
        }
        switch (h.result) {
        case api::AbiType::ComponentDataOrNull:
            return T().isError(data) ? TypeTable::kError : T().nullableOf(data);
        case api::AbiType::ComponentData:
            return data;
        case api::AbiType::EntityList:
            return T().arrayOf(T().opaque(api::AbiType::Entity));
        default:
            return abiType(h.result);
        }
    }

    TypeId abiType(api::AbiType a) {
        switch (a) {
        case api::AbiType::Void:
            return TypeTable::kVoid;
        case api::AbiType::Bool:
            return TypeTable::kBool;
        case api::AbiType::I32:
            return TypeTable::kI32;
        case api::AbiType::Number:
            return TypeTable::kNumber;
        case api::AbiType::String:
            return TypeTable::kString;
        case api::AbiType::Entity:
        case api::AbiType::ServerContext:
        case api::AbiType::ClientContext:
            return T().opaque(a);
        case api::AbiType::Component: // 제네릭 — componentHostCall 이 푼다
        case api::AbiType::ComponentData:
        case api::AbiType::ComponentDataOrNull:
            return TypeTable::kError;
        case api::AbiType::EntityList:
            return T().arrayOf(T().opaque(api::AbiType::Entity));
        case api::AbiType::EntityOrNull:
            return T().nullableOf(T().opaque(api::AbiType::Entity));
        case api::AbiType::NumberList:
            return T().arrayOf(TypeTable::kNumber);
        }
        return TypeTable::kError;
    }

    // 인자 목록 검사 (호출 마디의 kids[1..])
    // 뒤의 optional 개는 빠져도 된다 (기본값은 코드 생성이 채운다)
    bool checkArgsOptional(NodeId callNode, std::span<const TypeId> params, usize optional, std::string_view what) {
        const auto kids = ast().kids(callNode);
        const usize argc = kids.size() - 1;
        const usize min = params.size() - optional;
        if (argc < min || argc > params.size()) {
            err("S405", callNode,
                min == params.size()
                    ? std::format("{} 는 인자 {} 개 — {} 개를 넘겼다", what, params.size(), argc)
                    : std::format("{} 는 인자 {} ~ {} 개 — {} 개를 넘겼다", what, min, params.size(), argc));
            argsLoose(callNode);
            return false;
        }
        bool ok = true;
        for (usize i = 0; i < argc; ++i) {
            const NodeId arg = kids[i + 1];
            const TypeId at = expr(arg, params[i]);
            ok = assignTo(arg, at, params[i]) && ok;
        }
        return ok;
    }

    // ---- 콜백 (v0.5 M8-T3 — ADR-0085 6) -------------------------------------------------------------------------
    // 콜백 인자 하나: 최상위 함수 이름 · 캡처 없는 화살표. lead = 앞 매개변수의 타입 (원소 · 누적 · 비교 짝),
    // allowIndex = 뒤에 첨자 (i32 · number) 하나를 더 받을 수 있다, resultHint = 화살표의 반환 타입 문맥 (없으면
    // kNoExpect — 추론). 매개변수는 실행 배치가 같아야 한다 (양쪽으로 넣을 수 있다 — i32 와 number 는 다르다). 함수
    // 번호 · 없으면 nullopt
    std::optional<u32> callbackArg(NodeId arg, std::span<const TypeId> lead, bool allowIndex, TypeId resultHint,
                                   std::string_view what) {
        const Node& a = node(arg);
        auto sameLayout = [&](TypeId x, TypeId y) {
            return T().isError(x) || T().isError(y) || (T().assignable(x, y) && T().assignable(y, x));
        };
        auto isIndexType = [&](TypeId t) {
            return T().isError(t) || T().kind(t) == TypeKind::I32 || T().kind(t) == TypeKind::Number;
        };
        auto checkParams = [&](NodeId at, std::span<const TypeId> params) {
            const usize maxN = lead.size() + (allowIndex ? 1u : 0u);
            if (params.size() < lead.size() || params.size() > maxN) {
                err("S405", at,
                    std::format("{} 의 콜백은 매개변수 {} 개{} — {} 개다", what, lead.size(),
                                allowIndex ? std::format(" (또는 첨자까지 {} 개)", maxN) : std::string(),
                                params.size()));
                return false;
            }
            for (usize i = 0; i < params.size(); ++i) {
                const bool ok = i < lead.size() ? sameLayout(params[i], lead[i]) : isIndexType(params[i]);
                if (!ok) {
                    err("S404", at,
                        std::format("{} 의 콜백 매개변수 {} 는 {} 여야 한다 — {} 다", what, i + 1,
                                    i < lead.size() ? T().name(lead[i]) : std::string("i32 · number (첨자)"),
                                    T().name(params[i])));
                    return false;
                }
            }
            return true;
        };
        if (a.kind == NodeKind::Ident) {
            bool reported = false;
            const SymbolId id = lookupValue(arg, ast().str(arg), reported);
            if (reported) {
                return std::nullopt;
            }
            if (id == kNoSymbol || sym(id).kind != SymbolKind::Function) {
                if (id == kNoSymbol) {
                    unknownValue(arg, ast().str(arg));
                } else {
                    err("S411", arg,
                        std::format("{} 의 콜백은 최상위 함수 이름이나 화살표 함수 — '{}' 는 함수가 아니다", what,
                                    ast().str(arg)));
                }
                return std::nullopt;
            }
            const u32 fi = sym(id).function;
            if (!P.functions[fi].resultDeclared && P.functions[fi].state == FunctionInfo::State::Pending) {
                ensureFunction(fi);
            }
            if (!P.functions[fi].resultDeclared && P.functions[fi].state == FunctionInfo::State::Checking) {
                err("S421", arg, std::format("'{}' 는 재귀 · 서로 부르는 함수다 — 반환 타입을 적는다", ast().str(arg)));
                return std::nullopt;
            }
            const std::vector<TypeId> params = P.functions[fi].params;
            if (!checkParams(arg, params)) {
                return std::nullopt;
            }
            sema(arg) = {TypeTable::kVoid, RefKind::Callback, fi};
            return fi;
        }
        if (a.kind != NodeKind::Arrow) {
            expr(arg, kNoExpect);
            err("S411", arg, std::format("{} 의 콜백은 최상위 함수 이름이나 화살표 함수 (함수 값은 [계획])", what));
            return std::nullopt;
        }
        // 화살표 — 숨은 최상위 함수 (몸은 바깥 이름을 캡처하지 않는다)
        const auto kids = ast().kids(arg);
        const usize paramCount = kids.size() - 2;
        FunctionInfo f;
        f.name = std::format("<화살표 {}:{}>", a.pos.line, a.pos.column);
        f.module = m_ctx.module;
        f.decl = arg;
        std::vector<TypeId> params;
        for (usize i = 0; i < paramCount; ++i) {
            const NodeId pn = kids[i];
            const std::string pname(ast().str(pn));
            TypeId pt = TypeTable::kError;
            if (ast().kid(pn, 0) != kNoNode) {
                pt = resolveType(ast().kid(pn, 0), false);
            } else if (i < lead.size()) {
                pt = lead[i];
            } else if (i == lead.size() && allowIndex) {
                pt = TypeTable::kNumber; // TS 의 첨자 number
            }
            for (const SymbolId s : f.paramSymbols) {
                if (sym(s).name == pname) {
                    err("S402", pn, std::format("매개변수 '{}' 가 두 번 있다", pname));
                }
            }
            Symbol s;
            s.kind = SymbolKind::Param;
            s.name = pname;
            s.type = pt;
            s.module = f.module;
            s.decl = pn;
            s.mutableVar = true;
            const SymbolId sid = newSymbol(std::move(s));
            m_ready[sid] = true;
            sema(pn) = {pt, RefKind::Symbol, sid};
            params.push_back(pt);
            f.paramSymbols.push_back(sid);
        }
        f.params = params;
        if (const NodeId ret = kids[paramCount]; ret != kNoNode) {
            f.result = resolveType(ret, true);
            f.resultDeclared = true;
        } else if (resultHint != kNoExpect) {
            f.result = resultHint; // 문맥의 반환 타입 (find 의 boolean · reduce 의 누적)
            f.resultDeclared = true;
        }
        P.functions.push_back(std::move(f));
        const u32 fi = static_cast<u32>(P.functions.size() - 1);
        sema(arg) = {TypeTable::kVoid, RefKind::Callback, fi};
        const bool paramsOk = checkParams(arg, params);
        arrowBody(fi);
        return paramsOk ? std::optional<u32>(fi) : std::nullopt;
    }

    // 화살표 몸 — ensureFunction 과 같지만 몸이 식일 수 있고, 바깥 함수의 지역 이름을 잡지 않는다 (m_arrowOuter)
    void arrowBody(u32 fi) {
        P.functions[fi].state = FunctionInfo::State::Checking;
        FnCtx saved = std::move(m_ctx);
        m_arrowOuter.push_back(&saved);
        m_ctx = FnCtx{};
        m_ctx.module = P.functions[fi].module;
        m_ctx.function = static_cast<i32>(fi);
        m_ctx.inferring = !P.functions[fi].resultDeclared;
        m_ctx.result = P.functions[fi].resultDeclared ? P.functions[fi].result : TypeTable::kVoid;
        const NodeId decl = P.functions[fi].decl;
        const NodeId body = ast().kids(decl).back();
        collectAssigned(body);
        Scope fnScope;
        for (const SymbolId p : P.functions[fi].paramSymbols) {
            Symbol& s = sym(p);
            s.maybeAssigned = isAssignedName(s.name);
            fnScope.names.push_back({s.name, p});
        }
        m_ctx.scopes.push_back(std::move(fnScope));
        Flow flow;
        if (node(body).kind == NodeKind::Block) {
            flow = blockStatements(body, /*newScope=*/false);
        } else {
            // 식 몸 = return 식 (void 식이면 void 함수)
            const TypeId want = m_ctx.inferring ? kNoExpect : m_ctx.result;
            const TypeId t = expr(body, want);
            if (m_ctx.inferring) {
                m_ctx.returns.push_back(T().isNullLiteral(t) ? TypeTable::kError : t);
                if (T().isNullLiteral(t)) {
                    err("S414", body, "null 을 돌려주는 화살표는 반환 타입을 적는다 ((x): T | null => …)");
                }
            } else if (m_ctx.result != TypeTable::kVoid) {
                assignTo(body, t, m_ctx.result);
            }
            flow.returns = true;
        }
        if (m_ctx.inferring) {
            TypeId r = TypeTable::kVoid;
            bool bad = false;
            for (usize i = 0; i < m_ctx.returns.size(); ++i) {
                r = i == 0 ? m_ctx.returns[0] : unify(r, m_ctx.returns[i], bad);
            }
            if (bad) {
                err("S412", decl, "화살표의 return 타입이 서로 다르다 — 반환 타입을 적는다");
                r = TypeTable::kError;
            }
            P.functions[fi].result = r;
        }
        const TypeId result = P.functions[fi].result;
        if (result != TypeTable::kVoid && !T().isError(result) && !flow.returns) {
            err("S412", decl, std::format("화살표가 모든 길에서 값을 돌려주지 않는다 ({})", T().name(result)));
        }
        P.functions[fi].state = FunctionInfo::State::Done;
        m_ctx = std::move(saved);
        m_arrowOuter.pop_back();
    }

    // ---- 알고리즘 · 수학 · vec2 (v0.5 M8-T6 — 19 25.5) ---------------------------------------------------------
    TypeId sdkFunctionCall(NodeId n, NodeId callee, IntrinsicId id, std::string_view name) {
        sema(callee).ref = RefKind::Intrinsic;
        sema(callee).refIndex = static_cast<u32>(id);
        const auto kids = ast().kids(n);
        const usize argc = kids.size() - 1;
        const Intrinsic& k = intrinsic(id);
        if (isValueIntrinsic(static_cast<u16>(id))) {
            // 수학 — 모두 number (clamp 는 셋 다 i32 · 정수 상수면 i32 판)
            if (argc != k.argc) {
                err("S405", n, std::format("{} 는 인자 {} 개 — {} 개를 넘겼다", name, k.argc, argc));
                argsLoose(n);
                return TypeTable::kError;
            }
            bool allInt = true;
            for (usize i = 1; i < kids.size(); ++i) {
                const TypeId t = expr(kids[i], kNoExpect);
                if (!T().isError(t) && !T().isNumeric(t)) {
                    err("S404", kids[i], std::format("{} 의 인자는 i32 · number — {} 는 아니다", name, T().name(t)));
                }
                allInt = allInt && (T().kind(t) == TypeKind::I32 || T().kind(t) == TypeKind::Enum ||
                                    (cval(kids[i]).kind == ConstValue::Kind::Number && fitsI32(cval(kids[i]).number)));
            }
            if (id == IntrinsicId::MathClamp && allInt) {
                bool anyInt = false;
                for (usize i = 1; i < kids.size(); ++i) {
                    anyInt = anyInt || T().kind(sema(kids[i]).type) != TypeKind::Number;
                }
                if (anyInt) {
                    for (usize i = 1; i < kids.size(); ++i) {
                        coerceToI32(kids[i]);
                    }
                    sema(callee).refIndex = static_cast<u32>(IntrinsicId::MathClampI);
                    return TypeTable::kI32;
                }
            }
            return id == IntrinsicId::MathApproximately ? TypeTable::kBool : TypeTable::kNumber;
        }
        if (argc != k.argc) {
            err("S405", n, std::format("{} 는 인자 {} 개 — {} 개를 넘겼다", name, k.argc, argc));
            argsLoose(n);
            return TypeTable::kError;
        }
        const TypeId at = expr(kids[1], kNoExpect);
        if (T().isError(at)) {
            argsLoose(n);
            return TypeTable::kError;
        }
        if (T().kind(at) != TypeKind::Array) {
            err("S404", kids[1], std::format("{} 의 첫 인자는 배열 — {} 는 아니다", name, T().name(at)));
            for (usize i = 2; i < kids.size(); ++i) {
                expr(kids[i], kNoExpect);
            }
            return TypeTable::kError;
        }
        const TypeId elem = T().info(at).elem;
        const TypeKind ek = T().kind(elem);
        const bool numeric = ek == TypeKind::I32 || ek == TypeKind::Number || ek == TypeKind::Enum;
        auto need = [&](bool ok, std::string_view what) {
            if (!ok) {
                err("S404", kids[1], std::format("{} 는 {} 배열에만 — {} 는 아니다", name, what, T().name(at)));
            }
            return ok;
        };
        switch (id) {
        case IntrinsicId::AlgoSortNumbers:
            return need(numeric, "number · i32") ? at : TypeTable::kError;
        case IntrinsicId::AlgoBinarySearch:
        case IntrinsicId::AlgoLowerBound:
        case IntrinsicId::AlgoUpperBound: {
            if (!need(numeric || ek == TypeKind::String, "number · i32 · string")) {
                expr(kids[2], kNoExpect);
                return TypeTable::kError;
            }
            const TypeId xt = expr(kids[2], elem);
            assignTo(kids[2], xt, elem);
            return TypeTable::kI32;
        }
        case IntrinsicId::AlgoSum:
        case IntrinsicId::AlgoAverage:
            return need(numeric, "number · i32") ? TypeTable::kNumber : TypeTable::kError;
        case IntrinsicId::AlgoMinOf:
        case IntrinsicId::AlgoMaxOf:
            return need(numeric, "number · i32") ? T().optionalOf(elem) : TypeTable::kError;
        case IntrinsicId::AlgoPrefixSum:
            return need(numeric, "number · i32") ? T().arrayOf(TypeTable::kNumber) : TypeTable::kError;
        case IntrinsicId::AlgoUnique:
            return need(T().isKeyType(elem), "number · i32 · string · boolean · enum") ? at : TypeTable::kError;
        case IntrinsicId::AlgoRotate:
        case IntrinsicId::AlgoShuffle: {
            const TypeId kt = expr(kids[2], TypeTable::kI32);
            assignTo(kids[2], kt, TypeTable::kI32);
            return at;
        }
        case IntrinsicId::AlgoCountIf:
        case IntrinsicId::AlgoPartition: {
            const TypeId lead[] = {elem};
            const std::optional<u32> fi = callbackArg(kids[2], lead, true, TypeTable::kBool, name);
            if (fi && P.functions[*fi].result != TypeTable::kBool && !T().isError(P.functions[*fi].result)) {
                err("S404", kids[2], std::format("{} 의 콜백은 boolean 을 돌려준다", name));
            }
            return TypeTable::kI32;
        }
        default:
            return TypeTable::kError;
        }
    }

    TypeId vec2Call(NodeId n, NodeId callee, std::string_view member) {
        static constexpr std::pair<std::string_view, IntrinsicId> kVec[] = {
            {"add", IntrinsicId::V2Add},
            {"sub", IntrinsicId::V2Sub},
            {"mul", IntrinsicId::V2Mul},
            {"div", IntrinsicId::V2Div},
            {"dot", IntrinsicId::V2Dot},
            {"cross", IntrinsicId::V2Cross},
            {"length", IntrinsicId::V2Length},
            {"lengthSq", IntrinsicId::V2LengthSq},
            {"distance", IntrinsicId::V2Distance},
            {"distanceSq", IntrinsicId::V2DistanceSq},
            {"normalize", IntrinsicId::V2Normalize},
            {"lerp", IntrinsicId::V2Lerp},
            {"angle", IntrinsicId::V2Angle},
            {"rotate", IntrinsicId::V2Rotate},
            {"reflect", IntrinsicId::V2Reflect},
        };
        for (const auto& [fname, id] : kVec) {
            if (fname != member) {
                continue;
            }
            sema(callee).ref = RefKind::Intrinsic;
            sema(callee).refIndex = static_cast<u32>(id);
            const Intrinsic& k = intrinsic(id);
            std::vector<TypeId> params;
            for (u32 i = 0; i < k.argc; ++i) {
                params.push_back(k.params[i] == IntrinsicPat::Vec2 ? m_vec2 : TypeTable::kNumber);
            }
            checkArgs(n, params, std::format("vec2.{}", member));
            return k.result == IntrinsicPat::Vec2 ? m_vec2 : TypeTable::kNumber;
        }
        err("S406", callee, std::format("vec2.{} 는 없다", member));
        argsLoose(n);
        return TypeTable::kError;
    }

    // ---- "sandbox" 컬렉션 (v0.5 M8-T5 — 19 25.4) ------------------------------------------------------------------
    static u32 collKindOf(Builtin b) {
        return static_cast<u32>(b) - static_cast<u32>(Builtin::CollStack) + static_cast<u32>(CollKind::Stack);
    }
    // 컬렉션 타입: Stack · Queue · Deque · PriorityQueue 는 타입 인자 하나, MinHeap · MaxHeap (number) · BitSet 은 없다
    TypeId collType(NodeId at, Builtin b, std::span<const NodeId> args) {
        const u32 kind = collKindOf(b);
        const std::string_view name = ast().str(at);
        if (kind >= static_cast<u32>(CollKind::MinHeap)) {
            if (!args.empty()) {
                err("S417", at, std::format("{} 는 타입 인자가 없다", name));
                return TypeTable::kError;
            }
            // 원소: BitSet = boolean, Graph = i32 (노드 번호), 힙 = number
            const TypeId elem = kind == static_cast<u32>(CollKind::BitSet)  ? TypeTable::kBool
                                : kind == static_cast<u32>(CollKind::Graph) ? TypeTable::kI32
                                                                            : TypeTable::kNumber;
            return T().collOf(kind, elem);
        }
        if (args.size() != 1) {
            err("S417", at, std::format("{} 는 타입 인자 하나 ({}<T>)", name, name));
            return TypeTable::kError;
        }
        const TypeId elem = resolveType(args[0], false);
        if (T().isNullLiteral(elem) || elem == TypeTable::kVoid) {
            err("S414", args[0], std::format("{} 의 원소 타입이 null · undefined · void 만이다", name));
            return TypeTable::kError;
        }
        return T().collOf(kind, elem);
    }

    // new Stack<T>() · new BitSet(n) … — 이름은 "sandbox" 에서 가져온 것
    std::optional<TypeId> newColl(NodeId n, TypeId expected) {
        const std::string_view name = ast().str(n);
        bool reported = false;
        const SymbolId id = lookupValue(n, name, reported);
        if (reported) {
            return TypeTable::kError;
        }
        if (id == kNoSymbol) {
            if (findEntry(m_sdkValues, name) != nullptr) {
                unknownValue(n, name); // "sandbox" 에서 가져오지 않았다 — import 를 안내한다
                return TypeTable::kError;
            }
            return std::nullopt;
        }
        const Builtin b = sym(id).builtin;
        if (sym(id).kind != SymbolKind::Builtin || b < Builtin::CollStack || b > Builtin::CollGraph) {
            return std::nullopt;
        }
        const auto kids = ast().kids(n);
        const usize typeArgs = static_cast<usize>(node(n).number);
        const usize argc = kids.size() - typeArgs;
        const u32 kind = collKindOf(b);
        TypeId t = TypeTable::kError;
        if (typeArgs > 0 || kind >= static_cast<u32>(CollKind::MinHeap)) {
            t = collType(n, b, kids.subspan(0, typeArgs));
        } else if (expected != kNoExpect && T().kind(T().nonNull(expected)) == TypeKind::Coll &&
                   T().info(T().nonNull(expected)).index == kind) {
            t = T().nonNull(expected);
        } else {
            err("S414", n,
                std::format("{} 의 타입을 적는다 — new {}<T>() 나 const x: {}<T> = new {}()", name, name, name, name));
            t = TypeTable::kError;
        }
        sema(n).ref = RefKind::Intrinsic;
        if (kind == static_cast<u32>(CollKind::Graph)) {
            sema(n).refIndex = static_cast<u32>(IntrinsicId::GraphNew);
            if (argc != 2) {
                err("S405", n, "new Graph(노드 수, 방향 있음) — 인자 둘");
                for (usize i = typeArgs; i < kids.size(); ++i) {
                    expr(kids[i], kNoExpect);
                }
                return TypeTable::kError;
            }
            const TypeId nt = expr(kids[typeArgs], TypeTable::kI32);
            assignTo(kids[typeArgs], nt, TypeTable::kI32);
            const TypeId dt = expr(kids[typeArgs + 1], TypeTable::kBool);
            assignTo(kids[typeArgs + 1], dt, TypeTable::kBool);
            return t;
        }
        if (kind == static_cast<u32>(CollKind::BitSet)) {
            sema(n).refIndex = static_cast<u32>(IntrinsicId::BitSetNew);
            if (argc != 1) {
                err("S405", n, "new BitSet(크기) — 크기 하나");
                return TypeTable::kError;
            }
            const TypeId at = expr(kids[typeArgs], TypeTable::kI32);
            assignTo(kids[typeArgs], at, TypeTable::kI32);
            return t;
        }
        sema(n).refIndex = static_cast<u32>(IntrinsicId::CollNew);
        if (argc != 0) {
            err("S405", n, std::format("new {}() 는 인자가 없다", name));
            for (usize i = typeArgs; i < kids.size(); ++i) {
                expr(kids[i], kNoExpect);
            }
            return TypeTable::kError;
        }
        return t;
    }

    // 컬렉션 메서드 (모르면 nullopt — S406)
    std::optional<TypeId> collMethod(NodeId n, NodeId callee, TypeId ct, std::string_view member) {
        const auto kind = static_cast<CollKind>(T().info(ct).index);
        const TypeId elem = T().info(ct).elem;
        auto method = [&](IntrinsicId id, std::initializer_list<TypeId> params, TypeId result) -> TypeId {
            sema(callee).ref = RefKind::Intrinsic;
            sema(callee).refIndex = static_cast<u32>(id);
            const std::vector<TypeId> ps(params);
            checkArgs(n, ps, member);
            return result;
        };
        // 원소 | undefined 결과 — 원소가 T | null 이면 null 과 undefined 를 섞는다
        auto opt = [&](IntrinsicId id) -> TypeId {
            if (T().kind(elem) == TypeKind::Nullable) {
                err("S404", n,
                    std::format("{} 의 {} 은 없다 — T | null 원소는 결과가 null 과 undefined 를 섞는다", T().name(ct),
                                member));
                argsLoose(n);
                return TypeTable::kError;
            }
            return method(id, {}, T().optionalOf(elem));
        };
        const bool bits = kind == CollKind::BitSet;
        if (member == "clear" && !bits && kind != CollKind::Graph) {
            return method(IntrinsicId::CollClear, {}, TypeTable::kVoid);
        }
        switch (kind) {
        case CollKind::Stack:
            if (member == "push") {
                return method(IntrinsicId::SeqPushBack, {elem}, TypeTable::kVoid);
            }
            if (member == "pop") {
                return opt(IntrinsicId::SeqPopBack);
            }
            if (member == "peek") {
                return opt(IntrinsicId::SeqPeekBack);
            }
            break;
        case CollKind::Queue:
            if (member == "enqueue") {
                return method(IntrinsicId::SeqPushBack, {elem}, TypeTable::kVoid);
            }
            if (member == "dequeue") {
                return opt(IntrinsicId::SeqPopFront);
            }
            if (member == "peek") {
                return opt(IntrinsicId::SeqPeekFront);
            }
            break;
        case CollKind::Deque:
            if (member == "pushBack" || member == "pushFront") {
                return method(member == "pushBack" ? IntrinsicId::SeqPushBack : IntrinsicId::SeqPushFront, {elem},
                              TypeTable::kVoid);
            }
            if (member == "popBack" || member == "popFront" || member == "peekBack" || member == "peekFront") {
                return opt(member == "popBack"    ? IntrinsicId::SeqPopBack
                           : member == "popFront" ? IntrinsicId::SeqPopFront
                           : member == "peekBack" ? IntrinsicId::SeqPeekBack
                                                  : IntrinsicId::SeqPeekFront);
            }
            break;
        case CollKind::PriorityQueue:
            if (member == "push") {
                return method(IntrinsicId::PqPush, {elem, TypeTable::kNumber}, TypeTable::kBool);
            }
            if (member == "pop") {
                return opt(IntrinsicId::PqPop);
            }
            if (member == "peek") {
                return opt(IntrinsicId::PqPeek);
            }
            if (member == "peekPriority") {
                return method(IntrinsicId::PqPeekPriority, {}, T().optionalOf(TypeTable::kNumber));
            }
            break;
        case CollKind::MinHeap:
        case CollKind::MaxHeap:
            if (member == "insert") {
                return method(IntrinsicId::HeapInsert, {TypeTable::kNumber}, TypeTable::kVoid);
            }
            if (member == (kind == CollKind::MinHeap ? "extractMin" : "extractMax")) {
                return opt(IntrinsicId::HeapExtract);
            }
            if (member == "peek") {
                return opt(IntrinsicId::HeapPeek);
            }
            break;
        case CollKind::Graph: {
            // v0.5 M8-T7 — 노드 = 0 … n-1 (i32), 결과 배열은 새 배열, 경로 · 위상 정렬은 없으면 undefined
            const TypeId ints = T().arrayOf(TypeTable::kI32);
            const TypeId i = TypeTable::kI32;
            if (member == "addEdge") {
                sema(callee).ref = RefKind::Intrinsic;
                sema(callee).refIndex = static_cast<u32>(IntrinsicId::GraphAddEdge);
                const TypeId ps[] = {i, i, TypeTable::kNumber};
                checkArgsOptional(n, ps, 1, "addEdge");
                return TypeTable::kBool;
            }
            if (member == "neighbors" || member == "bfs" || member == "dfs") {
                return method(member == "neighbors" ? IntrinsicId::GraphNeighbors
                              : member == "bfs"     ? IntrinsicId::GraphBfs
                                                    : IntrinsicId::GraphDfs,
                              {i}, ints);
            }
            if (member == "dijkstra") {
                return method(IntrinsicId::GraphDijkstra, {i}, T().arrayOf(TypeTable::kNumber));
            }
            if (member == "pathTo") {
                return method(IntrinsicId::GraphPathTo, {i, i}, T().optionalOf(ints));
            }
            if (member == "astar") {
                const TypeId nums = T().arrayOf(TypeTable::kNumber);
                return method(IntrinsicId::GraphAstar, {i, i, nums, nums}, T().optionalOf(ints));
            }
            if (member == "topoSort") {
                return method(IntrinsicId::GraphTopoSort, {}, T().optionalOf(ints));
            }
            if (member == "components") {
                return method(IntrinsicId::GraphComponents, {}, ints);
            }
            break;
        }
        case CollKind::BitSet:
            if (member == "set" || member == "clear" || member == "test") {
                return method(member == "set"     ? IntrinsicId::BitSetSet
                              : member == "clear" ? IntrinsicId::BitSetClear
                                                  : IntrinsicId::BitSetTest,
                              {TypeTable::kI32}, member == "test" ? TypeTable::kBool : TypeTable::kVoid);
            }
            if (member == "count") {
                return method(IntrinsicId::BitSetCount, {}, TypeTable::kI32);
            }
            break;
        }
        return std::nullopt;
    }

    // ---- Map · Set (v0.5 M8-T4 — 19 25.3) ---------------------------------------------------------------------
    // new Map<K, V>() · new Set<T>() · new Set(xs) — 타입 인자는 적거나 선언의 타입 (expected) 에서
    TypeId newExpr(NodeId n, TypeId expected) {
        const std::string_view name = ast().str(n);
        const auto kids = ast().kids(n);
        const usize typeArgs = static_cast<usize>(node(n).number);
        const usize argc = kids.size() - typeArgs;
        if (name != "Map" && name != "Set") {
            if (const std::optional<TypeId> c = newColl(n, expected)) {
                return *c;
            }
            err("S315", n,
                std::format(
                    "new 는 내장 컬렉션 (Map · Set · \"sandbox\" 의 Stack · Queue …) 에만 — {} 는 아니다 (사용자 "
                    "class 는 S301)",
                    name));
            for (usize i = typeArgs; i < kids.size(); ++i) {
                expr(kids[i], kNoExpect);
            }
            return TypeTable::kError;
        }
        const bool isMap = name == "Map";
        TypeId t = kNoExpect;
        if (typeArgs > 0) {
            if (typeArgs != (isMap ? 2u : 1u)) {
                err("S417", n,
                    isMap ? "Map 은 타입 인자 둘 (new Map<K, V>())" : "Set 은 타입 인자 하나 (new Set<T>())");
                return TypeTable::kError;
            }
            const TypeId key = resolveType(kids[0], false);
            if (!T().isKeyType(key)) {
                err("S404", kids[0],
                    std::format("{} 의 키는 i32 · number · string · boolean · enum — {} 는 아니다", name,
                                T().name(key)));
                return TypeTable::kError;
            }
            t = isMap ? T().mapOf(key, resolveType(kids[1], false)) : T().setOf(key);
        } else if (expected != kNoExpect &&
                   T().kind(T().nonNull(expected)) == (isMap ? TypeKind::Map : TypeKind::Set)) {
            t = T().nonNull(expected);
        }
        if (isMap) {
            sema(n).ref = RefKind::Intrinsic;
            sema(n).refIndex = static_cast<u32>(IntrinsicId::MapNew);
            if (argc > 0) {
                err("S405", n, "new Map 의 [k, v] 쌍 배열은 [계획] (튜플) — 빈 Map 에 set 한다");
                for (usize i = typeArgs; i < kids.size(); ++i) {
                    expr(kids[i], kNoExpect);
                }
                return TypeTable::kError;
            }
        } else {
            sema(n).ref = RefKind::Intrinsic;
            sema(n).refIndex = static_cast<u32>(argc == 0 ? IntrinsicId::SetNew : IntrinsicId::SetFromArray);
            if (argc > 1) {
                err("S405", n, "new Set 은 배열 하나까지");
                return TypeTable::kError;
            }
            if (argc == 1) {
                const NodeId arg = kids[typeArgs];
                const TypeId want = t == kNoExpect ? kNoExpect : T().arrayOf(T().info(t).elem);
                const TypeId at = expr(arg, want);
                if (t == kNoExpect && T().kind(at) == TypeKind::Array && T().isKeyType(T().info(at).elem)) {
                    t = T().setOf(T().info(at).elem);
                } else if (t != kNoExpect) {
                    assignTo(arg, at, T().arrayOf(T().info(t).elem));
                } else if (!T().isError(at)) {
                    err("S404", arg,
                        std::format("new Set(xs) 의 xs 는 키 타입 (i32 · number · string · boolean · enum) 의 배열 — "
                                    "{} 는 아니다",
                                    T().name(at)));
                    return TypeTable::kError;
                }
            }
        }
        if (t == kNoExpect) {
            err("S414", n,
                std::format("{} 의 타입을 적는다 — new {}<…>() 나 const x: {}<…> = new {}()", name, name, name, name));
            return TypeTable::kError;
        }
        return t;
    }

    // Map · Set 메서드 (이름을 모르면 nullopt — 부르는 쪽이 S406)
    std::optional<TypeId> collectionMethod(NodeId n, NodeId callee, TypeId ct, std::string_view member) {
        const bool isMap = T().kind(ct) == TypeKind::Map;
        const TypeId key = T().info(ct).elem;
        const TypeId value = isMap ? static_cast<TypeId>(T().info(ct).index) : TypeTable::kError;
        auto method = [&](IntrinsicId id, std::initializer_list<TypeId> params, TypeId result) -> TypeId {
            sema(callee).ref = RefKind::Intrinsic;
            sema(callee).refIndex = static_cast<u32>(id);
            const std::vector<TypeId> ps(params);
            checkArgs(n, ps, member);
            return result;
        };
        if (member == "has") {
            return method(isMap ? IntrinsicId::MapHas : IntrinsicId::SetHas, {key}, TypeTable::kBool);
        }
        if (member == "delete") {
            return method(isMap ? IntrinsicId::MapDelete : IntrinsicId::SetDelete, {key}, TypeTable::kBool);
        }
        if (member == "clear") {
            return method(isMap ? IntrinsicId::MapClear : IntrinsicId::SetClear, {}, TypeTable::kVoid);
        }
        if (isMap && member == "set") {
            return method(IntrinsicId::MapSet, {key, value}, ct);
        }
        if (isMap && member == "get") {
            if (T().kind(value) == TypeKind::Nullable) {
                err("S404", n,
                    std::format("{} 의 get 은 없다 — T | null 값은 결과가 null 과 undefined 를 섞는다 (has 뒤에 값 "
                                "타입을 T 로 두거나 Map<K, T> 를 쓴다)",
                                T().name(ct)));
                argsLoose(n);
                return TypeTable::kError;
            }
            return method(IntrinsicId::MapGet, {key}, T().optionalOf(value));
        }
        if (!isMap && member == "add") {
            return method(IntrinsicId::SetAdd, {key}, ct);
        }
        if (member == "keys" || member == "values" || member == "entries") {
            err("S404", n,
                std::format("{}() 는 for-of 와 Array.from(…) 에서만 (반복자 값은 [계획]){}", member,
                            member == "entries" ? " — entries 는 튜플이 필요하다 [계획]" : ""));
            argsLoose(n);
            return TypeTable::kError;
        }
        if (member == "forEach") {
            err("S406", n, std::format("{} 의 forEach 는 [계획] — for (const k of m.keys()) 를 쓴다", T().name(ct)));
            argsLoose(n);
            return TypeTable::kError;
        }
        return std::nullopt;
    }

    // for-of · Array.from 의 반복 대상: Set · m.keys() · m.values() · s.values() · s.keys() → (원소 타입, 1 키 · 2 값).
    // 아니면 nullopt (그 식은 아직 검사하지 않았다)
    std::optional<std::pair<TypeId, u32>> collectionIter(NodeId iter) {
        const Node& x = node(iter);
        if (x.kind == NodeKind::Call && ast().kids(iter).size() == 1 &&
            node(ast().kid(iter, 0)).kind == NodeKind::Member) {
            const NodeId callee = ast().kid(iter, 0);
            const std::string_view m = ast().str(callee);
            if (m == "keys" || m == "values") {
                const TypeId ct = expr(ast().kid(callee, 0), kNoExpect);
                if (T().kind(ct) == TypeKind::Map || T().kind(ct) == TypeKind::Set) {
                    const bool values = T().kind(ct) == TypeKind::Map && m == "values";
                    set(callee, TypeTable::kVoid);
                    set(iter, ct);
                    return std::pair{values ? static_cast<TypeId>(T().info(ct).index) : T().info(ct).elem,
                                     values ? 2u : 1u};
                }
                // 받는 쪽을 이미 검사했다 — 같은 식을 다시 검사하지 않게 여기서 끝낸다
                if (!T().isError(ct)) {
                    err("S406", callee, std::format("{} 에는 메서드 '{}' 가 없다", T().name(ct), m));
                }
                set(iter, TypeTable::kError);
                return std::pair{TypeTable::kError, 1u};
            }
        }
        if (x.kind == NodeKind::Ident) {
            bool reported = false;
            const SymbolId id = lookupValue(iter, ast().str(iter), reported);
            if (reported) {
                set(iter, TypeTable::kError);
                return std::pair{TypeTable::kError, 1u};
            }
            if (id != kNoSymbol && T().kind(sym(id).type) == TypeKind::Set) {
                const TypeId ct = expr(iter, kNoExpect);
                return std::pair{T().info(ct).elem, 1u};
            }
        }
        return std::nullopt;
    }

    // Array.from(x) — x = Set · m.keys() · m.values() · 배열 (복사)
    TypeId arrayFrom(NodeId n, NodeId callee) {
        const auto kids = ast().kids(n);
        if (kids.size() != 2) {
            err("S405", n, "Array.from 은 인자 하나 (매핑 함수는 [계획] — .map 을 잇는다)");
            argsLoose(n);
            return TypeTable::kError;
        }
        const NodeId arg = kids[1];
        sema(callee).ref = RefKind::Intrinsic;
        if (const std::optional<std::pair<TypeId, u32>> c = collectionIter(arg)) {
            const TypeId ct = sema(arg).type;
            const bool isMap = T().kind(ct) == TypeKind::Map;
            sema(callee).refIndex = static_cast<u32>(
                !isMap ? IntrinsicId::SetValues : (c->second == 2 ? IntrinsicId::MapValues : IntrinsicId::MapKeys));
            return T().arrayOf(c->first);
        }
        const TypeId t = expr(arg, kNoExpect);
        if (T().kind(t) == TypeKind::Array) {
            sema(callee).refIndex = static_cast<u32>(IntrinsicId::ArraySlice);
            return t;
        }
        if (T().kind(t) == TypeKind::Set) {
            sema(callee).refIndex = static_cast<u32>(IntrinsicId::SetValues);
            return T().arrayOf(T().info(t).elem);
        }
        if (!T().isError(t)) {
            err("S404", arg,
                std::format("Array.from 은 배열 · Set · m.keys() · m.values() 에만 — {} 는 아니다", T().name(t)));
        }
        return TypeTable::kError;
    }

    // 배열 메서드 (v0.5 M8-T2 — 내장 표, 19 25.2). 이름을 모르면 nullopt (부르는 쪽이 S406)
    std::optional<TypeId> arrayMethod(NodeId n, NodeId callee, TypeId at, std::string_view member) {
        const TypeId elem = T().info(at).elem;
        const TypeId num = TypeTable::kNumber;
        auto use = [&](IntrinsicId id) {
            sema(callee).ref = RefKind::Intrinsic;
            sema(callee).refIndex = static_cast<u32>(id);
        };
        auto method = [&](IntrinsicId id, std::initializer_list<TypeId> params, usize optional,
                          TypeId result) -> TypeId {
            use(id);
            const std::vector<TypeId> ps(params);
            checkArgsOptional(n, ps, optional, std::format("{}", member));
            return result;
        };
        if (member == "pop" || member == "shift") {
            if (T().kind(elem) == TypeKind::Nullable) {
                // (T | null) | undefined 는 표현할 수 없다 (ADR-0085 5)
                err("S404", n,
                    std::format("{} 의 {} 은 없다 — T | null 원소의 꺼내기는 결과가 null 과 undefined 를 섞는다 "
                                "(첨자 xs[xs.length - 1] 와 length 를 쓴다)",
                                T().name(at), member));
                argsLoose(n);
                return TypeTable::kError;
            }
            return method(member == "pop" ? IntrinsicId::ArrayPop : IntrinsicId::ArrayShift, {}, 0,
                          T().optionalOf(elem));
        }
        if (member == "unshift") {
            return method(IntrinsicId::ArrayUnshift, {elem}, 0, TypeTable::kI32);
        }
        if (member == "slice") {
            return method(IntrinsicId::ArraySlice, {num, num}, 2, at);
        }
        if (member == "concat") {
            return method(IntrinsicId::ArrayConcat, {at}, 0, at);
        }
        if (member == "reverse") {
            return method(IntrinsicId::ArrayReverse, {}, 0, at);
        }
        if (member == "fill") {
            return method(IntrinsicId::ArrayFill, {elem, num, num}, 2, at);
        }
        if (member == "copyWithin") {
            return method(IntrinsicId::ArrayCopyWithin, {num, num, num}, 1, at);
        }
        if (member == "splice") {
            if (ast().kids(n).size() - 1 > 2) {
                err("S405", n, "splice 의 넣을 원소 (splice(i, n, …xs)) 는 [계획] — splice 뒤에 반복문으로 넣는다");
                argsLoose(n);
                return TypeTable::kError;
            }
            return method(IntrinsicId::ArraySplice, {num, num}, 1, at);
        }
        if (member == "indexOf") {
            return method(IntrinsicId::ArrayIndexOf, {elem, num}, 1, TypeTable::kI32);
        }
        if (member == "lastIndexOf") {
            return method(IntrinsicId::ArrayLastIndexOf, {elem, num}, 1, TypeTable::kI32);
        }
        if (member == "includes") {
            return method(IntrinsicId::ArrayIncludes, {elem, num}, 1, TypeTable::kBool);
        }
        if (member == "join") {
            const TypeKind ek = T().kind(elem);
            if (ek != TypeKind::I32 && ek != TypeKind::Number && ek != TypeKind::Bool && ek != TypeKind::String &&
                ek != TypeKind::Enum && !T().isError(elem)) {
                err("S404", n,
                    std::format("join 은 number · i32 · boolean · string · enum 원소에만 — {} 는 아니다",
                                T().name(at)));
                argsLoose(n);
                return TypeTable::kError;
            }
            return method(IntrinsicId::ArrayJoin, {TypeTable::kString}, 1, TypeTable::kString);
        }
        const auto kids = ast().kids(n);
        const usize argc = kids.size() - 1;
        if (member == "sort") {
            if (argc == 0 && T().kind(elem) == TypeKind::String) {
                return method(IntrinsicId::ArraySortStrings, {}, 0, at);
            }
            if (argc == 0) {
                err("S404", n,
                    T().isNumeric(elem)
                        ? std::string(
                              "수 배열의 sort() 는 JS 에서 문자열로 비교한다 ([10, 9, 1] → [1, 10, 9]) — 비교자 "
                              "sort((a, b) => a - b) 를 쓴다")
                        : std::format("{} 의 sort() 는 비교자가 필요하다 — sort((a, b) => …)", T().name(at)));
                return TypeTable::kError;
            }
            use(IntrinsicId::ArraySortBy);
            if (argc != 1) {
                err("S405", n, "sort 는 비교자 하나");
                argsLoose(n);
                return TypeTable::kError;
            }
            const TypeId lead[] = {elem, elem};
            const std::optional<u32> fi = callbackArg(kids[1], lead, false, kNoExpect, "sort");
            if (fi) {
                const TypeId r = P.functions[*fi].result;
                if (!T().isError(r) && T().kind(r) != TypeKind::I32 && T().kind(r) != TypeKind::Number &&
                    T().kind(r) != TypeKind::Enum) {
                    err("S404", kids[1], std::format("sort 의 비교자는 수를 돌려준다 — {} 다", T().name(r)));
                }
            }
            return at;
        }
        // 콜백 하나 (원소[, 첨자]) 의 메서드
        struct CbMethod {
            std::string_view name;
            IntrinsicId id;
            bool predicate; // 콜백이 boolean 을 돌려준다
        };
        static constexpr CbMethod kCb[] = {
            {"find", IntrinsicId::ArrayFind, true},        {"findIndex", IntrinsicId::ArrayFindIndex, true},
            {"some", IntrinsicId::ArraySome, true},        {"every", IntrinsicId::ArrayEvery, true},
            {"filter", IntrinsicId::ArrayFilter, true},    {"map", IntrinsicId::ArrayMap, false},
            {"forEach", IntrinsicId::ArrayForEach, false},
        };
        for (const CbMethod& m : kCb) {
            if (m.name != member) {
                continue;
            }
            use(m.id);
            if (m.id == IntrinsicId::ArrayFind && T().kind(elem) == TypeKind::Nullable) {
                err("S404", n,
                    std::format("{} 의 find 는 없다 — T | null 원소는 결과가 null 과 undefined 를 섞는다 "
                                "(findIndex 를 쓴다)",
                                T().name(at)));
                argsLoose(n);
                return TypeTable::kError;
            }
            if (argc != 1) {
                err("S405", n, std::format("{} 는 콜백 하나 (thisArg 는 없다)", member));
                argsLoose(n);
                return TypeTable::kError;
            }
            const TypeId lead[] = {elem};
            const std::optional<u32> fi =
                callbackArg(kids[1], lead, true, m.predicate ? TypeTable::kBool : kNoExpect, member);
            TypeId r = fi ? P.functions[*fi].result : TypeTable::kError;
            if (fi && m.predicate && r != TypeTable::kBool && !T().isError(r)) {
                err("S404", kids[1], std::format("{} 의 콜백은 boolean 을 돌려준다 — {} 다", member, T().name(r)));
                r = TypeTable::kError;
            }
            if (fi && m.id == IntrinsicId::ArrayMap && (r == TypeTable::kVoid || T().isNullLiteral(r))) {
                err("S404", kids[1], "map 의 콜백은 값을 돌려준다 (void · null 만은 안 된다 — forEach 를 쓴다)");
                r = TypeTable::kError;
            }
            switch (m.id) {
            case IntrinsicId::ArrayFind:
                return T().optionalOf(elem);
            case IntrinsicId::ArrayFindIndex:
                return TypeTable::kI32;
            case IntrinsicId::ArraySome:
            case IntrinsicId::ArrayEvery:
                return TypeTable::kBool;
            case IntrinsicId::ArrayFilter:
                return at;
            case IntrinsicId::ArrayMap:
                return T().isError(r) ? TypeTable::kError : T().arrayOf(r);
            default:
                return TypeTable::kVoid;
            }
        }
        if (member == "reduce") {
            use(IntrinsicId::ArrayReduce);
            if (argc != 2) {
                err("S405", n,
                    "reduce 는 콜백과 초기값 둘 — 초기값 없는 reduce 는 빈 배열에서 TypeError 라 받지 않는다");
                argsLoose(n);
                return TypeTable::kError;
            }
            // 누적 타입 U = 함수 이름의 첫 매개변수 · 화살표가 적은 첫 매개변수 타입 · 그 밖은 초기값의 타입
            TypeId acc = kNoExpect;
            const NodeId cb = kids[1];
            if (node(cb).kind == NodeKind::Ident) {
                bool reported = false;
                const SymbolId id = lookupValue(cb, ast().str(cb), reported);
                if (id != kNoSymbol && sym(id).kind == SymbolKind::Function &&
                    !P.functions[sym(id).function].params.empty()) {
                    acc = P.functions[sym(id).function].params[0];
                }
            } else if (node(cb).kind == NodeKind::Arrow && ast().kids(cb).size() > 2) {
                const NodeId p0 = ast().kid(cb, 0);
                if (ast().kid(p0, 0) != kNoNode) {
                    acc = resolveType(ast().kid(p0, 0), false);
                }
            }
            const TypeId it = expr(kids[2], acc);
            if (acc == kNoExpect) {
                acc = it;
                if (T().isNullLiteral(it)) {
                    err("S414", kids[2],
                        "null 로 시작하는 reduce 는 누적 매개변수에 타입을 적는다 ((acc: T | null, x) => …)");
                    return TypeTable::kError;
                }
            } else {
                assignTo(kids[2], it, acc);
            }
            if (T().isError(acc)) {
                return TypeTable::kError;
            }
            const TypeId lead[] = {acc, elem};
            const std::optional<u32> fi = callbackArg(cb, lead, true, acc, "reduce");
            if (fi) {
                const TypeId r = P.functions[*fi].result;
                if (!T().isError(r) && !(T().assignable(r, acc) && T().assignable(acc, r))) {
                    err("S404", cb,
                        std::format("reduce 의 콜백은 누적 타입 {} 를 돌려준다 — {} 다", T().name(acc), T().name(r)));
                }
            }
            return acc;
        }
        return std::nullopt;
    }

    void checkArgs(NodeId callNode, std::span<const TypeId> params, std::string_view what) {
        const auto kids = ast().kids(callNode);
        const usize argc = kids.size() - 1;
        if (argc != params.size()) {
            err("S405", callNode, std::format("{} 는 인자 {} 개 — {} 개를 넘겼다", what, params.size(), argc));
        }
        for (usize i = 0; i < argc; ++i) {
            const NodeId arg = kids[i + 1];
            if (i < params.size()) {
                const TypeId at = expr(arg, params[i]);
                assignTo(arg, at, params[i]);
            } else {
                expr(arg, kNoExpect);
            }
        }
    }

    TypeId call(NodeId n) {
        const auto kids = ast().kids(n);
        const NodeId callee = kids[0];
        const Node& c = node(callee);
        if (c.kind == NodeKind::Ident) {
            const std::string_view name = ast().str(callee);
            bool reported = false;
            const SymbolId id = lookupValue(callee, name, reported);
            if (id == kNoSymbol) {
                if (!reported) {
                    unknownValue(callee, name);
                }
                argsLoose(n);
                return set(n, TypeTable::kError);
            }
            const Symbol& s = sym(id);
            sema(callee).ref = RefKind::Symbol;
            sema(callee).refIndex = id;
            if (s.kind == SymbolKind::Function) {
                const u32 fi = s.function;
                FunctionInfo& f = P.functions[fi];
                // 최상위 (const 초기값) 에서는 몸을 미리 검사하지 않는다 — 어차피 상수식이 아니다 (S415)
                if (!f.resultDeclared && f.state == FunctionInfo::State::Pending && m_ctx.function >= 0) {
                    ensureFunction(fi);
                }
                if (!P.functions[fi].resultDeclared && P.functions[fi].state == FunctionInfo::State::Checking) {
                    err("S421", callee, std::format("'{}' 는 재귀 · 서로 부르는 함수다 — 반환 타입을 적는다", name));
                    checkArgs(n, P.functions[fi].params, name);
                    return set(n, TypeTable::kError);
                }
                const std::vector<TypeId> params = P.functions[fi].params;
                checkArgs(n, params, name);
                return set(n, P.functions[fi].result);
            }
            if (s.kind == SymbolKind::Builtin && s.builtin == Builtin::ToI32) {
                const TypeId p[] = {TypeTable::kNumber};
                checkArgs(n, p, "toI32");
                return set(n, TypeTable::kI32);
            }
            if (s.kind == SymbolKind::Builtin && s.builtin == Builtin::Idiv) {
                const TypeId p[] = {TypeTable::kI32, TypeTable::kI32};
                checkArgs(n, p, "idiv");
                return set(n, TypeTable::kI32);
            }
            if (s.kind == SymbolKind::Builtin && s.builtin == Builtin::None) {
                argsLoose(n);
                return set(n, TypeTable::kError);
            }
            if (s.kind == SymbolKind::Builtin && s.builtin == Builtin::SdkFunction) {
                return set(n, sdkFunctionCall(n, callee, static_cast<IntrinsicId>(s.function), name));
            }
            if (s.kind == SymbolKind::Builtin &&
                (s.builtin == Builtin::SetUnion || s.builtin == Builtin::SetIntersection ||
                 s.builtin == Builtin::SetDifference)) {
                // 집합 연산 (v0.5 M8-T4) — 같은 Set<T> 둘 → 새 Set<T>
                sema(callee).ref = RefKind::Intrinsic;
                sema(callee).refIndex =
                    static_cast<u32>(s.builtin == Builtin::SetUnion          ? IntrinsicId::SetUnion
                                     : s.builtin == Builtin::SetIntersection ? IntrinsicId::SetIntersection
                                                                             : IntrinsicId::SetDifference);
                if (kids.size() != 3) {
                    err("S405", n, std::format("{} 는 Set 둘", name));
                    argsLoose(n);
                    return set(n, TypeTable::kError);
                }
                const TypeId a = expr(kids[1], kNoExpect);
                if (!T().isError(a) && T().kind(a) != TypeKind::Set) {
                    err("S404", kids[1], std::format("{} 의 인자는 Set — {} 는 아니다", name, T().name(a)));
                    expr(kids[2], kNoExpect);
                    return set(n, TypeTable::kError);
                }
                const TypeId b = expr(kids[2], a);
                assignTo(kids[2], b, a);
                return set(n, a);
            }
            if (s.kind == SymbolKind::Builtin && s.builtin == Builtin::DefineComponent) {
                err("S425", callee, "defineComponent 는 최상위 const 의 초기값으로만 부른다 (export const Mana = …)");
                return set(n, TypeTable::kError);
            }
            if (s.kind == SymbolKind::Builtin && s.builtin == Builtin::DefineState) {
                err("S425", callee, "defineState 는 최상위 const 의 초기값으로만 부른다 (export const Round = …)");
                return set(n, TypeTable::kError);
            }
            if (s.kind == SymbolKind::Builtin && s.builtin == Builtin::DefineSystem) {
                err("S427", callee,
                    "defineSystem 은 export default defineSystem({ … }) 으로만 부른다 (파일 하나에 하나)");
                return set(n, TypeTable::kError); // 인자는 보지 않는다 (메서드가 S423 으로 이어지지 않게)
            }
            err("S411", callee, std::format("'{}' 는 부를 수 없다", name));
            argsLoose(n);
            return set(n, TypeTable::kError);
        }
        if (c.kind == NodeKind::Member) {
            const NodeId objNode = ast().kid(callee, 0);
            const std::string_view member = ast().str(callee);
            // Math.f(…)
            if (isMathNamespace(objNode)) {
                return mathCall(n, callee, member);
            }
            // vec2.f(…) (v0.5 M8-T6)
            if (node(objNode).kind == NodeKind::Ident && ast().str(objNode) == "vec2") {
                bool reported = false;
                const SymbolId vid = lookupValue(objNode, "vec2", reported);
                if (vid != kNoSymbol && sym(vid).kind == SymbolKind::Builtin &&
                    sym(vid).builtin == Builtin::Vec2Namespace) {
                    sema(objNode).ref = RefKind::Builtin;
                    sema(objNode).refIndex = static_cast<u32>(Builtin::Vec2Namespace);
                    return set(n, vec2Call(n, callee, member));
                }
            }
            // Array.from(…) (v0.5 M8-T4) — Set · m.keys() · m.values() · 배열 복사
            if (node(objNode).kind == NodeKind::Ident && ast().str(objNode) == "Array" && member == "from") {
                bool reported = false;
                if (lookupValue(objNode, "Array", reported) == kNoSymbol && !reported) {
                    return set(n, arrayFrom(n, callee));
                }
            }
            const TypeId ot = expr(objNode, kNoExpect);
            if (T().isError(ot)) {
                argsLoose(n);
                return set(n, TypeTable::kError);
            }
            if (T().kind(ot) == TypeKind::Nullable) {
                err("S407", callee,
                    std::format("{} 일 수 있다 ({}) — if (x !== {}) 로 좁힌다", nullWord(ot), T().name(ot),
                                nullWord(ot)));
                argsLoose(n);
                return set(n, TypeTable::kError);
            }
            if (T().kind(ot) == TypeKind::Opaque) {
                const api::HostFunction* h = api::findHostMember(T().info(ot).abi, member);
                if (h != nullptr) {
                    checkCallbackCapability(callee, *h);
                }
                if (h != nullptr && !h->property && api::isComponentGeneric(*h)) {
                    sema(callee).ref = RefKind::HostFunction;
                    sema(callee).refIndex = static_cast<u32>(api::hostFunctionIndex(*h));
                    set(callee, TypeTable::kVoid);
                    return set(n, componentHostCall(n, *h));
                }
                if (h != nullptr && !h->property) {
                    sema(callee).ref = RefKind::HostFunction;
                    sema(callee).refIndex = static_cast<u32>(api::hostFunctionIndex(*h));
                    std::vector<TypeId> params;
                    for (u8 i = 0; i < h->paramCount; ++i) {
                        params.push_back(abiType(h->params[i]));
                    }
                    checkArgs(n, params, h->id);
                    set(callee, TypeTable::kVoid);
                    return set(n, abiType(h->result));
                }
            }
            if (T().kind(ot) == TypeKind::Array && member == "push") {
                sema(callee).ref = RefKind::ArrayPush;
                const TypeId p[] = {T().info(ot).elem};
                checkArgs(n, p, "push");
                return set(n, TypeTable::kI32);
            }
            if (T().kind(ot) == TypeKind::Array) {
                if (const std::optional<TypeId> r = arrayMethod(n, callee, ot, member)) {
                    return set(n, *r);
                }
            }
            if (T().kind(ot) == TypeKind::Map || T().kind(ot) == TypeKind::Set) {
                if (const std::optional<TypeId> r = collectionMethod(n, callee, ot, member)) {
                    return set(n, *r);
                }
            }
            if (T().kind(ot) == TypeKind::Coll) {
                if (const std::optional<TypeId> r = collMethod(n, callee, ot, member)) {
                    return set(n, *r);
                }
            }
            err("S406", callee, std::format("{} 에는 메서드 '{}' 가 없다", T().name(ot), member));
            argsLoose(n);
            return set(n, TypeTable::kError);
        }
        expr(callee, kNoExpect);
        if (!T().isError(sema(callee).type)) {
            err("S411", callee, "부를 수 없는 식이다 (함수 값 없음)");
        }
        argsLoose(n);
        return set(n, TypeTable::kError);
    }

    void argsLoose(NodeId callNode) {
        const auto kids = ast().kids(callNode);
        for (usize i = 1; i < kids.size(); ++i) {
            expr(kids[i], kNoExpect);
        }
    }

    bool isMathNamespace(NodeId objNode) {
        if (node(objNode).kind != NodeKind::Ident || ast().str(objNode) != "Math") {
            return false;
        }
        bool reported = false;
        const SymbolId id = lookupValue(objNode, "Math", reported);
        if (id == kNoSymbol || sym(id).kind != SymbolKind::Builtin || sym(id).builtin != Builtin::MathNamespace) {
            return false;
        }
        sema(objNode).ref = RefKind::Symbol;
        sema(objNode).refIndex = id;
        return true;
    }

    TypeId mathCall(NodeId n, NodeId callee, std::string_view member) {
        const auto kids = ast().kids(n);
        const usize argc = kids.size() - 1;
        if (member == "random") {
            err("S413", callee,
                "Math.random 은 없다 (결정론) — 시스템마다 결정적인 ctx.random() · ctx.randomInt(lo, hi) 를 쓴다");
            argsLoose(n);
            return set(n, TypeTable::kError);
        }
        for (usize i = 0; i < std::size(kMathFunctions); ++i) {
            const MathFunction& f = kMathFunctions[i];
            if (f.name != member) {
                continue;
            }
            sema(callee).ref = RefKind::Builtin;
            sema(callee).refIndex = static_cast<u32>(Builtin::MathFunctionBase) + static_cast<u32>(i);
            if ((f.arity == 0 && argc == 0) || (f.arity != 0 && argc != f.arity)) {
                err("S405", n,
                    f.arity == 0 ? std::format("Math.{} 는 인자 1 개 이상", f.name)
                                 : std::format("Math.{} 는 인자 {} 개 — {} 개를 넘겼다", f.name, f.arity, argc));
            }
            bool allInt = true;
            for (usize k = 1; k < kids.size(); ++k) {
                const TypeId t = expr(kids[k], kNoExpect);
                if (!T().isError(t) && !T().isNumeric(t)) {
                    err("S404", kids[k],
                        std::format("Math.{} 의 인자는 i32 · number — {} 는 아니다", f.name, T().name(t)));
                }
                allInt = allInt && T().kind(t) != TypeKind::Number;
            }
            // min · max 에 i32 와 정수 상수를 섞으면 상수를 i32 로 (Math.max(hp, 0) 은 i32) — 이항 연산과 같은 규칙
            if (f.keepsI32 && !allInt) {
                bool anyInt = false;
                bool coercible = true;
                for (usize k = 1; k < kids.size(); ++k) {
                    const TypeId t = sema(kids[k]).type;
                    anyInt = anyInt || T().kind(t) == TypeKind::I32 || T().kind(t) == TypeKind::Enum;
                    coercible = coercible &&
                                (T().kind(t) != TypeKind::Number ||
                                 (cval(kids[k]).kind == ConstValue::Kind::Number && fitsI32(cval(kids[k]).number)));
                }
                if (anyInt && coercible) {
                    for (usize k = 1; k < kids.size(); ++k) {
                        coerceToI32(kids[k]);
                    }
                    allInt = true;
                }
            }
            return set(n, f.keepsI32 && allInt ? TypeTable::kI32 : TypeTable::kNumber);
        }
        err("S406", callee, std::format("Math.{} 는 없다", member));
        argsLoose(n);
        return set(n, TypeTable::kError);
    }

    TypeId member(NodeId n) {
        const NodeId objNode = ast().kid(n, 0);
        const std::string_view name = ast().str(n);
        // E.A — enum 멤버
        if (node(objNode).kind == NodeKind::Ident) {
            bool reported = false;
            const SymbolId id = lookupValue(objNode, ast().str(objNode), reported);
            if (reported) {
                return set(n, TypeTable::kError);
            }
            if (id != kNoSymbol && sym(id).kind == SymbolKind::Enum) {
                sema(objNode).ref = RefKind::Symbol;
                sema(objNode).refIndex = id;
                const TypeId et = sym(id).type;
                const EnumType& e = T().enumOf(et);
                for (usize i = 0; i < e.members.size(); ++i) {
                    if (e.members[i].name == name) {
                        sema(n).ref = RefKind::EnumMember;
                        sema(n).refIndex = static_cast<u32>(i);
                        cval(n) = i32Const(e.members[i].value);
                        return set(n, et);
                    }
                }
                err("S406", n, std::format("enum {} 에는 멤버 '{}' 가 없다", e.name, name));
                return set(n, TypeTable::kError);
            }
            if (isMathNamespace(objNode)) {
                for (usize i = 0; i < std::size(kMathConstants); ++i) {
                    if (kMathConstants[i].name == name) {
                        sema(n).ref = RefKind::Builtin;
                        sema(n).refIndex = static_cast<u32>(Builtin::MathConstantBase) + static_cast<u32>(i);
                        cval(n) = numberConst(kMathConstants[i].value);
                        return set(n, TypeTable::kNumber);
                    }
                }
                if (name == "random") {
                    err("S413", n,
                        "Math.random 은 없다 (결정론) — 시스템마다 결정적인 ctx.random() · ctx.randomInt(lo, hi) 를 "
                        "쓴다");
                } else {
                    err("S411", n, std::format("Math.{} 는 값이 아니다 — 부른다", name));
                }
                return set(n, TypeTable::kError);
            }
        }
        const TypeId ot = expr(objNode, kNoExpect);
        if (T().isError(ot)) {
            return set(n, TypeTable::kError);
        }
        switch (T().kind(ot)) {
        case TypeKind::Struct: {
            const i32 idx = T().structOf(ot).indexOf(name);
            if (idx < 0) {
                err("S406", n, std::format("{} 에는 필드 '{}' 가 없다", T().name(ot), name));
                return set(n, TypeTable::kError);
            }
            sema(n).ref = RefKind::Field;
            sema(n).refIndex = static_cast<u32>(idx);
            return set(n, T().structOf(ot).fields[static_cast<usize>(idx)].type);
        }
        case TypeKind::Array:
            if (name == "length") {
                sema(n).ref = RefKind::ArrayLength;
                return set(n, TypeTable::kI32);
            }
            break;
        case TypeKind::String:
            if (name == "length") {
                sema(n).ref = RefKind::StringLength;
                return set(n, TypeTable::kI32);
            }
            break;
        case TypeKind::Coll:
            if (name == "size") {
                sema(n).ref = RefKind::Intrinsic;
                sema(n).refIndex = static_cast<u32>(IntrinsicId::CollSize);
                return set(n, TypeTable::kI32);
            }
            break;
        case TypeKind::Map:
        case TypeKind::Set:
            if (name == "size") {
                sema(n).ref = RefKind::Intrinsic;
                sema(n).refIndex =
                    static_cast<u32>(T().kind(ot) == TypeKind::Map ? IntrinsicId::MapSize : IntrinsicId::SetSize);
                return set(n, TypeTable::kI32);
            }
            break;
        case TypeKind::Opaque: {
            const api::HostFunction* h = api::findHostMember(T().info(ot).abi, name);
            if (h != nullptr && h->property) {
                checkCallbackCapability(n, *h);
                sema(n).ref = RefKind::HostFunction;
                sema(n).refIndex = static_cast<u32>(api::hostFunctionIndex(*h));
                return set(n, abiType(h->result));
            }
            if (h != nullptr) {
                err("S411", n, std::format("{} 는 메서드다 — 부른다 ({}(…))", h->id, name));
                return set(n, TypeTable::kError);
            }
            break;
        }
        case TypeKind::Nullable:
            err("S407", n,
                std::format("{} 일 수 있다 ({}) — if (x !== {}) 로 좁힌다", nullWord(ot), T().name(ot), nullWord(ot)));
            return set(n, TypeTable::kError);
        default:
            break;
        }
        err("S406", n, std::format("{} 에는 '{}' 가 없다", T().name(ot), name));
        return set(n, TypeTable::kError);
    }

    TypeId arrayLiteral(NodeId n, TypeId expected) {
        const auto elems = ast().kids(n);
        const TypeId exp = expected == kNoExpect ? kNoExpect : T().nonNull(expected);
        if (exp != kNoExpect && T().kind(exp) == TypeKind::Array) {
            const TypeId et = T().info(exp).elem;
            for (const NodeId e : elems) {
                const TypeId t = expr(e, et);
                assignTo(e, t, et);
            }
            return set(n, exp);
        }
        if (elems.empty()) {
            if (exp == kNoExpect) {
                err("S414", n, "빈 배열은 타입을 적는다 (const xs: i32[] = [])");
            }
            return set(n, TypeTable::kError);
        }
        TypeId t = kNoExpect;
        bool bad = false;
        for (const NodeId e : elems) {
            const TypeId et = expr(e, kNoExpect);
            t = t == kNoExpect ? et : unify(t, et, bad);
        }
        if (bad) {
            err("S404", n, "배열 원소의 타입이 서로 다르다 — 타입을 적는다");
            return set(n, TypeTable::kError);
        }
        if (T().isNullLiteral(t)) {
            err("S414", n, "null 만 든 배열은 타입을 적는다");
            return set(n, TypeTable::kError);
        }
        return set(n, T().arrayOf(t));
    }

    TypeId objectLiteral(NodeId n, TypeId expected) {
        const auto props = ast().kids(n);
        const TypeId exp = expected == kNoExpect ? kNoExpect : T().nonNull(expected);
        std::vector<std::string> seen;
        for (const NodeId p : props) {
            if (node(p).kind == NodeKind::Method) {
                err("S423", p, "객체 리터럴의 메서드는 export default defineSystem({ … }) 안에서만 (onTick)");
                continue;
            }
            const std::string key(ast().str(p));
            if (std::find(seen.begin(), seen.end(), key) != seen.end()) {
                err("S402", p, std::format("키 '{}' 가 두 번 있다", key));
            }
            seen.push_back(key);
        }
        if (exp != kNoExpect && T().kind(exp) == TypeKind::Struct) {
            const StructType st = T().structOf(exp); // 복사 — 검사하며 표가 자랄 수 있다
            bool ok = true;
            for (const NodeId p : props) {
                if (node(p).kind != NodeKind::Property) {
                    continue;
                }
                const std::string_view key = ast().str(p);
                const StructField* f = st.find(key);
                const NodeId value = ast().kid(p, 0);
                if (f == nullptr) {
                    err("S404", p, std::format("{} 에는 필드 '{}' 가 없다", T().name(exp), key));
                    expr(value, kNoExpect);
                    ok = false;
                    continue;
                }
                const TypeId vt = expr(value, f->type);
                assignTo(value, vt, f->type);
                set(p, f->type);
            }
            for (const StructField& f : st.fields) {
                if (std::find(seen.begin(), seen.end(), f.name) == seen.end()) {
                    err("S404", n, std::format("{} 의 필드 '{}' 가 빠졌다", T().name(exp), f.name));
                    ok = false;
                }
            }
            return set(n, ok ? exp : TypeTable::kError);
        }
        // 기대 타입이 없으면 익명 구조체
        std::vector<StructField> fields;
        for (const NodeId p : props) {
            if (node(p).kind != NodeKind::Property) {
                continue;
            }
            StructField f;
            f.name = std::string(ast().str(p));
            const TypeId vt = expr(ast().kid(p, 0), kNoExpect);
            if (T().isNullLiteral(vt)) {
                err("S414", p, std::format("null 인 필드 '{}' 는 타입을 적는다 (interface 로)", f.name));
            }
            f.type = T().isNullLiteral(vt) ? TypeTable::kError : vt;
            set(p, f.type);
            fields.push_back(std::move(f));
        }
        const TypeId st = T().newStruct("");
        T().structOf(st).fields = std::move(fields);
        return set(n, st);
    }

    Program& P;
    DiagnosticList& D;
    std::vector<ModuleScope> m_mscopes;
    std::vector<std::vector<std::pair<NodeId, i32>>> m_importTargets; // 모듈마다 (Import 마디, 대상)
    std::span<const PackImports> m_imports;                           // 팩마다 "@" 로 가져올 수 있는 팩 (ADR-0075)
    std::vector<bool> m_linked;                                       // 모듈마다 — 검사 · 코드 생성에 넣는가
    std::vector<ScopeEntry> m_sdkValues;
    std::vector<ScopeEntry> m_sdkTypes;
    std::vector<ScopeEntry> m_globals;
    TypeId m_vec2 = TypeTable::kError;        // SDK 의 Vec2 { x, y: number }
    TypeId m_gameEvent = TypeTable::kError;   // SDK 의 GameEvent (onEvent 의 e — ADR-0063)
    TypeId m_actionEvent = TypeTable::kError; // SDK 의 ActionEvent (client onAction 의 a — ADR-0142)
    std::vector<bool> m_ready;                // 심볼마다 — 타입 · 값이 정해졌다
    std::vector<bool> m_resolving;            // 타입 별칭 순환 검사
    ScopeEntry m_tmpEntry[2];
    FnCtx m_ctx;
    std::vector<const FnCtx*> m_arrowOuter; // 검사 중인 화살표 몸들의 바깥 함수 문맥 (캡처 검사 — 안쪽이 끝)
};

} // namespace

const ModuleSema* Program::module(std::string_view path) const noexcept {
    for (const ModuleSema& m : modules) {
        if (m.path == path) {
            return &m;
        }
    }
    return nullptr;
}

SymbolId Program::exportedValue(std::string_view path, std::string_view name) const noexcept {
    const ModuleSema* m = module(path);
    if (m == nullptr) {
        return kNoSymbol;
    }
    for (const auto& [n, s] : m->exportValues) {
        if (n == name) {
            return s;
        }
    }
    return kNoSymbol;
}

std::vector<std::string> sandboxExportNames() {
    Program p;
    DiagnosticList d;
    return Checker(p, d, {}).sdkNames();
}

Program checkProgram(std::span<const SourceFile> files, DiagnosticList& diags, std::span<const PackImports> imports) {
    Program p;
    Checker(p, diags, imports).run(files);
    return p;
}

std::string_view foreignPackOf(std::string_view path) noexcept {
    if (!path.starts_with("@")) {
        return {};
    }
    const usize slash = path.find('/');
    return slash == std::string_view::npos ? std::string_view() : path.substr(1, slash - 1);
}

std::string resolveImportPath(std::string_view from, std::string_view spec) {
    if (!(spec.starts_with("./") || spec.starts_with("../"))) {
        return {};
    }
    if (spec.ends_with(".ts") || spec.ends_with(".js") || spec.find('\\') != std::string_view::npos) {
        return {};
    }
    std::vector<std::string> parts;
    // from 의 폴더
    usize start = 0;
    while (true) {
        const usize slash = from.find('/', start);
        if (slash == std::string_view::npos) {
            break;
        }
        parts.emplace_back(from.substr(start, slash - start));
        start = slash + 1;
    }
    const std::string top = parts.empty() ? std::string() : parts.front();
    start = 0;
    while (start <= spec.size()) {
        usize slash = spec.find('/', start);
        if (slash == std::string_view::npos) {
            slash = spec.size();
        }
        const std::string_view seg = spec.substr(start, slash - start);
        if (seg.empty()) {
            return {};
        }
        if (seg == "..") {
            if (parts.empty()) {
                return {};
            }
            parts.pop_back();
        } else if (seg != ".") {
            parts.emplace_back(seg);
        }
        start = slash + 1;
    }
    if (parts.empty() || parts.back() == "." || parts.back() == "..") {
        return {};
    }
    // 처음 폴더 (scripts/) 밖으로는 못 나간다
    if (!top.empty() && (parts.size() < 2 || parts.front() != top)) {
        return {};
    }
    std::string out;
    for (usize i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            out += '/';
        }
        out += parts[i];
    }
    return out + ".ts";
}

} // namespace semantoryta::sbs
