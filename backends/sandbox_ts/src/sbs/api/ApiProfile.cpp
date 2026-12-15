#include "semantoryta/sbs/api/ApiProfile.hpp"

#include <atomic>

namespace semantoryta::sbs::api {

namespace {
ApiProfile g_profile{"empty", {}, {}, {}, {}};
std::atomic<bool> g_frozen{false};
std::atomic<bool> g_set{false};

bool sameProfile(const ApiProfile& a, const ApiProfile& b) noexcept {
    return a.hostFunctions.data() == b.hostFunctions.data() && a.hostFunctions.size() == b.hostFunctions.size() &&
           a.opaqueTypes.data() == b.opaqueTypes.data() && a.callbacks.data() == b.callbacks.data() &&
           a.engineComponents.data() == b.engineComponents.data();
}
} // namespace

bool setApiProfile(const ApiProfile& profile) noexcept {
    if (g_frozen.load(std::memory_order_acquire)) {
        return sameProfile(g_profile, profile);
    }
    g_profile = profile;
    g_set.store(true, std::memory_order_release);
    return true;
}

const ApiProfile& apiProfile() noexcept {
    g_frozen.store(true, std::memory_order_release);
    return g_profile;
}

bool apiProfileSet() noexcept {
    return g_set.load(std::memory_order_acquire);
}

bool apiProfileFrozen() noexcept {
    return g_frozen.load(std::memory_order_acquire);
}

std::span<const HostFunction> profileHostFunctions() noexcept {
    return apiProfile().hostFunctions;
}
std::span<const OpaqueTypeInfo> profileOpaqueTypes() noexcept {
    return apiProfile().opaqueTypes;
}
std::span<const CallbackInfo> profileCallbacks() noexcept {
    return apiProfile().callbacks;
}
std::span<const EngineComponentAccess> profileEngineComponents() noexcept {
    return apiProfile().engineComponents;
}

} // namespace semantoryta::sbs::api
