#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <mmod/core/value.hpp>

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

using mmod::ValueType;
using mmod::format_value;
using mmod::parse_value;

namespace {

template <class T>
std::vector<std::byte> bytes_of(T value) {
    std::vector<std::byte> out(sizeof(T));
    std::memcpy(out.data(), &value, sizeof(T));
    return out;
}

std::vector<std::byte> hex(std::initializer_list<int> values) {
    std::vector<std::byte> out;
    for (int v : values) out.push_back(static_cast<std::byte>(v));
    return out;
}

}  // namespace

TEST_CASE("integers parse in decimal, hex, negative and unsigned form") {
    CHECK(parse_value(ValueType::Int32, "100").bytes == bytes_of<std::int32_t>(100));
    CHECK(parse_value(ValueType::Int32, " -1 ").bytes == bytes_of<std::int32_t>(-1));
    CHECK(parse_value(ValueType::Int32, "0x10").integer == 16);
    CHECK(parse_value(ValueType::Int32, "4294967295").bytes == bytes_of<std::int32_t>(-1));
    CHECK(parse_value(ValueType::Int8, "200").bytes == hex({0xC8}));
    CHECK(parse_value(ValueType::Int8, "-128").bytes == hex({0x80}));
    CHECK(parse_value(ValueType::Int16, "-2").bytes == hex({0xFE, 0xFF}));
    CHECK(parse_value(ValueType::Int64, "-9223372036854775808").integer == INT64_MIN);
    CHECK(parse_value(ValueType::Int64, "18446744073709551615").integer == -1);
}

TEST_CASE("integers out of range or malformed are rejected") {
    CHECK_THROWS_AS(parse_value(ValueType::Int8, "256"), std::invalid_argument);
    CHECK_THROWS_AS(parse_value(ValueType::Int8, "-129"), std::invalid_argument);
    CHECK_THROWS_AS(parse_value(ValueType::Int32, "4294967296"), std::invalid_argument);
    CHECK_THROWS_AS(parse_value(ValueType::Int32, "abc"), std::invalid_argument);
    CHECK_THROWS_AS(parse_value(ValueType::Int32, "12.5"), std::invalid_argument);
    CHECK_THROWS_AS(parse_value(ValueType::Int32, ""), std::invalid_argument);
    CHECK_THROWS_AS(parse_value(ValueType::Int64, "99999999999999999999"), std::invalid_argument);
}

TEST_CASE("floats get a tolerance from the decimals typed") {
    const auto a = parse_value(ValueType::Float, "75.5");
    CHECK(a.bytes == bytes_of(75.5f));
    CHECK_THAT(a.tolerance, Catch::Matchers::WithinAbs(0.05, 1e-12));

    const auto b = parse_value(ValueType::Float, "100");
    CHECK_THAT(b.tolerance, Catch::Matchers::WithinAbs(0.5, 1e-12));

    const auto c = parse_value(ValueType::Double, "1e3");
    CHECK(c.real == 1000.0);
    CHECK(c.bytes == bytes_of(1000.0));

    CHECK(parse_value(ValueType::Double, "3,25").real == 3.25);
    CHECK_THROWS_AS(parse_value(ValueType::Float, "fast"), std::invalid_argument);
    CHECK_THROWS_AS(parse_value(ValueType::Float, "1e300"), std::invalid_argument);
}

TEST_CASE("text is stored as UTF-8 or UTF-16") {
    CHECK(parse_value(ValueType::Text, "Hi").bytes == hex({'H', 'i'}));
    CHECK(parse_value(ValueType::Text16, "Hi").bytes == hex({'H', 0, 'i', 0}));
    CHECK(parse_value(ValueType::Text, " spaced ").bytes.size() == 8);  // not trimmed
    CHECK_THROWS_AS(parse_value(ValueType::Text, ""), std::invalid_argument);
}

TEST_CASE("byte patterns support spaces, packed hex and wildcards") {
    const auto a = parse_value(ValueType::Bytes, "48 8B ?? 05");
    CHECK(a.bytes == hex({0x48, 0x8B, 0x00, 0x05}));
    CHECK(a.mask == std::vector<std::uint8_t>{1, 1, 0, 1});
    CHECK(a.has_wildcards());

    const auto b = parse_value(ValueType::Bytes, "488b05");
    CHECK(b.bytes == hex({0x48, 0x8B, 0x05}));
    CHECK_FALSE(b.has_wildcards());

    CHECK(parse_value(ValueType::Bytes, "F ? 1").bytes == hex({0x0F, 0x00, 0x01}));
    CHECK_THROWS_AS(parse_value(ValueType::Bytes, "?? ??"), std::invalid_argument);
    CHECK_THROWS_AS(parse_value(ValueType::Bytes, "GG"), std::invalid_argument);
    CHECK_THROWS_AS(parse_value(ValueType::Bytes, "488"), std::invalid_argument);
}

TEST_CASE("values format for display") {
    CHECK(format_value(ValueType::Int32, bytes_of<std::int32_t>(-5)) == "-5");
    CHECK(format_value(ValueType::Int8, hex({0xC8})) == "-56");
    CHECK(format_value(ValueType::Float, bytes_of(75.5f)) == "75.5");
    CHECK(format_value(ValueType::Double, bytes_of(0.1)) == "0.1");
    CHECK(format_value(ValueType::Bytes, hex({0x48, 0x8B, 0x05})) == "48 8B 05");
    CHECK(format_value(ValueType::Text, hex({'O', 'K', 0x01})) == "OK.");
    CHECK(format_value(ValueType::Text16, hex({'H', 0, 'i', 0})) == "Hi");
    CHECK(format_value(ValueType::Int32, hex({1, 2})) == "??");  // too short
}

TEST_CASE("true/false values: words in, true or false out") {
    for (const char* yes : {"true", "TRUE", " on ", "yes", "1"}) CHECK(parse_value(ValueType::Bool, yes).bytes == hex({1}));
    for (const char* no : {"false", "Off", "no", "0"}) CHECK(parse_value(ValueType::Bool, no).bytes == hex({0}));
    CHECK(parse_value(ValueType::Bool, "true").integer == 1);
    CHECK_THROWS_AS(parse_value(ValueType::Bool, "maybe"), std::invalid_argument);
    CHECK_THROWS_AS(parse_value(ValueType::Bool, "2"), std::invalid_argument);
    CHECK(format_value(ValueType::Bool, hex({0})) == "false");
    CHECK(format_value(ValueType::Bool, hex({1})) == "true");
    CHECK(format_value(ValueType::Bool, hex({0x40})) == "true");  // anything but 0
    CHECK(mmod::fixed_size(ValueType::Bool) == 1);
    CHECK(mmod::is_numeric(ValueType::Bool));
}

TEST_CASE("value type ids round-trip") {
    for (const auto type : {ValueType::Int8, ValueType::Int16, ValueType::Int32, ValueType::Int64,
                            ValueType::Float, ValueType::Double, ValueType::Text, ValueType::Text16,
                            ValueType::Bytes, ValueType::Bool}) {
        CHECK(mmod::value_type_from_string(mmod::to_string(type)) == type);
    }
    CHECK_FALSE(mmod::value_type_from_string("nope").has_value());
}
