// Core: Value · JSON · SMV1 · 권한 · 모듈 경로 · 이벤트 버스
#include <cmath>

#include <doctest/doctest.h>

#include <semantoryta/event/EventBus.hpp>
#include <semantoryta/module/ModuleResolver.hpp>
#include <semantoryta/permission/Permission.hpp>
#include <semantoryta/serialization/Json.hpp>
#include <semantoryta/serialization/ValueSerializer.hpp>
#include <semantoryta/value/Value.hpp>

using namespace semantoryta;

TEST_CASE("value: integer conversions are range checked") {
    CHECK(Value(i64{5}).as<i32>().value() == 5);
    CHECK_FALSE(Value(i64{1} << 40).as<i32>().has_value());
    CHECK_FALSE(Value(u64{0xFFFF'FFFF'FFFF'FFFFull}).toInt64().has_value());
    CHECK(Value(3.0).toInt64().value() == 3);
    CHECK_FALSE(Value(3.5).toInt64().has_value());
    CHECK_FALSE(Value(std::nan("")).toInt64().has_value());
    CHECK_FALSE(Value(i64{1} << 60).toDouble().has_value()); // > 2^53 loses precision
    CHECK(Value("x").toInt64().error().code == ErrorCode::TypeError);
}

TEST_CASE("value: deep equality distinguishes numeric types") {
    CHECK(Value(i32{1}) != Value(1.0));
    Value a = Value::map({{Value("k"), Value::array({Value(1), Value("s")})}});
    Value b = a;
    CHECK(a == b);
    REQUIRE(b.set(Value("k"), Value(2)).has_value());
    CHECK(a != b); // copy-on-write: a unchanged
    CHECK(a.get("k")->isArray());
}

TEST_CASE("json: round trip and limits") {
    const std::string text = R"({"a":[1,2.5,true,null,"x"],"b":{"c":"\u00e9"}})";
    auto v = parseJson(text);
    REQUIRE(v.has_value());
    auto back = toJson(*v);
    REQUIRE(back.has_value());
    auto again = parseJson(*back);
    REQUIRE(again.has_value());
    CHECK(*again == *v);
    CHECK_FALSE(parseJson(std::string(200, '[') + std::string(200, ']')).has_value()); // depth limit
    CHECK_FALSE(parseJson("{\"a\":}").has_value());
    CHECK_FALSE(toJson(Value(EntityHandle{1, 0, 0})).has_value()); // not representable
}

TEST_CASE("smv1: round trip of every plain type, malformed input rejected") {
    Value v = Value::map({{Value("i8"), Value(i8{-3})},
                          {Value("u64"), Value(u64{1} << 63)},
                          {Value("f32"), Value(f32{1.5f})},
                          {Value("bytes"), Value::bytes(std::vector<u8>{0, 1, 255})},
                          {Value("vec"), Value(Vector3{1, 2, 3})},
                          {Value("ent"), Value(EntityHandle{7, 2, 1})},
                          {Value("arr"), Value::array({Value(), Value(true), Value("t")})}});
    auto bytes = encodeValue(v);
    REQUIRE(bytes.has_value());
    auto back = decodeValue(*bytes);
    REQUIRE(back.has_value());
    CHECK(*back == v);
    for (usize cut = 0; cut + 1 < bytes->size(); cut += 3) {
        std::vector<u8> truncated(bytes->begin(), bytes->begin() + static_cast<std::ptrdiff_t>(cut));
        CHECK_FALSE(decodeValue(truncated).has_value());
    }
    std::vector<u8> garbage(64, 0xFF);
    CHECK_FALSE(decodeValue(garbage).has_value());
}

TEST_CASE("permission: default deny, wildcards, deny wins, intersection") {
    PermissionSet p;
    CHECK_FALSE(p.allows("filesystem.read"));
    REQUIRE(p.allow("world.entity.*").has_value());
    REQUIRE(p.deny("world.entity.write").has_value());
    CHECK(p.allows("world.entity.read"));
    CHECK_FALSE(p.allows("world.entity.write"));
    CHECK_FALSE(p.allows("world.entityx"));
    CHECK_FALSE(p.allow("bad name!").has_value());
    PermissionSet q;
    REQUIRE(q.allow("world.entity.read").has_value());
    REQUIRE(q.allow("audio.play").has_value());
    const PermissionSet both = p.intersect(q);
    CHECK(both.allows("world.entity.read"));
    CHECK_FALSE(both.allows("audio.play"));
    CHECK(p.require("audio.play").error().code == ErrorCode::PermissionDenied);
}

TEST_CASE("module path: traversal and absolute paths are rejected") {
    CHECK(ModuleResolver::normalize("lib/util.lua").value() == "lib/util.lua");
    CHECK(ModuleResolver::normalize("lib/./x/../util.lua").value() == "lib/util.lua");
    CHECK_FALSE(ModuleResolver::normalize("../secret.lua").has_value());
    CHECK_FALSE(ModuleResolver::normalize("lib/../../secret.lua").has_value());
    CHECK_FALSE(ModuleResolver::normalize("/etc/passwd").has_value());
    CHECK_FALSE(ModuleResolver::normalize("C:/Windows/win.ini").has_value());
    CHECK_FALSE(ModuleResolver::normalize("a\\..\\..\\b").has_value());
}

TEST_CASE("event bus: priority order, reentrancy limit, unsubscribe during dispatch") {
    EventBus bus(EventBusLimits{.maxDepth = 4});
    std::vector<int> order;
    SubscriptionId second = 0;
    REQUIRE(bus.subscribe("e", [&](const Event&) -> Result<> { order.push_back(1); bus.unsubscribe(second); return {}; },
                          {.priority = 10}).has_value());
    auto s = bus.subscribe("e", [&](const Event&) -> Result<> { order.push_back(2); return {}; }, {.priority = 0});
    REQUIRE(s.has_value());
    second = *s;
    REQUIRE(bus.publish(Event{"e", {}, 0, 0}).has_value());
    CHECK(order == std::vector<int>{1}); // removed before its turn
    int depth = 0;
    REQUIRE(bus.subscribe("loop", [&](const Event& e) -> Result<> {
        ++depth;
        auto r = bus.publish(Event{"loop", e.payload, 0, 0});
        if (!r) {
            return std::unexpected(r.error());
        }
        return {};
    }).has_value());
    (void)bus.publish(Event{"loop", {}, 0, 0});
    CHECK(depth <= 4);
}
