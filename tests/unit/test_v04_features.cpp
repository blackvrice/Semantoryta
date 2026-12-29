// Semantoryta v0.4.0 단위 테스트: ExecutionBudgetTracker 및 버전 확인
#include <doctest/doctest.h>

#include <semantoryta/core/Version.hpp>
#include <semantoryta/runtime/ExecutionBudgetTracker.hpp>

TEST_CASE("Semantoryta v0.4.0: version check") {
    CHECK(SEMANTORYTA_VERSION_MAJOR == 0);
    CHECK(SEMANTORYTA_VERSION_MINOR == 4);
    CHECK(SEMANTORYTA_VERSION_PATCH == 0);
}

TEST_CASE("Semantoryta v0.4.0: ExecutionBudgetTracker tracks CPU, memory, and frame reset") {
    semantoryta::ExecutionBudgetTracker tracker({1.5, 4096, 10});

    CHECK(tracker.recordSample(1, 0.8, 1024, 3));
    CHECK(tracker.recordSample(1, 0.5, 2048, 4));
    // 누적 1.8ms > 1.5ms 초과
    CHECK_FALSE(tracker.recordSample(1, 0.5, 2048, 1));

    // 메모리 초과
    CHECK_FALSE(tracker.recordSample(2, 0.1, 8192, 1));

    auto viols = tracker.violators();
    CHECK(viols.size() == 2);

    tracker.beginNewFrame();
    // 새 프레임에서는 CPU/호출 횟수가 리셋되어 정상 실행 가능
    CHECK(tracker.recordSample(1, 0.4, 2048, 2));
    const auto* u1 = tracker.find(1);
    REQUIRE(u1 != nullptr);
    CHECK(u1->cpuMs == doctest::Approx(0.4));
    CHECK(u1->budgetViolations == 1);
}
