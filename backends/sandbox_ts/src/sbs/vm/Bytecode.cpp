#include "semantoryta/sbs/vm/Bytecode.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <format>
#include <iterator>

#include "semantoryta/sbs/vm/Intrinsics.hpp"

namespace semantoryta::sbs::bc {

namespace {

constexpr std::array<std::string_view, static_cast<usize>(Op::Count)> kOpNames{
    "NOP",    "MOV",    "LOADI",  "LOADB",  "LOADF",  "LOADS",  "LOADNULL", "ADDI",   "SUBI",   "MULI",   "REMI",
    "IDIV",   "ANDI",   "ORI",    "XORI",   "SHLI",   "SHRI",   "MINI",     "MAXI",   "NEGI",   "NOTI",   "ADDF",
    "SUBF",   "MULF",   "DIVF",   "REMF",   "POWF",   "NEGF",   "MATHF",    "I2F",    "F2I",    "F2IDX",  "EQI",
    "LTI",    "LEI",    "EQF",    "LTF",    "LEF",    "EQB",    "EQS",      "LTS",    "LES",    "EQR",    "EQO",
    "NOTB",   "CONCAT", "TOSTRI", "TOSTRF", "TOSTRB", "STRLEN", "NEWARR",   "ARRLEN", "ARRGET", "ARRSET", "ARRPUSH",
    "NEWOBJ", "GETF",   "SETF",   "BOX",    "UNBOX",  "JMP",    "JMPT",     "JMPF",   "CALL",   "CALLH",  "RET",
    "RETV",   "TRAP",   "LOADK",  "INTR",   "LOADFN", "BRK",
};

constexpr std::array<u8, 4> kMagic{'S', 'B', 'X', 'C'};

class Writer {
public:
    void u8v(u8 v) { m_out.push_back(v); }
    void u16v(u16 v) {
        u8v(static_cast<u8>(v));
        u8v(static_cast<u8>(v >> 8));
    }
    void u32v(u32 v) {
        for (int i = 0; i < 4; ++i) {
            u8v(static_cast<u8>(v >> (8 * i)));
        }
    }
    void u64v(u64 v) {
        for (int i = 0; i < 8; ++i) {
            u8v(static_cast<u8>(v >> (8 * i)));
        }
    }
    void str(std::string_view s) {
        u32v(static_cast<u32>(s.size()));
        m_out.insert(m_out.end(), s.begin(), s.end());
    }
    std::vector<u8> take() { return std::move(m_out); }

private:
    std::vector<u8> m_out;
};

class Reader {
public:
    explicit Reader(std::span<const u8> b) : m_b(b) {}

    bool u8v(u8& v) {
        if (m_pos + 1 > m_b.size()) {
            return fail();
        }
        v = m_b[m_pos++];
        return true;
    }
    bool u16v(u16& v) {
        u8 lo = 0;
        u8 hi = 0;
        if (!u8v(lo) || !u8v(hi)) {
            return false;
        }
        v = static_cast<u16>(lo | (hi << 8));
        return true;
    }
    bool u32v(u32& v) {
        v = 0;
        for (int i = 0; i < 4; ++i) {
            u8 x = 0;
            if (!u8v(x)) {
                return false;
            }
            v |= static_cast<u32>(x) << (8 * i);
        }
        return true;
    }
    bool u64v(u64& v) {
        v = 0;
        for (int i = 0; i < 8; ++i) {
            u8 x = 0;
            if (!u8v(x)) {
                return false;
            }
            v |= static_cast<u64>(x) << (8 * i);
        }
        return true;
    }
    // 개수: 상한을 넘거나 남은 바이트로 담을 수 없으면 (항목당 최소 minBytes) 실패 — 거대한 할당을 막는다
    bool count(u32& n, u32 limit, usize minBytes, std::string_view what) {
        if (!u32v(n)) {
            return false;
        }
        if (n > limit || static_cast<u64>(n) * minBytes > m_b.size() - m_pos) {
            m_error = std::format("{} 개수 {} 가 상한 · 남은 크기를 넘는다", what, n);
            return false;
        }
        return true;
    }
    bool str(std::string& s) {
        u32 n = 0;
        if (!count(n, kMaxStringBytes, 1, "문자열 바이트")) {
            return false;
        }
        s.assign(reinterpret_cast<const char*>(m_b.data() + m_pos), n);
        m_pos += n;
        return true;
    }
    [[nodiscard]] bool atEnd() const noexcept { return m_pos == m_b.size(); }
    [[nodiscard]] usize pos() const noexcept { return m_pos; }
    [[nodiscard]] const std::string& error() const noexcept { return m_error; }

private:
    bool fail() {
        if (m_error.empty()) {
            m_error = std::format("바이트열이 {} 에서 잘렸다", m_pos);
        }
        return false;
    }
    std::span<const u8> m_b;
    usize m_pos = 0;
    std::string m_error;
};

bool readAbi(Reader& r, api::AbiType& out) {
    u8 v = 0;
    if (!r.u8v(v)) {
        return false;
    }
    if (v > static_cast<u8>(api::AbiType::NumberList)) { // 끝 값 — 새 ABI 는 끝에 더한다
        return false;
    }
    out = static_cast<api::AbiType>(v);
    return true;
}

} // namespace

std::string_view opName(Op op) noexcept {
    const auto i = static_cast<usize>(op);
    return i < kOpNames.size() ? kOpNames[i] : std::string_view("?");
}

const Export* Module::findExport(std::string_view module, std::string_view name) const noexcept {
    for (const Export& e : exports) {
        if (e.module == module && e.name == name) {
            return &e;
        }
    }
    return nullptr;
}

RegClass regClass(const Module& m, u32 type) noexcept {
    if (type >= m.types.size()) {
        return RegClass::Void;
    }
    switch (m.types[type].kind) {
    case TypeKind::Void:
        return RegClass::Void;
    case TypeKind::I32:
        return RegClass::I32;
    case TypeKind::F64:
        return RegClass::F64;
    case TypeKind::Bool:
        return RegClass::Bool;
    case TypeKind::Opaque:
    case TypeKind::Func:
        return RegClass::Opaque; // 함수 참조는 null 이 없는 값 (LOADNULL 이 쓸 수 없다)
    case TypeKind::String:
    case TypeKind::Array:
    case TypeKind::Box:
    case TypeKind::Struct:
    case TypeKind::Map:
    case TypeKind::Set:
    case TypeKind::Coll:
        return RegClass::Ref;
    }
    return RegClass::Void;
}

namespace {
std::string typeNameRec(const Module& m, u32 type, u32 depth) {
    if (type >= m.types.size()) {
        return std::format("#{}?", type);
    }
    const TypeDesc& t = m.types[type];
    if (depth > 8) {
        return "…";
    }
    switch (t.kind) {
    case TypeKind::Void:
        return "void";
    case TypeKind::I32:
        return "i32";
    case TypeKind::F64:
        return "f64";
    case TypeKind::Bool:
        return "bool";
    case TypeKind::String:
        return "string";
    case TypeKind::Opaque:
        return std::string(api::abiTypeName(t.abi));
    case TypeKind::Array:
        return typeNameRec(m, t.elem, depth + 1) + "[]";
    case TypeKind::Box:
        return "box<" + typeNameRec(m, t.elem, depth + 1) + ">";
    case TypeKind::Struct:
        return std::format("struct#{}", type);
    case TypeKind::Func: {
        std::string s = "fn(";
        for (usize i = 0; i < t.fieldTypes.size(); ++i) {
            s += (i > 0 ? ", " : "") + typeNameRec(m, t.fieldTypes[i], depth + 1);
        }
        return s + ") -> " + typeNameRec(m, t.elem, depth + 1);
    }
    case TypeKind::Map:
        return "map<" + typeNameRec(m, t.elem, depth + 1) + ", " +
               (t.fieldTypes.empty() ? std::string("?") : typeNameRec(m, t.fieldTypes[0], depth + 1)) + ">";
    case TypeKind::Set:
        return "set<" + typeNameRec(m, t.elem, depth + 1) + ">";
    case TypeKind::Coll:
        return std::format("coll{}<{}>", t.sub, typeNameRec(m, t.elem, depth + 1));
    }
    return "?";
}
} // namespace

std::string typeName(const Module& m, u32 type) {
    return typeNameRec(m, type, 0);
}

std::vector<u8> serialize(const Module& m) {
    Writer w;
    for (const u8 b : kMagic) {
        w.u8v(b);
    }
    w.u32v(m.format);
    w.u32v(m.hostApiVersion);
    w.u64v(m.hostApiFingerprint);
    w.u32v(static_cast<u32>(m.types.size()));
    for (const TypeDesc& t : m.types) {
        w.u8v(static_cast<u8>(t.kind));
        if (t.kind == TypeKind::Array || t.kind == TypeKind::Box || t.kind == TypeKind::Set) {
            w.u32v(t.elem);
        } else if (t.kind == TypeKind::Map) {
            w.u32v(t.elem);
            w.u32v(t.fieldTypes.empty() ? 0 : t.fieldTypes[0]);
        } else if (t.kind == TypeKind::Coll) {
            w.u8v(t.sub);
            w.u32v(t.elem);
        } else if (t.kind == TypeKind::Opaque) {
            w.u8v(static_cast<u8>(t.abi));
        } else if (t.kind == TypeKind::Struct) {
            w.u32v(static_cast<u32>(t.fieldNames.size()));
            for (usize i = 0; i < t.fieldNames.size(); ++i) {
                w.str(t.fieldNames[i]);
                w.u32v(i < t.fieldTypes.size() ? t.fieldTypes[i] : 0);
            }
        } else if (t.kind == TypeKind::Func) {
            w.u32v(t.elem);
            w.u32v(static_cast<u32>(t.fieldTypes.size()));
            for (const u32 p : t.fieldTypes) {
                w.u32v(p);
            }
        }
    }
    w.u32v(static_cast<u32>(m.strings.size()));
    for (const std::string& s : m.strings) {
        w.str(s);
    }
    w.u32v(static_cast<u32>(m.numbers.size()));
    for (const f64 v : m.numbers) {
        w.u64v(std::bit_cast<u64>(v));
    }
    w.u32v(static_cast<u32>(m.imports.size()));
    for (const HostImport& im : m.imports) {
        w.str(im.id);
        w.u8v(static_cast<u8>(im.result));
        w.u32v(static_cast<u32>(im.params.size()));
        for (const api::AbiType p : im.params) {
            w.u8v(static_cast<u8>(p));
        }
    }
    w.u32v(static_cast<u32>(m.components.size()));
    for (const std::string& id : m.components) {
        w.str(id);
    }
    w.u32v(static_cast<u32>(m.functions.size()));
    for (const Function& f : m.functions) {
        w.str(f.name);
        w.u32v(static_cast<u32>(f.params.size()));
        for (const u32 p : f.params) {
            w.u32v(p);
        }
        w.u32v(f.result);
        w.u32v(static_cast<u32>(f.regs.size()));
        for (const u32 r : f.regs) {
            w.u32v(r);
        }
        w.u32v(static_cast<u32>(f.code.size()));
        for (const Insn& in : f.code) {
            w.u8v(static_cast<u8>(in.op));
            w.u8v(in.pad);
            w.u16v(in.a);
            w.u16v(in.b);
            w.u16v(in.c);
        }
        // 형식 11: 줄 표 (pc · 줄 · 열 — u32 셋)
        w.u32v(static_cast<u32>(f.lines.size()));
        for (const LineEntry& l : f.lines) {
            w.u32v(l.pc);
            w.u32v(l.line);
            w.u32v(l.column);
        }
        w.u32v(f.line);
        w.u32v(f.column);
        // 형식 12: 지역 이름 표 (레지스터 u16 · 이름 · pc 범위)
        w.u32v(static_cast<u32>(f.locals.size()));
        for (const LocalName& l : f.locals) {
            w.u16v(l.reg);
            w.str(l.name);
            w.u32v(l.begin);
            w.u32v(l.end);
        }
    }
    w.u32v(static_cast<u32>(m.exports.size()));
    for (const Export& e : m.exports) {
        w.str(e.module);
        w.str(e.name);
        w.u32v(e.function);
    }
    w.u32v(static_cast<u32>(m.systems.size()));
    for (const SystemDesc& s : m.systems) {
        w.str(s.id);
        w.str(s.module);
        w.u8v(static_cast<u8>(s.domain));
        w.u32v(s.onUpdate);
        w.u32v(s.onTick);
        w.u32v(s.onStart);
        w.u32v(s.onStop);
        w.u32v(s.onEvent);
        w.u32v(s.onMigrate);
        w.u32v(s.onLateUpdate);
        w.u32v(s.onAction);
        w.u32v(s.onPrePhysics);
        w.u32v(s.onRender);
        w.u32v(s.intervalTicks);
        w.u32v(s.eventsPerTick);
        w.u32v(static_cast<u32>(s.events.size()));
        for (const EventSubscription& e : s.events) {
            w.u8v(e.kind);
            for (const f64 v : {e.minX, e.minY, e.maxX, e.maxY}) {
                w.u64v(std::bit_cast<u64>(v));
            }
            for (const std::vector<std::string>* list : {&e.all, &e.any, &e.none}) {
                w.u32v(static_cast<u32>(list->size()));
                for (const std::string& t : *list) {
                    w.str(t);
                }
            }
        }
    }
    return w.take();
}

Expected<Module> deserialize(std::span<const u8> bytes) {
    Reader r(bytes);
    Module m;
    auto bad = [&](std::string_view what) {
        return makeError(ErrorCode::ParseError, r.error().empty() ? std::string(what) : r.error(),
                         std::format("sbc:{}", r.pos()));
    };
    for (const u8 b : kMagic) {
        u8 v = 0;
        if (!r.u8v(v) || v != b) {
            return makeError(ErrorCode::ParseError, "GenesyraScript 바이트코드가 아니다 (머리 SBXC 가 없다)", "sbc:0");
        }
    }
    if (!r.u32v(m.format) || !r.u32v(m.hostApiVersion) || !r.u64v(m.hostApiFingerprint)) {
        return bad("머리가 잘렸다");
    }
    if (m.format != kFormatVersion) {
        return makeError(
            ErrorCode::VersionMismatch,
            std::format("바이트코드 형식 {} — 이 엔진은 {} (소스에서 다시 컴파일한다)", m.format, kFormatVersion));
    }
    u32 n = 0;
    if (!r.count(n, kMaxTypes, 1, "타입")) {
        return bad("타입 표");
    }
    m.types.resize(n);
    for (TypeDesc& t : m.types) {
        u8 k = 0;
        if (!r.u8v(k) || k > static_cast<u8>(TypeKind::Coll)) {
            return bad("타입 종류");
        }
        t.kind = static_cast<TypeKind>(k);
        if (t.kind == TypeKind::Array || t.kind == TypeKind::Box || t.kind == TypeKind::Set) {
            if (!r.u32v(t.elem)) {
                return bad("타입 원소");
            }
        } else if (t.kind == TypeKind::Map) {
            t.fieldTypes.resize(1);
            if (!r.u32v(t.elem) || !r.u32v(t.fieldTypes[0])) {
                return bad("Map 타입");
            }
        } else if (t.kind == TypeKind::Coll) {
            if (!r.u8v(t.sub) || !r.u32v(t.elem)) {
                return bad("컬렉션 타입");
            }
        } else if (t.kind == TypeKind::Opaque) {
            if (!readAbi(r, t.abi)) {
                return bad("불투명 타입");
            }
        } else if (t.kind == TypeKind::Struct) {
            u32 nf = 0;
            if (!r.count(nf, kMaxFields, 8, "필드")) {
                return bad("필드");
            }
            t.fieldNames.resize(nf);
            t.fieldTypes.resize(nf);
            for (u32 i = 0; i < nf; ++i) {
                if (!r.str(t.fieldNames[i]) || !r.u32v(t.fieldTypes[i])) {
                    return bad("필드");
                }
            }
        } else if (t.kind == TypeKind::Func) {
            u32 np = 0;
            if (!r.u32v(t.elem) || !r.count(np, kMaxParams, 4, "매개변수")) {
                return bad("함수 타입");
            }
            t.fieldTypes.resize(np);
            for (u32& p : t.fieldTypes) {
                if (!r.u32v(p)) {
                    return bad("함수 타입");
                }
            }
        }
    }
    if (!r.count(n, kMaxPoolEntries, 4, "문자열")) {
        return bad("문자열 표");
    }
    m.strings.resize(n);
    for (std::string& s : m.strings) {
        if (!r.str(s)) {
            return bad("문자열");
        }
    }
    if (!r.count(n, kMaxPoolEntries, 8, "수")) {
        return bad("수 표");
    }
    m.numbers.resize(n);
    for (f64& v : m.numbers) {
        u64 bits = 0;
        if (!r.u64v(bits)) {
            return bad("수");
        }
        v = std::bit_cast<f64>(bits);
    }
    if (!r.count(n, kMaxImports, 9, "import")) {
        return bad("import 표");
    }
    m.imports.resize(n);
    for (HostImport& im : m.imports) {
        u32 np = 0;
        if (!r.str(im.id) || !readAbi(r, im.result) || !r.count(np, api::kMaxHostParams + 1, 1, "import 인자")) {
            return bad("import");
        }
        im.params.resize(np);
        for (api::AbiType& p : im.params) {
            if (!readAbi(r, p)) {
                return bad("import 인자");
            }
        }
    }
    if (!r.count(n, kMaxComponents, 4, "컴포넌트")) {
        return bad("컴포넌트 표");
    }
    m.components.resize(n);
    for (std::string& id : m.components) {
        if (!r.str(id)) {
            return bad("컴포넌트");
        }
    }
    if (!r.count(n, kMaxFunctions, 20, "함수")) {
        return bad("함수 표");
    }
    m.functions.resize(n);
    for (Function& f : m.functions) {
        u32 np = 0;
        if (!r.str(f.name) || !r.count(np, kMaxParams, 4, "매개변수")) {
            return bad("함수");
        }
        f.params.resize(np);
        for (u32& p : f.params) {
            if (!r.u32v(p)) {
                return bad("매개변수");
            }
        }
        u32 nr = 0;
        if (!r.u32v(f.result) || !r.count(nr, kMaxRegisters, 4, "레지스터")) {
            return bad("레지스터");
        }
        f.regs.resize(nr);
        for (u32& t : f.regs) {
            if (!r.u32v(t)) {
                return bad("레지스터");
            }
        }
        u32 ni = 0;
        if (!r.count(ni, kMaxInstructions, 8, "명령")) {
            return bad("명령");
        }
        f.code.resize(ni);
        for (Insn& in : f.code) {
            u8 op = 0;
            if (!r.u8v(op) || !r.u8v(in.pad) || !r.u16v(in.a) || !r.u16v(in.b) || !r.u16v(in.c)) {
                return bad("명령");
            }
            in.op = static_cast<Op>(op); // 범위는 검증기가 본다 (Count 이상 = 모르는 명령)
        }
        u32 nl = 0;
        if (!r.count(nl, ni, 12, "줄 표")) {
            return bad("줄 표");
        }
        f.lines.resize(nl);
        for (usize i = 0; i < f.lines.size(); ++i) {
            LineEntry& l = f.lines[i];
            if (!r.u32v(l.pc) || !r.u32v(l.line) || !r.u32v(l.column)) {
                return bad("줄 표");
            }
            // 모양: pc 오름차순 · 명령 안 · 줄 · 열은 1 부터 (찾기가 이진 탐색이다)
            if (l.pc >= ni || (i > 0 && l.pc <= f.lines[i - 1].pc) || l.line == 0 || l.column == 0) {
                return bad("줄 표의 칸");
            }
        }
        if (!r.u32v(f.line) || !r.u32v(f.column)) {
            return bad("함수 자리");
        }
        u32 nloc = 0;
        if (!r.count(nloc, nr, 14, "지역 이름")) {
            return bad("지역 이름 표");
        }
        f.locals.resize(nloc);
        for (LocalName& l : f.locals) {
            if (!r.u16v(l.reg) || !r.str(l.name) || !r.u32v(l.begin) || !r.u32v(l.end)) {
                return bad("지역 이름 표");
            }
            // 모양: 레지스터 안 · 범위가 명령 안 · 이름이 있다 (디버거가 믿고 읽는다)
            if (l.reg >= nr || l.begin > l.end || l.end > ni || l.name.empty() || l.name.size() > kMaxLocalNameBytes) {
                return bad("지역 이름의 칸");
            }
        }
    }
    if (!r.count(n, kMaxFunctions, 12, "export")) {
        return bad("export 표");
    }
    m.exports.resize(n);
    for (Export& e : m.exports) {
        if (!r.str(e.module) || !r.str(e.name) || !r.u32v(e.function)) {
            return bad("export");
        }
    }
    if (!r.count(n, kMaxSystems, 41, "시스템")) {
        return bad("시스템 표");
    }
    m.systems.resize(n);
    for (SystemDesc& s : m.systems) {
        u32 ne = 0;
        u8 domain = 0;
        if (!r.str(s.id) || !r.str(s.module) || !r.u8v(domain) || !r.u32v(s.onUpdate) || !r.u32v(s.onTick) ||
            !r.u32v(s.onStart) || !r.u32v(s.onStop) || !r.u32v(s.onEvent) || !r.u32v(s.onMigrate) ||
            !r.u32v(s.onLateUpdate) || !r.u32v(s.onAction) || !r.u32v(s.onPrePhysics) || !r.u32v(s.onRender) ||
            !r.u32v(s.intervalTicks) || !r.u32v(s.eventsPerTick) ||
            !r.count(ne, static_cast<u32>(api::kGameEventKinds.size()), 45, "구독")) {
            return bad("시스템");
        }
        if (domain > static_cast<u8>(api::HostDomain::Client)) {
            return bad("시스템 도메인");
        }
        s.domain = static_cast<api::HostDomain>(domain);
        s.events.resize(ne);
        for (EventSubscription& e : s.events) {
            if (!r.u8v(e.kind)) {
                return bad("구독");
            }
            for (f64* v : {&e.minX, &e.minY, &e.maxX, &e.maxY}) {
                u64 bits = 0;
                if (!r.u64v(bits)) {
                    return bad("구독");
                }
                *v = std::bit_cast<f64>(bits);
            }
            for (std::vector<std::string>* list : {&e.all, &e.any, &e.none}) {
                u32 nt = 0;
                if (!r.count(nt, api::kMaxEventTags, 4, "구독 태그")) {
                    return bad("구독 태그");
                }
                list->resize(nt);
                for (std::string& t : *list) {
                    if (!r.str(t)) {
                        return bad("구독 태그");
                    }
                }
            }
        }
    }
    if (!r.atEnd()) {
        return makeError(ErrorCode::ParseError, std::format("끝에 남는 바이트 {} 개", bytes.size() - r.pos()),
                         std::format("sbc:{}", r.pos()));
    }
    return m;
}

std::string disassemble(const Module& m) {
    std::string out = std::format("sbc format {} · host api {} · fingerprint {:016x}\n", m.format, m.hostApiVersion,
                                  m.hostApiFingerprint);
    for (usize i = 0; i < m.imports.size(); ++i) {
        out += std::format("import {} {}\n", i, m.imports[i].id);
    }
    for (usize i = 0; i < m.components.size(); ++i) {
        out += std::format("component {} {}\n", i, m.components[i]);
    }
    const auto fnOf = [](u32 f) { return f == api::kNoCallback ? std::string("-") : std::format("fn {}", f); };
    for (const SystemDesc& s : m.systems) {
        if (s.domain == api::HostDomain::Client) {
            out += std::format("system {} {} client onUpdate {}", s.id, s.module, fnOf(s.onUpdate));
            // 수명주기 (v0.10 RT-06-7) — 있을 때만 (옛 덤프 그대로)
            for (const auto& [name, fn] : {std::pair{"onLateUpdate", s.onLateUpdate}, std::pair{"onStart", s.onStart},
                                           std::pair{"onStop", s.onStop}, std::pair{"onAction", s.onAction},
                                           std::pair{"onRender", s.onRender}}) {
                if (fn != api::kNoCallback) {
                    out += std::format(" · {} {}", name, fnOf(fn));
                }
            }
            out += '\n';
            continue;
        }
        out += std::format("system {} {} onTick {} every {} · onStart {} · onStop {} · onEvent {} ×{}\n", s.id,
                           s.module, fnOf(s.onTick), s.intervalTicks, fnOf(s.onStart), fnOf(s.onStop), fnOf(s.onEvent),
                           s.eventsPerTick);
        if (s.onMigrate != api::kNoCallback) {
            out.insert(out.size() - 1, " · onMigrate " + fnOf(s.onMigrate)); // 줄바꿈 앞에 (있을 때만 — 옛 덤프 그대로)
        }
        if (s.onPrePhysics != api::kNoCallback) {
            out.insert(out.size() - 1, " · onPrePhysics " + fnOf(s.onPrePhysics)); // v0.11 RT-06-2 — 있을 때만
        }
        for (const EventSubscription& e : s.events) {
            const api::GameEventKindInfo* k = api::gameEventKindInfo(e.kind);
            out += std::format("  on {}", k != nullptr ? k->key : std::string_view("?"));
            if (k != nullptr && k->area) {
                out += std::format(" [{}, {}]..[{}, {}]", e.minX, e.minY, e.maxX, e.maxY);
            }
            for (const auto& [name, list] :
                 {std::pair{"all", &e.all}, std::pair{"any", &e.any}, std::pair{"none", &e.none}}) {
                if (!list->empty()) {
                    out += std::format(" {}:", name);
                    for (const std::string& t : *list) {
                        out += " " + t;
                    }
                }
            }
            out += "\n";
        }
    }
    for (usize fi = 0; fi < m.functions.size(); ++fi) {
        const Function& f = m.functions[fi];
        std::string params;
        for (usize i = 0; i < f.params.size(); ++i) {
            params += (i > 0 ? ", " : "") + typeName(m, f.params[i]);
        }
        out += std::format("fn {} {}({}): {}  regs {}\n", fi, f.name, params, typeName(m, f.result), f.regs.size());
        for (usize pc = 0; pc < f.code.size(); ++pc) {
            const Insn& in = f.code[pc];
            std::string args;
            switch (in.op) {
            case Op::NOP:
            case Op::RET:
                break;
            case Op::LOADI:
                args = std::format("r{}, {}", in.a, static_cast<i32>(in.wide()));
                break;
            case Op::LOADB:
                args = std::format("r{}, {}", in.a, in.b != 0 ? "true" : "false");
                break;
            case Op::LOADF:
                args = std::format("r{}, {}", in.a, in.b < m.numbers.size() ? std::format("{}", m.numbers[in.b]) : "?");
                break;
            case Op::LOADS:
                args = std::format("r{}, \"{}\"", in.a, in.b < m.strings.size() ? m.strings[in.b] : std::string("?"));
                break;
            case Op::LOADNULL:
            case Op::NEWARR:
            case Op::NEWOBJ:
            case Op::RETV:
                args = std::format("r{}", in.a);
                break;
            case Op::TRAP:
                args = std::format("{}", in.a);
                break;
            case Op::LOADK:
                args = std::format("r{}, {}", in.a, in.b < m.components.size() ? m.components[in.b] : std::string("?"));
                break;
            case Op::JMP:
                args = std::format("@{}", in.wide());
                break;
            case Op::JMPT:
            case Op::JMPF:
                args = std::format("r{}, @{}", in.a, in.wide());
                break;
            case Op::MOV:
            case Op::NEGI:
            case Op::NOTI:
            case Op::NEGF:
            case Op::I2F:
            case Op::F2I:
            case Op::F2IDX:
            case Op::NOTB:
            case Op::TOSTRI:
            case Op::TOSTRF:
            case Op::TOSTRB:
            case Op::STRLEN:
            case Op::ARRLEN:
            case Op::BOX:
            case Op::UNBOX:
                args = std::format("r{}, r{}", in.a, in.b);
                break;
            case Op::MATHF:
                args = std::format("r{}, r{}, {}", in.a, in.b, in.c);
                break;
            case Op::GETF:
                args = std::format("r{}, r{}.{}", in.a, in.b, in.c);
                break;
            case Op::SETF:
                args = std::format("r{}.{}, r{}", in.a, in.b, in.c);
                break;
            case Op::CALL:
            case Op::CALLH: {
                const std::string dst = in.a == kNoReg ? std::string("_") : std::format("r{}", in.a);
                args = std::format("{}, {}{}, r{}", dst, in.op == Op::CALL ? "fn " : "import ", in.b, in.c);
                break;
            }
            case Op::ARRPUSH:
                args = std::format("{}, r{}, r{}", in.a == kNoReg ? std::string("_") : std::format("r{}", in.a), in.b,
                                   in.c);
                break;
            case Op::LOADFN:
                args = std::format("r{}, fn {}", in.a, in.b);
                break;
            case Op::INTR:
                args =
                    std::format("{}, {}, r{}", in.a == kNoReg ? std::string("_") : std::format("r{}", in.a),
                                in.c < std::size(kIntrinsics) ? kIntrinsics[in.c].name : std::string_view("?"), in.b);
                break;
            default:
                args = std::format("r{}, r{}, r{}", in.a, in.b, in.c);
                break;
            }
            out += std::format("  {:4}  {:8} {}\n", pc, opName(in.op), args);
        }
    }
    for (const Export& e : m.exports) {
        out += std::format("export {}:{} = fn {}\n", e.module, e.name, e.function);
    }
    return out;
}

const LineEntry* findLine(const Function& f, u32 pc) noexcept {
    // pc 보다 큰 첫 칸의 바로 앞
    const auto it =
        std::upper_bound(f.lines.begin(), f.lines.end(), pc, [](u32 p, const LineEntry& l) { return p < l.pc; });
    return it == f.lines.begin() ? nullptr : &*std::prev(it);
}

std::string_view functionFile(std::string_view name) noexcept {
    const usize colon = name.find(':');
    return colon == std::string_view::npos ? std::string_view() : name.substr(0, colon);
}

std::string_view functionShortName(std::string_view name) noexcept {
    const usize colon = name.find(':');
    return colon == std::string_view::npos ? name : name.substr(colon + 1);
}

std::string describeSite(const Module& m, u32 function, u32 pc) {
    if (function >= m.functions.size()) {
        return std::format("함수 #{} pc {}", function, pc);
    }
    const Function& f = m.functions[function];
    if (const LineEntry* l = findLine(f, pc)) {
        return std::format("{}:{}:{} ({})", functionFile(f.name), l->line, l->column, functionShortName(f.name));
    }
    return std::format("{} pc {}", f.name, pc);
}

std::string describePath(const Module& m, std::span<const std::pair<u32, u32>> sites) {
    std::string out;
    std::string_view lastFile;
    for (const auto& [fn, pc] : sites) {
        std::string site = describeSite(m, fn, pc);
        const std::string_view file = fn < m.functions.size() ? functionFile(m.functions[fn].name) : std::string_view();
        if (!out.empty()) {
            out += " ← ";
            // 같은 파일 — 줄 표가 있으면 ":22:5 (onTick)" 로 줄인다
            if (!file.empty() && file == lastFile && site.starts_with(file) && site.size() > file.size() &&
                site[file.size()] == ':' && findLine(m.functions[fn], pc) != nullptr) {
                site.erase(0, file.size());
            }
        }
        out += site;
        lastFile = file;
    }
    return out;
}

std::string describeFunction(const Module& m, u32 function) {
    if (function < m.functions.size() && m.functions[function].line > 0) {
        const Function& f = m.functions[function];
        return std::format("{}:{}:{} ({})", functionFile(f.name), f.line, f.column, functionShortName(f.name));
    }
    return describeSite(m, function, 0);
}

} // namespace semantoryta::sbs::bc
