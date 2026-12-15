#pragma once
// 스크립트 시스템의 이벤트 구독 · GameEvent (v0.3 M4-T2, ADR-0063 — action 은 v0.5 M2-T5 (2)). docs/19-SANDBOXSCRIPT.md
// 18장.
//
// 한 곳의 정의를 검사기 (events 키 · SDK enum GameEventKind · 구조체 GameEvent), 검증기 (onEvent 서명 · 구독), 엔진
// (단계 17d 가 넘기는 칸 목록), d.ts 생성기가 같이 읽는다. GameEvent 의 칸 = 필드 이름 순 (바이트코드 구조체 배치 —
// ADR-0058). 종류 · 필드는 Host API 지문에 든다 (hostApiFingerprint — 옛 바이트코드는 다시 컴파일).

#include <array>
#include <string_view>

#include "semantoryta/sbs/foundation/types/Types.hpp"

namespace semantoryta::sbs::api {

// ★ 값은 바이트코드 (.sbc 구독 표) 와 스크립트 (GameEventKind.Death …) 에 남는다 — 바꾸지 않고 추가만
// Timer (v0.10 RT-06-10) = ctx.after · every 의 만기 — 구독 키 없이 만든 시스템의 onEvent 로 (events 에 timer 는 S426)
// CollisionEnter ~ TriggerExit (v0.11 RT-06-5) = 단계 16a 의 겹침 쌍 변화 — e.entity = 자기, e.targets = [상대]
// (ADR-0151)
enum class GameEventKind : u8 {
    Death = 1,
    Spawn = 2,
    AreaEnter = 3,
    Score = 4,
    Action = 5,
    Signal = 6,
    Timer = 7,
    CollisionEnter = 8,
    CollisionExit = 9,
    TriggerEnter = 10,
    TriggerExit = 11,
};

struct GameEventKindInfo {
    GameEventKind kind;
    std::string_view key;    // defineSystem 의 events 키
    std::string_view member; // GameEventKind 의 멤버 이름
    bool area;               // min · max 가 필요하다
    bool tags;               // tags 거르기를 받는다
};

// 종류 차례 = 한 시스템이 이벤트를 받는 차례 (ADR-0063 3)
inline constexpr std::array<GameEventKindInfo, 11> kGameEventKinds{{
    {GameEventKind::Death, "death", "Death", false, true},
    {GameEventKind::Spawn, "spawn", "Spawn", false, true},
    {GameEventKind::AreaEnter, "areaEnter", "AreaEnter", true, true},
    {GameEventKind::Score, "score", "Score", false, false},
    {GameEventKind::Action, "action", "Action", false, false},
    {GameEventKind::Signal, "signal", "Signal", false, false},
    {GameEventKind::Timer, "timer", "Timer", false, false}, // 구독하지 않는다 (v0.10 RT-06-10)
    {GameEventKind::CollisionEnter, "collisionEnter", "CollisionEnter", false, true}, // v0.11 RT-06-5 — 태그는 자기 쪽
    {GameEventKind::CollisionExit, "collisionExit", "CollisionExit", false, true},
    {GameEventKind::TriggerEnter, "triggerEnter", "TriggerEnter", false, true},
    {GameEventKind::TriggerExit, "triggerExit", "TriggerExit", false, true},
}};

// 겹침 종류인가 (v0.11 RT-06-5)
[[nodiscard]] constexpr bool isContactKind(GameEventKind k) noexcept {
    return k == GameEventKind::CollisionEnter || k == GameEventKind::CollisionExit ||
           k == GameEventKind::TriggerEnter || k == GameEventKind::TriggerExit;
}

[[nodiscard]] constexpr const GameEventKindInfo* findGameEventKind(std::string_view key) noexcept {
    for (const GameEventKindInfo& k : kGameEventKinds) {
        if (k.key == key) {
            return &k;
        }
    }
    return nullptr;
}
[[nodiscard]] constexpr const GameEventKindInfo* gameEventKindInfo(u8 kind) noexcept {
    for (const GameEventKindInfo& k : kGameEventKinds) {
        if (static_cast<u8>(k.kind) == kind) {
            return &k;
        }
    }
    return nullptr;
}

// GameEvent 구조체의 필드 — 이름 순 (= 칸 차례)
// String = 값 칸이 텍스트 목록의 자리 (i32), EntityList = 칸 하나 (개수 n) + 개체 n 칸 (Interpreter::call 의 구조체 칸)
enum class GameEventField : u8 { EntityOrNull, Kind, I32, Number, String, EntityList, Bool }; // Bool = ActionEvent
struct GameEventFieldInfo {
    std::string_view name;
    GameEventField type;
    std::string_view doc;
};
inline constexpr std::array<GameEventFieldInfo, 12> kGameEventFields{{
    {"action", GameEventField::String, "action: 받아들여진 PlayerAction 의 id (다른 종류는 빈 문자열)"},
    {"entity", GameEventField::EntityOrNull,
     "spawn · areaEnter 의 개체 · collision · trigger 의 자기 쪽 (death · score 는 null — 죽은 개체는 없다)"},
    {"key", GameEventField::String, "timer: ctx.after · every 의 키 (다른 종류는 빈 문자열 — v0.10 RT-06-10)"},
    {"kind", GameEventField::Kind, "이벤트 종류"},
    {"player", GameEventField::I32, "action · signal: 명령을 낸 쪽 (CommandHeader issuer — 0 = 서버 · 자동 플레이)"},
    {"previous", GameEventField::I32, "score: 틱 처음의 점수"},
    {"signal", GameEventField::String, "signal: 받아들여진 PlayerSignal 의 id (다른 종류는 빈 문자열)"},
    {"targets", GameEventField::EntityList,
     "action: 고른 대상 중 17d 에 살아 있는 것 ((거리², saveId) 차례 — 효과가 지운 대상은 빠진다), collision · "
     "trigger: "
     "[상대] (상대가 죽었으면 빈 목록)"},
    {"team", GameEventField::I32, "score: 점수 칸 (0 = 공용, 팀 번호 + 1)"},
    {"value", GameEventField::I32,
     "score: 지금 점수, death: 죽은 까닭 (1 굶음 · 2 늙음 · 3 죽임 · 4 수명), signal: 보낸 값"},
    {"x", GameEventField::Number, "위치 x (death 는 틱 처음의 위치, 그 틱에 생겨 죽었으면 0, action 은 고른 점)"},
    {"y", GameEventField::Number, "위치 y"},
}};

// client onAction 의 a (v0.10 RT-06-8, ADR-0142) — 게임 키 ("play.<이름>") 하나의 눌림 · 뗌. 이름 순 (= 칸 차례), 칸
// 종류는 GameEventField 를 같이 쓴다. Host 지문에 든다
inline constexpr std::array<GameEventFieldInfo, 4> kActionEventFields{{
    {"action", GameEventField::String, "게임 키 이름 — 팩 presentation/input.json 의 \"play.<이름>\" 의 <이름>"},
    {"pressed", GameEventField::Bool, "true = 이번 프레임에 눌렸다, false = 떼었다 (한 프레임에 둘 다면 눌림 다음 뗌)"},
    {"x", GameEventField::Number, "커서의 월드 x (커서가 UI 위면 0)"},
    {"y", GameEventField::Number, "커서의 월드 y"},
}};

inline constexpr u32 kNoCallback = 0xFFFF'FFFFu;  // 시스템 표의 없는 콜백
inline constexpr u32 kDefaultEventsPerTick = 256; // 시스템 하나가 한 틱에 받는 onEvent
inline constexpr u32 kMaxEventsPerTick = 4096;    // eventsPerTick 의 상한 = 틱 전체 상한
inline constexpr u32 kMaxEventTags = 64;          // 구독의 all · any · none 목록마다

} // namespace semantoryta::sbs::api
