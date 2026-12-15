#pragma once
// API 표 보기 — 표의 데이터는 SDK 가 아니라 호스트 (Sandbox 등) 가 ApiProfile 로 준다 (Semantoryta: docs/SANDBOX_MIGRATION.md).
// 예전 constexpr 배열 (kHostFunctions …) 과 같은 모양 (begin · end · size · [] · data) 이라 언어 코드는 그대로 읽는다.
#include <span>

#include "semantoryta/sbs/foundation/types/Types.hpp"

namespace semantoryta::sbs::api {

template <class T, std::span<const T> (*Get)() noexcept>
struct TableView {
    [[nodiscard]] auto begin() const noexcept { return Get().begin(); }
    [[nodiscard]] auto end() const noexcept { return Get().end(); }
    [[nodiscard]] usize size() const noexcept { return Get().size(); }
    [[nodiscard]] bool empty() const noexcept { return Get().empty(); }
    [[nodiscard]] const T* data() const noexcept { return Get().data(); }
    [[nodiscard]] const T& operator[](usize i) const noexcept { return Get()[i]; }
};

} // namespace semantoryta::sbs::api
