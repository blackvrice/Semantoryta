#include <semantoryta/core/BuildInfo.hpp>
#include <semantoryta/core/Version.hpp>

namespace semantoryta {

BuildInfo buildInfo() noexcept {
    BuildInfo b;
    b.major = SEMANTORYTA_VERSION_MAJOR;
    b.minor = SEMANTORYTA_VERSION_MINOR;
    b.patch = SEMANTORYTA_VERSION_PATCH;
    b.abiVersion = SEMANTORYTA_ABI_VERSION;
    b.pluginAbiVersion = SEMANTORYTA_PLUGIN_ABI_VERSION;
    b.version = SEMANTORYTA_VERSION_STRING;
    b.gitCommit = SEMANTORYTA_GIT_COMMIT;
#if defined(_MSC_VER) && !defined(__clang__)
    b.compiler = "msvc";
#elif defined(__apple_build_version__)
    b.compiler = "appleclang";
#elif defined(__clang__)
    b.compiler = "clang";
#elif defined(__GNUC__)
    b.compiler = "gcc";
#else
    b.compiler = "unknown";
#endif
#if defined(_WIN32)
    b.platform = "windows";
#elif defined(__APPLE__)
    b.platform = "macos";
#elif defined(__linux__)
    b.platform = "linux";
#else
    b.platform = "unknown";
#endif
#if defined(_M_ARM64) || defined(__aarch64__)
    b.architecture = "arm64";
#elif defined(_M_X64) || defined(__x86_64__)
    b.architecture = "x64";
#else
    b.architecture = "unknown";
#endif
    return b;
}

} // namespace semantoryta
