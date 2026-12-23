#pragma once
// 언어 런타임 백엔드 인터페이스 (Backend 모듈). docs/ARCHITECTURE.md 4장, docs/BACKENDS.md.
//
// 백엔드 하나 = 언어 하나의 실행 엔진 (Lua · SandboxScript · Nova …). Runtime 은 백엔드를 이 인터페이스로만 쥔다.
//
//   IScriptBackend   — 백엔드 자체 (정보 · Capability · 컨텍스트 만들기). 런타임에 하나씩 등록.
//   IBackendContext  — 격리된 실행 상태 하나 (Lua 의 lua_State 하나, VM 인스턴스 하나). Context 마다 하나.
//   IHostBridge      — 백엔드가 호스트 (Runtime) 에 부탁하는 것: 네이티브 함수 호출 (권한 · 스레드 검사는 여기서),
//                      모듈 해석, 다른 컨텍스트의 함수 호출, 객체 수명.
//
// 모든 백엔드가 같은 기능을 지원한다고 가정하지 않는다: capabilities() 로 묻고, 지원하지 않는 메서드는 기본 구현이
// ErrorCode::Unsupported 를 돌려준다 (성공처럼 처리하지 않는다).
//
// 예외: 백엔드는 C++ 예외를 이 인터페이스 밖으로 내보내지 않는다 (경계에서 Error 로 바꾼다).
// 스레드: IBackendContext 하나는 한 번에 한 스레드만 쓴다 (Runtime 이 보장). interrupt() 만 어느 스레드에서나 부를 수
// 있다. Capability::ParallelContexts 가 있으면 서로 다른 컨텍스트를 서로 다른 스레드에서 동시에 돌려도 된다.

#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <semantoryta/core/Error.hpp>
#include <semantoryta/permission/Permission.hpp>
#include <semantoryta/resource/ResourceLimits.hpp>
#include <semantoryta/value/Value.hpp>

namespace semantoryta {

class NativeFunction;
class BindingRegistry;
struct NativeModule;
class ObjectRegistry;
class TypeRegistry;
class DebugSession;
class Profiler;

// ★ 비트 자리는 C ABI · 플러그인 ABI 와 같다 — 끝에만 더한다.
enum class Capability : u32 {
    Interpreter = 0,       // 소스를 직접 해석
    Bytecode,              // 바이트코드 로드 · 저장
    Jit,
    Aot,
    GarbageCollection,
    Coroutine,
    Async,
    Debugging,             // 중단점 · 단계 실행 · 지역 변수
    InstructionLimit,      // 명령 수 한도를 실제로 강제한다
    MemoryLimit,           // 힙 한도를 실제로 강제한다
    ExecutionInterrupt,    // 다른 스레드에서 실행을 멈출 수 있다 (시간 한도의 전제)
    StateSerialization,    // VM 상태 자체의 직렬화 (스크립트 onSave 와 다름)
    Deterministic,         // 결정적 실행 모드 (같은 빌드 · 같은 플랫폼에서 검증)
    NativeBinding,         // 네이티브 함수 · 클래스 노출
    ModuleImport,          // 스크립트 모듈 import (호스트 해석기 경유)
    HotReload,             // 스크립트 교체 (인스턴스 재생성 + 상태 이전)
    Profiling,             // 함수별 호출 수 · 시간
    SourceCompile,         // 소스 컴파일 (검증 · 진단)
    ParallelContexts,      // 서로 다른 컨텍스트를 동시에 다른 스레드에서
    Instances,             // 스크립트 인스턴스 (createInstance · callMethod)
    ProcessIsolation,      // 실행이 별도 프로세스에서 일어난다
    StackDepthLimit,       // 호출 깊이 한도를 강제한다
};
inline constexpr u32 kCapabilityCount = 22;

[[nodiscard]] std::string_view capabilityName(Capability c) noexcept;

class BackendCapabilities {
public:
    constexpr BackendCapabilities() noexcept = default;
    constexpr BackendCapabilities(std::initializer_list<Capability> caps) noexcept {
        for (Capability c : caps) {
            set(c);
        }
    }
    constexpr void set(Capability c, bool on = true) noexcept {
        const u64 bit = u64{1} << static_cast<u32>(c);
        m_bits = on ? (m_bits | bit) : (m_bits & ~bit);
    }
    [[nodiscard]] constexpr bool has(Capability c) const noexcept {
        return (m_bits & (u64{1} << static_cast<u32>(c))) != 0;
    }
    [[nodiscard]] constexpr u64 bits() const noexcept { return m_bits; }
    [[nodiscard]] static constexpr BackendCapabilities fromBits(u64 b) noexcept {
        BackendCapabilities c;
        c.m_bits = b;
        return c;
    }
    [[nodiscard]] std::vector<std::string_view> names() const;

private:
    u64 m_bits = 0;
};

struct BackendInfo {
    std::string name;     // 등록 이름 ("lua") — 런타임 안에서 유일
    std::string language; // "Lua 5.4"
    std::string version;  // 엔진 버전
    std::vector<std::string> extensions; // ".lua"
    std::string license;  // 엔진 라이선스 (재배포 조건 확인용)
    std::string description;
};

enum class SourceKind : u8 { Text, Bytecode };

struct ScriptSource {
    std::string name;      // 가상 경로 · 청크 이름 ("scripts/main.lua") — 진단에 보인다
    std::string code;      // Text: UTF-8 원문, Bytecode: 바이트 (std::string 에 담는다)
    SourceKind kind = SourceKind::Text;
    std::filesystem::path hostPath; // 원본 파일 (있으면 — 핫 리로드 · 캐시 키. 스크립트에 보이지 않는다)

    [[nodiscard]] static ScriptSource text(std::string name, std::string code) {
        ScriptSource s;
        s.name = std::move(name);
        s.code = std::move(code);
        return s;
    }
};

// 스크립트 모듈 해석 결과
struct ResolvedModule {
    std::string canonicalName; // 캐시 키 ("scripts/util/math.lua")
    ScriptSource source;       // 스크립트 모듈 (native == nullptr 일 때)
    const NativeModule* native = nullptr;
};

struct CoroutineStep {
    enum class State : u8 { Yielded, Finished };
    State state = State::Finished;
    Value value; // yield 한 값 (여럿이면 Array) · 반환값
};

struct MemoryStats {
    u64 heapBytes = 0;         // 지금 사용
    u64 peakHeapBytes = 0;
    u64 limitBytes = 0;        // 0 = 없음
    u64 allocations = 0;
    u64 failedAllocations = 0; // 한도로 거절한 할당
    u64 deallocations = 0;     // 해제 횟수
    u64 gcRuns = 0;            // 명시적/추적된 GC 실행 횟수
    u64 gcTimeNs = 0;          // 누적 GC 실행 시간 (나노초)
};

// 사용자 정의 메모리 할당자 (ptr == nullptr: 할당, newSize == 0: 해제, 그 외: 재할당)
struct CustomAllocator {
    void* (*reallocFn)(void* userData, void* ptr, usize oldSize, usize newSize) noexcept = nullptr;
    void* userData = nullptr;

    [[nodiscard]] explicit operator bool() const noexcept { return reallocFn != nullptr; }
};

// 가비지 컬렉션(GC) 정책
enum class GcMode : u8 {
    Auto,         // 백엔드 기본 자동 GC
    Incremental,  // 점진적 GC (Incremental GC)
    Generational, // 세대별 GC (Generational GC)
    Manual,       // 자동 GC 중지 — collectGarbage()/gcStep() 으로만 수동 실행
};

struct GcPolicy {
    GcMode mode = GcMode::Auto;
    u32 pause = 200;          // GC 휴지 비율 (%) — Lua 기본 200
    u32 stepMultiplier = 100; // GC 스텝 배율 (%) — Lua 기본 100
    u32 stepSizeLog2 = 13;    // 스텝 크기 2^n 바이트 (기본 8 KiB)
};

struct ExecutionStats {
    u64 calls = 0;           // execute · invoke · callMethod · resume 수
    u64 instructions = 0;    // 누적 (백엔드가 셀 수 있으면)
    u64 lastInstructions = 0;
    u64 errors = 0;
    u64 interrupts = 0;
    u64 limitViolations = 0;
};

struct ContextPolicy {
    std::string name;
    ContextId id = 0;
    TrustLevel trust = TrustLevel::Restricted;
    ResourceLimits limits;
    PermissionSet permissions;
    ExecutionDomain domain = ExecutionDomain::Any;
    bool deterministic = false;
    u64 seed = 0;              // 결정적 난수 씨앗
    bool allowBytecode = false; // 바이너리 청크 로드 (Trusted 만 — Runtime 이 검사)
    bool debugging = false;    // 디버그 훅 허용 (프로덕션 Restricted 는 false)
    bool exposeGlobalModule = true; // 이름 없는 네이티브 모듈 ("") 의 항목을 전역으로
    CustomAllocator allocator;      // 사용자 정의 할당자 (비어 있으면 기본 malloc/realloc/free)
    GcPolicy gcPolicy;              // GC 정책
};

class IHostBridge {
public:
    virtual ~IHostBridge() = default;

    [[nodiscard]] virtual const ContextPolicy& policy() const noexcept = 0;
    // 네이티브 함수 호출 — 권한 · 스레드 · 인자 검사 · 프로파일. 스크립트 백엔드는 이것만 통해 네이티브를 부른다
    virtual Result<Value> callNative(const NativeFunction& fn, std::span<const Value> args) = 0;
    // import / require — 네이티브 모듈 (허락 목록 · 권한) 또는 스크립트 모듈 (허락된 뿌리 안의 경로만)
    virtual Result<ResolvedModule> resolveModule(std::string_view specifier, std::string_view importer) = 0;
    // 전역으로 노출할 네이티브 모듈 (policy.exposeGlobalModule 이고 허락된 것)
    [[nodiscard]] virtual std::vector<const NativeModule*> globalModules() = 0;
    // 다른 컨텍스트 (또는 같은 컨텍스트) 의 함수 참조 호출 — 권한 교집합 검사는 Runtime 이
    virtual Result<Value> callFunction(const FunctionRef& fn, std::span<const Value> args) = 0;
    virtual ObjectRegistry& objects() = 0;
    virtual TypeRegistry& types() = 0;
    // 등록된 네이티브 바인딩 (동결됨 — 읽기만). 클래스 메타테이블 · 모듈 테이블을 만들 때
    [[nodiscard]] virtual const BindingRegistry& bindings() = 0;
    // 스크립트 출력 (print) — 호스트 로그로
    virtual void print(std::string_view text) = 0;
    // 이벤트 (스크립트 → 버스). 권한 · 한도 검사는 Runtime 이
    virtual Result<> publishEvent(std::string_view name, const Value& payload, bool deferred) = 0;
    virtual Result<SubscriptionId> subscribeEvent(std::string_view name, const FunctionRef& handler, i32 priority) = 0;
    virtual Result<> unsubscribeEvent(SubscriptionId id) = 0;
    // 프로파일러 (켜져 있을 때만 non-null)
    [[nodiscard]] virtual Profiler* profiler() noexcept = 0;
};

using InstanceHandle = u64; // 백엔드 안의 인스턴스 번호 (0 = 없음)

class IBackendContext {
public:
    virtual ~IBackendContext() = default;

    // 컴파일 (+ 검증). 실행하지 않는다. 문법 · 컴파일 오류 = SyntaxError · CompileError (위치 포함)
    virtual Result<ScriptId> load(const ScriptSource& source) = 0;
    // 최상위 실행 — 반환값 (Lua 청크의 return, 모듈 값)
    virtual Result<Value> execute(ScriptId script) = 0;
    virtual Result<> unload(ScriptId script) = 0;

    // 전역 함수 · 스크립트가 내보낸 함수 찾기 → 함수 참조 (이 컨텍스트 안에서만 유효)
    virtual Result<FunctionRef> findFunction(std::string_view path) = 0;
    virtual Result<Value> invoke(const FunctionRef& fn, std::span<const Value> args) = 0;
    virtual void releaseFunction(const FunctionRef& fn) = 0;

    virtual Result<Value> getGlobal(std::string_view name) = 0;
    virtual Result<> setGlobal(std::string_view name, const Value& value) = 0;

    // 스크립트 인스턴스 (Capability::Instances) — 스크립트 실행 결과 (클래스 · 정의 객체) 로 인스턴스를 만든다
    virtual Result<InstanceHandle> createInstance(ScriptId script, const Value& args);
    virtual bool hasMethod(InstanceHandle instance, std::string_view method);
    virtual Result<Value> callMethod(InstanceHandle instance, std::string_view method, std::span<const Value> args);
    virtual void destroyInstance(InstanceHandle instance);

    // 코루틴 (Capability::Coroutine)
    virtual Result<CoroutineId> createCoroutine(const FunctionRef& fn);
    virtual Result<CoroutineStep> resumeCoroutine(CoroutineId co, std::span<const Value> args);
    virtual void destroyCoroutine(CoroutineId co);

    // 어느 스레드에서나 — 지금 도는 실행을 Interrupted 로 멈춘다 (Capability::ExecutionInterrupt)
    virtual void interrupt() noexcept = 0;
    virtual void collectGarbage() {}
    [[nodiscard]] virtual MemoryStats memoryStats() const = 0;
    [[nodiscard]] virtual ExecutionStats executionStats() const = 0;

    // 디버거 (Capability::Debugging). nullptr = 뗀다
    virtual Result<> attachDebugger(DebugSession* session);
    // 바이트코드 (Capability::Bytecode) — 신뢰된 컨텍스트만
    virtual Result<std::string> dumpBytecode(ScriptId script, bool stripDebugInfo);

    // GC 정책 적용 및 점진적 GC 1스텝 실행 (Capability::GarbageCollection)
    virtual Result<> applyGcPolicy(const GcPolicy& policy);
    virtual Result<> gcStep(u32 stepKb);

    // 모듈 캐시 무효화 (canonicalName 이 비어 있으면 전체 캐시 비우기)
    virtual Result<> clearModuleCache(std::string_view canonicalName);

    // 실행 상태 스냅샷 저장 및 복원 (Capability::StateSerialization)
    virtual Result<std::string> saveSnapshot();
    virtual Result<> restoreSnapshot(std::string_view blob);

    // 결정론적 실행 상태(난수 시드, 호스트 제공 시각) 제어 (Capability::Deterministic)
    virtual Result<> resetDeterministicState(u64 seed);
    virtual void setDeterministicTime(f64 seconds) noexcept;
};

class IScriptBackend {
public:
    virtual ~IScriptBackend() = default;
    [[nodiscard]] virtual const BackendInfo& info() const noexcept = 0;
    [[nodiscard]] virtual BackendCapabilities capabilities() const noexcept = 0;
    // 한 번 — 런타임에 등록될 때 (지연 초기화 가능)
    virtual Result<> initialize() { return {}; }
    virtual void shutdown() noexcept {}
    // host 는 컨텍스트보다 오래 산다 (Runtime 의 Context 가 둘 다 소유)
    virtual Result<std::unique_ptr<IBackendContext>> createContext(IHostBridge& host) = 0;

    // 바이트코드 사전 검증 및 역어셈블 (실행 전 외부 바이트코드 안전성 검사)
    virtual Result<> validateBytecode(std::string_view bytes) const;
    virtual Result<std::string> disassembleBytecode(std::string_view bytes) const;
};

[[nodiscard]] std::unexpected<Error> unsupported(std::string_view backend, std::string_view feature);

} // namespace semantoryta
