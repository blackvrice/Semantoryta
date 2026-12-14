// 15. 핫 리로드 — 상태 이전, 실패 시 이전 버전 유지
#include <cstdio>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/hot_reload/HotReload.hpp>
#include <semantoryta/runtime/Runtime.hpp>

int main() {
    using namespace semantoryta;
    Runtime runtime;
    (void)registerBuiltinBackends(runtime);
    auto ctx = runtime.createContext(ContextConfig::restricted("game", "lua"));
    Context& c = **ctx;
    const char* v1 = R"(
local C = {}
function C:onCreate() self.score = 0 end
function C:onUpdate() self.score = self.score + 1 end
function C:onSave() return { score = self.score } end
function C:onRestore(s) self.score = s.score end
function C:describe() return "v1 score=" .. self.score end
return C
)";
    auto id = c.load(ScriptSource::text("score.lua", v1));
    (void)c.execute(*id);
    auto inst = c.spawn(*id);
    for (int i = 0; i < 5; ++i) {
        (void)runtime.update(0.016);
    }
    std::printf("before: %s\n", (*inst)->call("describe")->toDisplayString().c_str());
    HotReloader reloader(runtime);
    auto bad = reloader.reload(c, *id, "local C = {");
    std::printf("broken edit: success=%d (%s)\n", bad.success, bad.error ? bad.error->describe().c_str() : "");
    std::printf("still: %s\n", (*inst)->call("describe")->toDisplayString().c_str());
    std::string v2 = v1;
    v2.replace(v2.find("\"v1 score=\""), 11, "\"v2 score=\"");
    auto good = reloader.reload(c, *id, v2);
    std::printf("good edit: success=%d migrated=%u\n", good.success, good.instancesMigrated);
    auto now = (*inst)->call("describe");
    std::printf("after: %s\n", now->toDisplayString().c_str());
    return !bad.success && good.success && now->string() != nullptr && *now->string() == "v2 score=5" ? 0 : 1;
}
