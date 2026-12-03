#include "mmod/core/value.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace mmod {
namespace {

[[noreturn]] void fail(const std::string& message) {
    throw std::invalid_argument(message);
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

template <class T>
void append(std::vector<std::byte>& out, T value) {
    const auto* p = reinterpret_cast<const std::byte*>(&value);
    out.insert(out.end(), p, p + sizeof(T));
}

template <class T>
T load(std::span<const std::byte> bytes) {
    T value{};
    std::memcpy(&value, bytes.data(), sizeof(T));
    return value;
}

std::int64_t parse_integer(std::string_view typed, int bytes) {
    std::string_view s = trim(typed);
    if (s.empty()) fail("Enter a number.");

    bool negative = false;
    if (s.front() == '-' || s.front() == '+') {
        negative = s.front() == '-';
        s.remove_prefix(1);
    }
    int base = 10;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s.remove_prefix(2);
    }

    std::uint64_t magnitude = 0;
    const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), magnitude, base);
    if (s.empty() || error == std::errc::invalid_argument || end != s.data() + s.size()) {
        fail("'" + std::string(trim(typed)) + "' is not a whole number.");
    }

    const int bits = bytes * 8;
    const std::uint64_t max_unsigned =
        bits == 64 ? std::numeric_limits<std::uint64_t>::max() : (std::uint64_t{1} << bits) - 1;
    const std::uint64_t max_negative = std::uint64_t{1} << (bits - 1);
    if (error == std::errc::result_out_of_range ||
        (negative ? magnitude > max_negative : magnitude > max_unsigned)) {
        fail("'" + std::string(trim(typed)) + "' doesn't fit in a " + std::to_string(bytes) +
             "-byte value.");
    }
    return negative ? static_cast<std::int64_t>(std::uint64_t{0} - magnitude)
                    : static_cast<std::int64_t>(magnitude);
}

void parse_real(std::string_view typed, ParsedValue& out) {
    std::string s(trim(typed));
    if (s.empty()) fail("Enter a number.");
    std::replace(s.begin(), s.end(), ',', '.');
    if (s.front() == '+') s.erase(0, 1);

    double value = 0;
    const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (error != std::errc{} || end != s.data() + s.size() || !std::isfinite(value)) {
        fail("'" + std::string(trim(typed)) + "' is not a number.");
    }
    out.real = value;

    if (s.find_first_of("eE") != std::string::npos) {
        out.tolerance = std::abs(value) * 1e-6;
    } else {
        int decimals = 0;
        if (const auto dot = s.find('.'); dot != std::string::npos) {
            decimals = static_cast<int>(s.size() - dot - 1);
        }
        out.tolerance = 0.5 * std::pow(10.0, -decimals);
    }
}

std::wstring to_wide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                      static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) fail("The text isn't valid UTF-8.");
    std::wstring wide(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
                        wide.data(), n);
    return wide;
}

std::string to_utf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                      nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<std::size_t>(std::max(n, 0)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), n,
                        nullptr, nullptr);
    return utf8;
}

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void parse_bytes(std::string_view typed, ParsedValue& out) {
    // Split into tokens on whitespace; a long token like "488B05" is read two digits at a time.
    std::vector<std::string_view> tokens;
    std::string_view s = typed;
    while (true) {
        s = trim(s);
        if (s.empty()) break;
        std::size_t n = 0;
        while (n < s.size() && !std::isspace(static_cast<unsigned char>(s[n]))) ++n;
        std::string_view token = s.substr(0, n);
        s.remove_prefix(n);
        if (token.size() <= 2) {
            tokens.push_back(token);
        } else if (token.size() % 2 == 0) {
            for (std::size_t i = 0; i < token.size(); i += 2) tokens.push_back(token.substr(i, 2));
        } else {
            fail("'" + std::string(token) + "' has an odd number of hex digits.");
        }
    }
    if (tokens.empty()) fail("Enter some bytes, e.g. 48 8B ?? 05.");

    for (const auto token : tokens) {
        if (token == "?" || token == "??") {
            out.bytes.push_back(std::byte{0});
            out.mask.push_back(0);
            continue;
        }
        int value = 0;
        for (const char c : token) {
            const int digit = hex_digit(c);
            if (digit < 0) fail("'" + std::string(token) + "' is not a hex byte.");
            value = value * 16 + digit;
        }
        out.bytes.push_back(static_cast<std::byte>(value));
        out.mask.push_back(1);
    }
    if (std::find(out.mask.begin(), out.mask.end(), 1) == out.mask.end()) {
        fail("A byte pattern needs at least one byte that isn't a wildcard.");
    }
}

template <class F>
std::string shortest(F value) {
    std::array<char, 64> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
    return std::string(buffer.data(), result.ptr);
}

std::string printable(std::string text) {
    for (char& c : text) {
        if (static_cast<unsigned char>(c) < 0x20) c = '.';
    }
    return text;
}

}  // namespace

std::string_view to_string(ValueType type) noexcept {
    switch (type) {
        case ValueType::Int8: return "int8";
        case ValueType::Int16: return "int16";
        case ValueType::Int32: return "int32";
        case ValueType::Int64: return "int64";
        case ValueType::Float: return "float";
        case ValueType::Double: return "double";
        case ValueType::Text: return "text";
        case ValueType::Text16: return "text16";
        case ValueType::Bytes: return "bytes";
        case ValueType::Bool: return "bool";
    }
    return "unknown";
}

std::optional<ValueType> value_type_from_string(std::string_view id) noexcept {
    for (const auto type : {ValueType::Int8, ValueType::Int16, ValueType::Int32, ValueType::Int64,
                            ValueType::Float, ValueType::Double, ValueType::Text, ValueType::Text16,
                            ValueType::Bytes, ValueType::Bool}) {
        if (to_string(type) == id) return type;
    }
    return std::nullopt;
}

bool is_numeric(ValueType type) noexcept {
    return fixed_size(type) != 0;
}

bool is_floating(ValueType type) noexcept {
    return type == ValueType::Float || type == ValueType::Double;
}

std::size_t fixed_size(ValueType type) noexcept {
    switch (type) {
        case ValueType::Int8:
        case ValueType::Bool: return 1;
        case ValueType::Int16: return 2;
        case ValueType::Int32: return 4;
        case ValueType::Int64: return 8;
        case ValueType::Float: return 4;
        case ValueType::Double: return 8;
        default: return 0;
    }
}

std::size_t natural_alignment(ValueType type) noexcept {
    switch (type) {
        case ValueType::Int16: return 2;
        case ValueType::Int32:
        case ValueType::Int64:  // 8-byte values are 4-aligned in packed structs, so use 4
        case ValueType::Float:
        case ValueType::Double: return 4;
        case ValueType::Text16: return 2;
        default: return 1;
    }
}

bool ParsedValue::has_wildcards() const noexcept {
    return std::find(mask.begin(), mask.end(), std::uint8_t{0}) != mask.end();
}

ParsedValue parse_value(ValueType type, std::string_view text) {
    ParsedValue out;
    out.type = type;
    switch (type) {
        case ValueType::Int8:
            out.integer = parse_integer(text, 1);
            append(out.bytes, static_cast<std::int8_t>(out.integer));
            break;
        case ValueType::Int16:
            out.integer = parse_integer(text, 2);
            append(out.bytes, static_cast<std::int16_t>(out.integer));
            break;
        case ValueType::Int32:
            out.integer = parse_integer(text, 4);
            append(out.bytes, static_cast<std::int32_t>(out.integer));
            break;
        case ValueType::Int64:
            out.integer = parse_integer(text, 8);
            append(out.bytes, out.integer);
            break;
        case ValueType::Float:
            parse_real(text, out);
            if (std::abs(out.real) > std::numeric_limits<float>::max()) fail("Too large for a float.");
            append(out.bytes, static_cast<float>(out.real));
            break;
        case ValueType::Double:
            parse_real(text, out);
            append(out.bytes, out.real);
            break;
        case ValueType::Text: {
            if (text.empty()) fail("Enter some text.");
            const auto* p = reinterpret_cast<const std::byte*>(text.data());
            out.bytes.assign(p, p + text.size());
            break;
        }
        case ValueType::Text16: {
            if (text.empty()) fail("Enter some text.");
            const std::wstring wide = to_wide(text);
            const auto* p = reinterpret_cast<const std::byte*>(wide.data());
            out.bytes.assign(p, p + wide.size() * sizeof(wchar_t));
            break;
        }
        case ValueType::Bytes:
            parse_bytes(text, out);
            break;
        case ValueType::Bool: {
            std::string word(text);
            word.erase(0, word.find_first_not_of(" \t"));
            word.erase(word.find_last_not_of(" \t") + 1);
            for (char& c : word) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (word == "true" || word == "on" || word == "yes" || word == "1") {
                out.integer = 1;
            } else if (word == "false" || word == "off" || word == "no" || word == "0") {
                out.integer = 0;
            } else {
                fail("Enter true or false.");
            }
            append(out.bytes, static_cast<std::uint8_t>(out.integer));
            break;
        }
    }
    if (out.mask.empty()) out.mask.assign(out.bytes.size(), 1);
    return out;
}

std::string format_value(ValueType type, std::span<const std::byte> bytes) {
    const std::size_t size = fixed_size(type);
    if (size != 0 && bytes.size() < size) return "??";

    switch (type) {
        case ValueType::Int8: return std::to_string(load<std::int8_t>(bytes));
        case ValueType::Bool: return load<std::uint8_t>(bytes) ? "true" : "false";
        case ValueType::Int16: return std::to_string(load<std::int16_t>(bytes));
        case ValueType::Int32: return std::to_string(load<std::int32_t>(bytes));
        case ValueType::Int64: return std::to_string(load<std::int64_t>(bytes));
        case ValueType::Float: return shortest(load<float>(bytes));
        case ValueType::Double: return shortest(load<double>(bytes));
        case ValueType::Text:
            return printable(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        case ValueType::Text16: {
            std::wstring wide(bytes.size() / sizeof(wchar_t), L'\0');
            std::memcpy(wide.data(), bytes.data(), wide.size() * sizeof(wchar_t));
            return printable(to_utf8(wide));
        }
        case ValueType::Bytes: {
            static constexpr char digits[] = "0123456789ABCDEF";
            std::string out;
            for (const std::byte b : bytes) {
                if (!out.empty()) out += ' ';
                out += digits[std::to_integer<int>(b) >> 4];
                out += digits[std::to_integer<int>(b) & 0xF];
            }
            return out;
        }
    }
    return {};
}

}  // namespace mmod
