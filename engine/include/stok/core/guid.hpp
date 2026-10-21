#pragma once

#include "stok/core/export.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace stok {

// A 128-bit asset identity. It is written once into the `.meta` file next to a source asset and never changes,
// so renaming or moving the file keeps every reference to it valid. Text form: 32 lowercase hex digits.
struct STOK_API Guid {
    uint64_t high = 0;
    uint64_t low = 0;

    bool isNull() const { return high == 0 && low == 0; }
    friend bool operator==(const Guid &, const Guid &) = default;
    friend auto operator<=>(const Guid &, const Guid &) = default;

    // 32 lowercase hex digits ("0123456789abcdef0123456789abcdef").
    std::string toString() const;
    // Accepts exactly 32 hex digits (either case). Returns nullopt for anything else, including the null GUID's
    // text: a null GUID is never a valid asset identity.
    static std::optional<Guid> parse(std::string_view text);
    // A new random, non-null GUID (std::random_device).
    static Guid generate();
    // The GUID of a sub-asset: a stable function (XXH3-128) of the parent GUID, a role name ("material", "texture.color", ...) and an
    // index. The same parent, role and index always give the same GUID, on every machine, so references survive a re-import. Never null.
    static Guid derive(Guid parent, std::string_view role, uint32_t index);
};

} // namespace stok

template <>
struct std::hash<stok::Guid> {
    size_t operator()(const stok::Guid &guid) const noexcept {
        return static_cast<size_t>(guid.high * 0x9E3779B97F4A7C15ull ^ guid.low);
    }
};
