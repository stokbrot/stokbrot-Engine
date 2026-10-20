#pragma once

#include "stok/core/export.hpp"

#include <format>
#include <string>

// STOK_ASSERT(condition, "format {}", args...)
//   Debug and development builds only; compiled out (condition NOT evaluated) in release.
// STOK_VERIFY(condition, "format {}", args...)
//   Always on, and the condition is always evaluated: use it for checks you never want to lose.
//
// A failure logs "file:line: (condition) message" at critical level in the "assert" category and
// flushes the log. Then, if a debugger is attached, execution breaks at the failing line; otherwise
// the process aborts. Tests replace that with setAssertHandler().
// The message is required; use "" if there is nothing to add.

namespace stok {

struct AssertFailure {
    const char *expression;
    const char *file;
    int line;
    std::string message;
    bool isVerify;
};

// Called after the failure was logged. Return normally to continue (tests do); pass nullptr to
// restore the default (break under a debugger, abort otherwise). Returns the previous handler.
using AssertHandler = void (*)(const AssertFailure &failure);
STOK_API AssertHandler setAssertHandler(AssertHandler handler);

// Used by the macros. Returns true if the caller should break into the debugger.
STOK_API bool assertFailed(const char *expression, const char *file, int line, std::string message,
                           bool isVerify);

STOK_API bool isDebuggerAttached();

namespace detail {
// Deliberately not constexpr: `if (!(false))` would trigger MSVC warning C4127 (constant
// conditional) in every STOK_ASSERT(false, "unreachable").
inline bool conditionFailed(bool condition) noexcept { return !condition; }
} // namespace detail

} // namespace stok

#if defined(_MSC_VER)
#define STOK_DEBUG_BREAK() __debugbreak()
#else
#define STOK_DEBUG_BREAK() __builtin_trap()
#endif

#define STOK_REPORT_FAILURE(condition, isVerify, ...)                                              \
    do {                                                                                           \
        if (::stok::assertFailed(#condition, __FILE__, __LINE__, std::format(__VA_ARGS__),         \
                                 isVerify)) {                                                      \
            STOK_DEBUG_BREAK();                                                                    \
        }                                                                                          \
    } while (false)

#define STOK_VERIFY(condition, ...)                                                                \
    do {                                                                                           \
        if (::stok::detail::conditionFailed(static_cast<bool>(condition))) {                       \
            STOK_REPORT_FAILURE(condition, true, __VA_ARGS__);                                     \
        }                                                                                          \
    } while (false)

#if !defined(NDEBUG) || defined(STOK_DEVELOPMENT)
#define STOK_ASSERTS_ENABLED 1
#define STOK_ASSERT(condition, ...)                                                                \
    do {                                                                                           \
        if (::stok::detail::conditionFailed(static_cast<bool>(condition))) {                       \
            STOK_REPORT_FAILURE(condition, false, __VA_ARGS__);                                    \
        }                                                                                          \
    } while (false)
#else
#define STOK_ASSERTS_ENABLED 0
#define STOK_ASSERT(condition, ...) ((void)sizeof(!(condition)))
#endif
