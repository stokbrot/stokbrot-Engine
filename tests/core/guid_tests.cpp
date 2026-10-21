#include "stok/core/guid.hpp"

#include <doctest/doctest.h>

#include <string>
#include <unordered_set>

TEST_CASE("Guid: text round trip is 32 lowercase hex digits") {
    const stok::Guid guid{0x0123456789abcdefull, 0xfedcba9876543210ull};
    CHECK(guid.toString() == "0123456789abcdeffedcba9876543210");
    const auto parsed = stok::Guid::parse(guid.toString());
    REQUIRE(parsed.has_value());
    CHECK(*parsed == guid);
    CHECK(stok::Guid{0, 1}.toString() == "00000000000000000000000000000001");
}

TEST_CASE("Guid: parse accepts upper case and rejects everything else") {
    const auto upper = stok::Guid::parse("0123456789ABCDEFFEDCBA9876543210");
    REQUIRE(upper.has_value());
    CHECK(upper->toString() == "0123456789abcdeffedcba9876543210");

    CHECK_FALSE(stok::Guid::parse("").has_value());
    CHECK_FALSE(stok::Guid::parse("0123456789abcdeffedcba987654321").has_value());   // 31 digits
    CHECK_FALSE(stok::Guid::parse("0123456789abcdeffedcba98765432100").has_value()); // 33 digits
    CHECK_FALSE(stok::Guid::parse("0123456789abcdeffedcba987654321g").has_value());  // not hex
    CHECK_FALSE(stok::Guid::parse("0123456789abcdef-edcba9876543210").has_value());  // dash
    CHECK_FALSE(stok::Guid::parse(" 123456789abcdeffedcba9876543210").has_value());  // space
    CHECK_FALSE(stok::Guid::parse("00000000000000000000000000000000").has_value());  // null is not an identity
}

TEST_CASE("Guid: generate gives unique non-null values that parse back") {
    std::unordered_set<stok::Guid> seen;
    for (int i = 0; i < 10000; ++i) {
        const stok::Guid guid = stok::Guid::generate();
        REQUIRE_FALSE(guid.isNull());
        REQUIRE(seen.insert(guid).second);
        const auto parsed = stok::Guid::parse(guid.toString());
        REQUIRE(parsed.has_value());
        REQUIRE(*parsed == guid);
    }
}

TEST_CASE("Guid: ordering and null") {
    CHECK(stok::Guid{}.isNull());
    CHECK_FALSE(stok::Guid{0, 1}.isNull());
    CHECK(stok::Guid{0, 2} < stok::Guid{1, 0});
    CHECK(stok::Guid{1, 1} == stok::Guid{1, 1});
}
