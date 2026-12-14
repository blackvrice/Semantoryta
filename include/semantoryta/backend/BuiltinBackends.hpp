#pragma once
// 빌드에 켜진 백엔드를 모두 등록한다 (SEMANTORYTA_BACKEND_LUA · _SANDBOXSCRIPT · _NOVA). 링크: Semantoryta::BuiltinBackends.

#include <string>
#include <vector>

#include <semantoryta/runtime/Runtime.hpp>

namespace semantoryta {

// 등록한 백엔드 이름. 이미 같은 이름이 있으면 건너뛴다
std::vector<std::string> registerBuiltinBackends(Runtime& runtime);
// 이 빌드에 들어 있는 백엔드 이름 (등록하지 않고)
[[nodiscard]] std::vector<std::string> builtinBackendNames();

} // namespace semantoryta
