#pragma once
// VM 내장 (intrinsic) 표 — 검사기 (이름) · 코드 생성 · 검증기 (서명 틀) · VM (실행) 이 같이 읽는다. ADR-0085,
// docs/19-SANDBOXSCRIPT.md 25장. 자리 (번호) 가 바이트코드 INTR 의 c 다 — 순서를 바꾸면 bc::kFormatVersion 을 올린다
// (끝에 더하기만이면 그대로). 인자는 INTR 의 b … b+argc-1 연속 레지스터, 결과는 a (kNoReg 면 버린다).
//
// 서명 틀은 레지스터 타입으로 본다 (검증기): Array = 아무 배열, Elem = 인자 0 (배열) 의 원소와 같은 타입, OptElem =
// 원소 | undefined 의 레지스터 (원소가 참조면 그 타입, 아니면 Box(원소)), Same0 = 인자 0 과 같은 타입. 선택 인자의
// 기본값은 코드 생성이 채운다 (JS 와 같은 뜻 — slice 의 end = +Infinity 는 length 로 잘린다).
//
// 콜백 (v0.5 M8-T3) 은 함수 참조 (Func) 인자: Fn* 틀은 그 서명을 본다 — 첨자 매개변수는 i32 · f64 (TS 의 number).
// 콜백은 VM 이 같은 실행 루프로 부른다 (연료 · 깊이 · 칸 예산 그대로, 콜백의 트랩 = 이 호출의 트랩).

#include <string_view>

#include "semantoryta/sbs/foundation/types/Types.hpp"

namespace semantoryta::sbs {

enum class IntrinsicPat : u8 {
    None,
    Array,         // 아무 배열
    ArrayString,   // string[]
    ArrayJoinable, // i32 · number · boolean · string 원소의 배열 (enum 은 i32)
    Elem,          // 인자 0 의 원소 타입
    OptElem,       // 인자 0 의 원소 | undefined (결과만)
    Same0,         // 인자 0 과 같은 타입
    I32,
    F64,
    Bool,
    String,
    FnPred,    // Func (원소[, 첨자]) → bool
    FnEach,    // Func (원소[, 첨자]) → 아무 것 (void 포함)
    FnMap,     // Func (원소[, 첨자]) → U (void 아님)
    FnCmp,     // Func (원소, 원소) → i32 · f64
    FnReduce,  // Func (U, 원소[, 첨자]) → U, U = 인자 2 의 타입
    Any,       // 아무 타입 (reduce 의 초기값 — FnReduce 가 맞춘다)
    MapResult, // 결과: 인자 1 (FnMap) 의 결과 U 의 배열
    Same2,     // 인자 2 와 같은 타입
    // v0.5 M8-T4 — Map · Set (인자 0 이 받는 쪽)
    Map,       // 아무 Map
    Set,       // 아무 Set
    Key,       // 인자 0 (Map · Set) 의 키 타입
    MapVal,    // 인자 0 (Map) 의 값 타입
    OptMapVal, // 인자 0 (Map) 의 값 | undefined (결과만 — 값이 참조면 그 타입, 아니면 Box(값))
    NewMap,    // 결과: 아무 Map
    NewSet,    // 결과: 아무 Set
    SetOfElem, // 결과: 인자 0 (배열) 의 원소를 키로 하는 Set
    KeyArray,  // 결과: 인자 0 의 키 배열
    ValArray,  // 결과: 인자 0 (Map) 의 값 배열
    // v0.5 M8-T5 — "sandbox" 컬렉션 (인자 0 의 종류는 collMask 가 정한다)
    Coll,    // 컬렉션 (허락된 종류만)
    NewColl, // 결과: 아무 컬렉션 (종류 · 원소는 결과 레지스터의 타입)
    OptF64,  // 결과: number | undefined (Box(f64))
    // v0.5 M8-T6 — 알고리즘 · 수학 · vec2
    ArrayNumeric,   // i32 · f64 원소의 배열
    ArrayOrderable, // i32 · f64 · string 원소의 배열 (< 순서)
    ArrayKey,       // i32 · f64 · bool · string 원소의 배열 (Set 의 키와 같은 같음)
    F64Array,       // 결과: f64 배열
    Vec2,           // 구조체 { x: f64, y: f64 } (필드 이름 순 — x · y)
    I32Array,       // i32 배열 (Graph 의 결과 — 없음 = null 인 참조)
};

struct Intrinsic {
    std::string_view name; // 받는 쪽 · 메서드 ("Array.pop") — 진단 · 역어셈블
    u8 argc;
    IntrinsicPat params[6];
    IntrinsicPat result;
    u8 fuelBase; // 명령 하나의 1 위에 더 낸다. 원소 · 비교마다의 연료는 VM 이 실행하며 더한다 (19 25장)
};

enum class IntrinsicId : u16 {
    ArrayPop,
    ArrayShift,
    ArrayUnshift,
    ArraySlice,
    ArrayConcat,
    ArrayReverse,
    ArrayFill,
    ArrayCopyWithin,
    ArraySplice,
    ArrayIndexOf,
    ArrayLastIndexOf,
    ArrayIncludes,
    ArrayJoin,
    ArraySortStrings,
    ArraySortBy, // v0.5 M8-T3 — 콜백
    ArrayFind,
    ArrayFindIndex,
    ArraySome,
    ArrayEvery,
    ArrayFilter,
    ArrayMap,
    ArrayForEach,
    ArrayReduce,
    MapNew, // v0.5 M8-T4 — 여기부터 Map · Set (받는 쪽이 배열이 아니다)
    MapSet,
    MapGet,
    MapHas,
    MapDelete,
    MapClear,
    MapSize,
    MapKeys,
    MapValues,
    MapNext,
    MapKeyAt,
    MapValueAt,
    SetNew,
    SetFromArray,
    SetAdd,
    SetHas,
    SetDelete,
    SetClear,
    SetSize,
    SetValues,
    SetNext,
    SetValueAt,
    SetUnion,
    SetIntersection,
    SetDifference,
    CollNew, // v0.5 M8-T5 — 여기부터 "sandbox" 컬렉션
    BitSetNew,
    CollSize,
    CollClear,
    SeqPushBack,
    SeqPushFront,
    SeqPopBack,
    SeqPopFront,
    SeqPeekBack,
    SeqPeekFront,
    PqPush,
    PqPop,
    PqPeek,
    PqPeekPriority,
    HeapInsert,
    HeapExtract,
    HeapPeek,
    BitSetSet,
    BitSetClear,
    BitSetTest,
    BitSetCount,
    AlgoSortNumbers, // v0.5 M8-T6 — 배열 알고리즘 (받는 쪽 = 배열)
    AlgoBinarySearch,
    AlgoLowerBound,
    AlgoUpperBound,
    AlgoSum,
    AlgoAverage,
    AlgoMinOf,
    AlgoMaxOf,
    AlgoCountIf,
    AlgoPrefixSum,
    AlgoRotate,
    AlgoUnique,
    AlgoPartition,
    AlgoShuffle,
    MathClamp, // 여기부터 값 내장 (받는 쪽이 없다 — 수학 · vec2)
    MathClampI,
    MathLerp,
    MathInverseLerp,
    MathSmoothstep,
    MathSmootherstep,
    MathRepeat,
    MathPingPong,
    MathApproximately,
    MathDegToRad,
    MathRadToDeg,
    V2Add,
    V2Sub,
    V2Mul,
    V2Div,
    V2Dot,
    V2Cross,
    V2Length,
    V2LengthSq,
    V2Distance,
    V2DistanceSq,
    V2Normalize,
    V2Lerp,
    V2Angle,
    V2Rotate,
    V2Reflect,
    GraphNew, // v0.5 M8-T7 — Graph (컬렉션 Coll 의 종류 Graph, 받는 쪽 = 그래프)
    GraphAddEdge,
    GraphNeighbors,
    GraphBfs,
    GraphDfs,
    GraphDijkstra,
    GraphPathTo,
    GraphAstar,
    GraphTopoSort,
    GraphComponents,
};

// "sandbox" 컬렉션의 종류 (bc::TypeDesc::sub — 순서는 .sbc 에 남는다, 더하기만)
enum class CollKind : u8 { Stack = 1, Queue, Deque, PriorityQueue, MinHeap, MaxHeap, BitSet, Graph };

namespace detail {
using P = IntrinsicPat;
} // namespace detail

inline constexpr Intrinsic kIntrinsics[] = {
    {"Array.pop", 1, {detail::P::Array}, detail::P::OptElem, 2},
    {"Array.shift", 1, {detail::P::Array}, detail::P::OptElem, 2},
    {"Array.unshift", 2, {detail::P::Array, detail::P::Elem}, detail::P::I32, 2},
    {"Array.slice", 3, {detail::P::Array, detail::P::F64, detail::P::F64}, detail::P::Same0, 2},
    {"Array.concat", 2, {detail::P::Array, detail::P::Same0}, detail::P::Same0, 2},
    {"Array.reverse", 1, {detail::P::Array}, detail::P::Same0, 2},
    {"Array.fill", 4, {detail::P::Array, detail::P::Elem, detail::P::F64, detail::P::F64}, detail::P::Same0, 2},
    {"Array.copyWithin", 4, {detail::P::Array, detail::P::F64, detail::P::F64, detail::P::F64}, detail::P::Same0, 2},
    {"Array.splice", 3, {detail::P::Array, detail::P::F64, detail::P::F64}, detail::P::Same0, 2},
    {"Array.indexOf", 3, {detail::P::Array, detail::P::Elem, detail::P::F64}, detail::P::I32, 2},
    {"Array.lastIndexOf", 3, {detail::P::Array, detail::P::Elem, detail::P::F64}, detail::P::I32, 2},
    {"Array.includes", 3, {detail::P::Array, detail::P::Elem, detail::P::F64}, detail::P::Bool, 2},
    {"Array.join", 2, {detail::P::ArrayJoinable, detail::P::String}, detail::P::String, 2},
    {"Array.sort", 1, {detail::P::ArrayString}, detail::P::Same0, 2},
    {"Array.sort(cmp)", 2, {detail::P::Array, detail::P::FnCmp}, detail::P::Same0, 2},
    {"Array.find", 2, {detail::P::Array, detail::P::FnPred}, detail::P::OptElem, 2},
    {"Array.findIndex", 2, {detail::P::Array, detail::P::FnPred}, detail::P::I32, 2},
    {"Array.some", 2, {detail::P::Array, detail::P::FnPred}, detail::P::Bool, 2},
    {"Array.every", 2, {detail::P::Array, detail::P::FnPred}, detail::P::Bool, 2},
    {"Array.filter", 2, {detail::P::Array, detail::P::FnPred}, detail::P::Same0, 2},
    {"Array.map", 2, {detail::P::Array, detail::P::FnMap}, detail::P::MapResult, 2},
    {"Array.forEach", 2, {detail::P::Array, detail::P::FnEach}, detail::P::None, 2},
    {"Array.reduce", 3, {detail::P::Array, detail::P::FnReduce, detail::P::Any}, detail::P::Same2, 2},
    {"Map.new", 0, {}, detail::P::NewMap, 2},
    {"Map.set", 3, {detail::P::Map, detail::P::Key, detail::P::MapVal}, detail::P::Same0, 2},
    {"Map.get", 2, {detail::P::Map, detail::P::Key}, detail::P::OptMapVal, 2},
    {"Map.has", 2, {detail::P::Map, detail::P::Key}, detail::P::Bool, 2},
    {"Map.delete", 2, {detail::P::Map, detail::P::Key}, detail::P::Bool, 2},
    {"Map.clear", 1, {detail::P::Map}, detail::P::None, 2},
    {"Map.size", 1, {detail::P::Map}, detail::P::I32, 1},
    {"Map.keys", 1, {detail::P::Map}, detail::P::KeyArray, 2},
    {"Map.values", 1, {detail::P::Map}, detail::P::ValArray, 2},
    {"Map.next", 2, {detail::P::Map, detail::P::I32}, detail::P::I32, 1},
    {"Map.keyAt", 2, {detail::P::Map, detail::P::I32}, detail::P::Key, 1},
    {"Map.valueAt", 2, {detail::P::Map, detail::P::I32}, detail::P::MapVal, 1},
    {"Set.new", 0, {}, detail::P::NewSet, 2},
    {"Set.from", 1, {detail::P::Array}, detail::P::SetOfElem, 2},
    {"Set.add", 2, {detail::P::Set, detail::P::Key}, detail::P::Same0, 2},
    {"Set.has", 2, {detail::P::Set, detail::P::Key}, detail::P::Bool, 2},
    {"Set.delete", 2, {detail::P::Set, detail::P::Key}, detail::P::Bool, 2},
    {"Set.clear", 1, {detail::P::Set}, detail::P::None, 2},
    {"Set.size", 1, {detail::P::Set}, detail::P::I32, 1},
    {"Set.values", 1, {detail::P::Set}, detail::P::KeyArray, 2},
    {"Set.next", 2, {detail::P::Set, detail::P::I32}, detail::P::I32, 1},
    {"Set.valueAt", 2, {detail::P::Set, detail::P::I32}, detail::P::Key, 1},
    {"setUnion", 2, {detail::P::Set, detail::P::Same0}, detail::P::Same0, 2},
    {"setIntersection", 2, {detail::P::Set, detail::P::Same0}, detail::P::Same0, 2},
    {"setDifference", 2, {detail::P::Set, detail::P::Same0}, detail::P::Same0, 2},
    {"Coll.new", 0, {}, detail::P::NewColl, 2},
    {"BitSet.new", 1, {detail::P::I32}, detail::P::NewColl, 2},
    {"Coll.size", 1, {detail::P::Coll}, detail::P::I32, 1},
    {"Coll.clear", 1, {detail::P::Coll}, detail::P::None, 2},
    {"Seq.pushBack", 2, {detail::P::Coll, detail::P::Elem}, detail::P::None, 1},
    {"Seq.pushFront", 2, {detail::P::Coll, detail::P::Elem}, detail::P::None, 1},
    {"Seq.popBack", 1, {detail::P::Coll}, detail::P::OptElem, 1},
    {"Seq.popFront", 1, {detail::P::Coll}, detail::P::OptElem, 1},
    {"Seq.peekBack", 1, {detail::P::Coll}, detail::P::OptElem, 1},
    {"Seq.peekFront", 1, {detail::P::Coll}, detail::P::OptElem, 1},
    {"PriorityQueue.push", 3, {detail::P::Coll, detail::P::Elem, detail::P::F64}, detail::P::Bool, 1},
    {"PriorityQueue.pop", 1, {detail::P::Coll}, detail::P::OptElem, 1},
    {"PriorityQueue.peek", 1, {detail::P::Coll}, detail::P::OptElem, 1},
    {"PriorityQueue.peekPriority", 1, {detail::P::Coll}, detail::P::OptF64, 1},
    {"Heap.insert", 2, {detail::P::Coll, detail::P::F64}, detail::P::None, 1},
    {"Heap.extract", 1, {detail::P::Coll}, detail::P::OptElem, 1},
    {"Heap.peek", 1, {detail::P::Coll}, detail::P::OptElem, 1},
    {"BitSet.set", 2, {detail::P::Coll, detail::P::I32}, detail::P::None, 1},
    {"BitSet.clear", 2, {detail::P::Coll, detail::P::I32}, detail::P::None, 1},
    {"BitSet.test", 2, {detail::P::Coll, detail::P::I32}, detail::P::Bool, 1},
    {"BitSet.count", 1, {detail::P::Coll}, detail::P::I32, 2},
    {"sortNumbers", 1, {detail::P::ArrayNumeric}, detail::P::Same0, 2},
    {"binarySearch", 2, {detail::P::ArrayOrderable, detail::P::Elem}, detail::P::I32, 2},
    {"lowerBound", 2, {detail::P::ArrayOrderable, detail::P::Elem}, detail::P::I32, 2},
    {"upperBound", 2, {detail::P::ArrayOrderable, detail::P::Elem}, detail::P::I32, 2},
    {"sum", 1, {detail::P::ArrayNumeric}, detail::P::F64, 2},
    {"average", 1, {detail::P::ArrayNumeric}, detail::P::F64, 2},
    {"minOf", 1, {detail::P::ArrayNumeric}, detail::P::OptElem, 2},
    {"maxOf", 1, {detail::P::ArrayNumeric}, detail::P::OptElem, 2},
    {"countIf", 2, {detail::P::Array, detail::P::FnPred}, detail::P::I32, 2},
    {"prefixSum", 1, {detail::P::ArrayNumeric}, detail::P::F64Array, 2},
    {"rotate", 2, {detail::P::Array, detail::P::I32}, detail::P::Same0, 2},
    {"unique", 1, {detail::P::ArrayKey}, detail::P::Same0, 2},
    {"partition", 2, {detail::P::Array, detail::P::FnPred}, detail::P::I32, 2},
    {"shuffle", 2, {detail::P::Array, detail::P::I32}, detail::P::Same0, 2},
    {"clamp", 3, {detail::P::F64, detail::P::F64, detail::P::F64}, detail::P::F64, 1},
    {"clamp(i32)", 3, {detail::P::I32, detail::P::I32, detail::P::I32}, detail::P::I32, 1},
    {"lerp", 3, {detail::P::F64, detail::P::F64, detail::P::F64}, detail::P::F64, 1},
    {"inverseLerp", 3, {detail::P::F64, detail::P::F64, detail::P::F64}, detail::P::F64, 1},
    {"smoothstep", 3, {detail::P::F64, detail::P::F64, detail::P::F64}, detail::P::F64, 1},
    {"smootherstep", 3, {detail::P::F64, detail::P::F64, detail::P::F64}, detail::P::F64, 1},
    {"repeat", 2, {detail::P::F64, detail::P::F64}, detail::P::F64, 1},
    {"pingPong", 2, {detail::P::F64, detail::P::F64}, detail::P::F64, 1},
    {"approximately", 2, {detail::P::F64, detail::P::F64}, detail::P::Bool, 1},
    {"degToRad", 1, {detail::P::F64}, detail::P::F64, 1},
    {"radToDeg", 1, {detail::P::F64}, detail::P::F64, 1},
    {"vec2.add", 2, {detail::P::Vec2, detail::P::Vec2}, detail::P::Vec2, 1},
    {"vec2.sub", 2, {detail::P::Vec2, detail::P::Vec2}, detail::P::Vec2, 1},
    {"vec2.mul", 2, {detail::P::Vec2, detail::P::F64}, detail::P::Vec2, 1},
    {"vec2.div", 2, {detail::P::Vec2, detail::P::F64}, detail::P::Vec2, 1},
    {"vec2.dot", 2, {detail::P::Vec2, detail::P::Vec2}, detail::P::F64, 1},
    {"vec2.cross", 2, {detail::P::Vec2, detail::P::Vec2}, detail::P::F64, 1},
    {"vec2.length", 1, {detail::P::Vec2}, detail::P::F64, 1},
    {"vec2.lengthSq", 1, {detail::P::Vec2}, detail::P::F64, 1},
    {"vec2.distance", 2, {detail::P::Vec2, detail::P::Vec2}, detail::P::F64, 1},
    {"vec2.distanceSq", 2, {detail::P::Vec2, detail::P::Vec2}, detail::P::F64, 1},
    {"vec2.normalize", 1, {detail::P::Vec2}, detail::P::Vec2, 1},
    {"vec2.lerp", 3, {detail::P::Vec2, detail::P::Vec2, detail::P::F64}, detail::P::Vec2, 1},
    {"vec2.angle", 1, {detail::P::Vec2}, detail::P::F64, 1},
    {"vec2.rotate", 2, {detail::P::Vec2, detail::P::F64}, detail::P::Vec2, 1},
    {"vec2.reflect", 2, {detail::P::Vec2, detail::P::Vec2}, detail::P::Vec2, 1},
    {"Graph.new", 2, {detail::P::I32, detail::P::Bool}, detail::P::NewColl, 2},
    {"Graph.addEdge", 4, {detail::P::Coll, detail::P::I32, detail::P::I32, detail::P::F64}, detail::P::Bool, 1},
    {"Graph.neighbors", 2, {detail::P::Coll, detail::P::I32}, detail::P::I32Array, 2},
    {"Graph.bfs", 2, {detail::P::Coll, detail::P::I32}, detail::P::I32Array, 2},
    {"Graph.dfs", 2, {detail::P::Coll, detail::P::I32}, detail::P::I32Array, 2},
    {"Graph.dijkstra", 2, {detail::P::Coll, detail::P::I32}, detail::P::F64Array, 2},
    {"Graph.pathTo", 3, {detail::P::Coll, detail::P::I32, detail::P::I32}, detail::P::I32Array, 2},
    {"Graph.astar",
     5,
     {detail::P::Coll, detail::P::I32, detail::P::I32, detail::P::F64Array, detail::P::F64Array},
     detail::P::I32Array,
     2},
    {"Graph.topoSort", 1, {detail::P::Coll}, detail::P::I32Array, 2},
    {"Graph.components", 1, {detail::P::Coll}, detail::P::I32Array, 2},
};

// 컬렉션 내장의 받는 쪽으로 허락된 종류 (비트 1 << CollKind) — 검증기가 본다. 0 = 컬렉션 내장이 아니다
[[nodiscard]] constexpr u16 collMask(IntrinsicId id) noexcept {
    constexpr auto bit = [](CollKind k) { return static_cast<u16>(1u << static_cast<u8>(k)); };
    switch (id) {
    case IntrinsicId::CollSize:
        return 0x1FE; // 모든 종류 (Graph = 노드 수)
    case IntrinsicId::CollClear:
        return 0xFE; // Graph 는 비우지 않는다 (노드 수가 정해져 있다)
    case IntrinsicId::GraphAddEdge:
    case IntrinsicId::GraphNeighbors:
    case IntrinsicId::GraphBfs:
    case IntrinsicId::GraphDfs:
    case IntrinsicId::GraphDijkstra:
    case IntrinsicId::GraphPathTo:
    case IntrinsicId::GraphAstar:
    case IntrinsicId::GraphTopoSort:
    case IntrinsicId::GraphComponents:
        return bit(CollKind::Graph);
    case IntrinsicId::SeqPushBack:
        return static_cast<u16>(bit(CollKind::Stack) | bit(CollKind::Queue) | bit(CollKind::Deque));
    case IntrinsicId::SeqPushFront:
        return bit(CollKind::Deque);
    case IntrinsicId::SeqPopBack:
    case IntrinsicId::SeqPeekBack:
        return static_cast<u16>(bit(CollKind::Stack) | bit(CollKind::Deque));
    case IntrinsicId::SeqPopFront:
    case IntrinsicId::SeqPeekFront:
        return static_cast<u16>(bit(CollKind::Queue) | bit(CollKind::Deque));
    case IntrinsicId::PqPush:
    case IntrinsicId::PqPop:
    case IntrinsicId::PqPeek:
    case IntrinsicId::PqPeekPriority:
        return bit(CollKind::PriorityQueue);
    case IntrinsicId::HeapInsert:
    case IntrinsicId::HeapExtract:
    case IntrinsicId::HeapPeek:
        return static_cast<u16>(bit(CollKind::MinHeap) | bit(CollKind::MaxHeap));
    case IntrinsicId::BitSetSet:
    case IntrinsicId::BitSetClear:
    case IntrinsicId::BitSetTest:
    case IntrinsicId::BitSetCount:
        return bit(CollKind::BitSet);
    default:
        return 0;
    }
}

// "sandbox" 컬렉션 내장인가 (Map · Set 다음 — VM 이 따로 나눈다)
[[nodiscard]] constexpr bool isSeqIntrinsic(u16 id) noexcept {
    return id >= static_cast<u16>(IntrinsicId::CollNew);
}

// Map · Set · "sandbox" 컬렉션 내장인가 (받는 쪽이 배열이 아니다 — VM 이 따로 나눈다)
[[nodiscard]] constexpr bool isCollectionIntrinsic(u16 id) noexcept {
    return id >= static_cast<u16>(IntrinsicId::MapNew) && id <= static_cast<u16>(IntrinsicId::BitSetCount);
}
// 값 내장인가 (수학 · vec2 — 받는 쪽이 없다, v0.5 M8-T6)
[[nodiscard]] constexpr bool isValueIntrinsic(u16 id) noexcept {
    return id >= static_cast<u16>(IntrinsicId::MathClamp) && id <= static_cast<u16>(IntrinsicId::V2Reflect);
}
// Graph 내장인가 (v0.5 M8-T7)
[[nodiscard]] constexpr bool isGraphIntrinsic(u16 id) noexcept {
    return id >= static_cast<u16>(IntrinsicId::GraphNew);
}

[[nodiscard]] constexpr const Intrinsic& intrinsic(IntrinsicId id) noexcept {
    return kIntrinsics[static_cast<u16>(id)];
}

} // namespace semantoryta::sbs
