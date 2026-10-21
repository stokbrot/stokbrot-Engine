#include "stok/core/guid.hpp"

#include <xxhash.h>

#include <cstring>
#include <random>

namespace stok {

namespace {

constexpr char HEX_DIGITS[] = "0123456789abcdef";

std::optional<uint64_t> parseHex64(std::string_view text) {
    uint64_t value = 0;
    for (const char c : text) {
        uint64_t digit = 0;
        if (c >= '0' && c <= '9') {
            digit = static_cast<uint64_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<uint64_t>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<uint64_t>(c - 'A' + 10);
        } else {
            return std::nullopt;
        }
        value = (value << 4) | digit;
    }
    return value;
}

} // namespace

std::string Guid::toString() const {
    std::string text(32, '0');
    for (int i = 0; i < 16; ++i) {
        text[static_cast<size_t>(i)] = HEX_DIGITS[(high >> (60 - 4 * i)) & 0xF];
        text[static_cast<size_t>(16 + i)] = HEX_DIGITS[(low >> (60 - 4 * i)) & 0xF];
    }
    return text;
}

std::optional<Guid> Guid::parse(std::string_view text) {
    if (text.size() != 32) {
        return std::nullopt;
    }
    const auto high = parseHex64(text.substr(0, 16));
    const auto low = parseHex64(text.substr(16));
    if (!high || !low) {
        return std::nullopt;
    }
    const Guid guid{*high, *low};
    if (guid.isNull()) {
        return std::nullopt;
    }
    return guid;
}

Guid Guid::generate() {
    std::random_device device;
    for (;;) {
        const auto word = [&device] {
            return (static_cast<uint64_t>(device()) << 32) | static_cast<uint64_t>(device());
        };
        const Guid guid{word(), word()};
        if (!guid.isNull()) {
            return guid;
        }
    }
}

Guid Guid::derive(Guid parent, std::string_view role, uint32_t index) {
    // parent (16 bytes, little-endian words), index (4 bytes), then the role text: no separator needed, the sizes are fixed before it
    std::string bytes(20, 'x');
    std::memcpy(bytes.data(), &parent.high, 8);
    std::memcpy(bytes.data() + 8, &parent.low, 8);
    std::memcpy(bytes.data() + 16, &index, 4);
    bytes.append(role);
    const XXH128_hash_t hash = XXH3_128bits(bytes.data(), bytes.size());
    Guid guid{hash.high64, hash.low64};
    if (guid.isNull()) {
        guid.low = 1;
    }
    return guid;
}

} // namespace stok
