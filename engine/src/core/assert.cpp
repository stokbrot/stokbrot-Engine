#include "stok/core/assert.hpp"

#include "stok/core/log.hpp"

#include <atomic>
#include <cstdlib>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <crtdbg.h>
#endif

namespace stok {

namespace {
std::atomic<AssertHandler> g_handler{nullptr};
}

AssertHandler setAssertHandler(AssertHandler handler) { return g_handler.exchange(handler); }

bool isDebuggerAttached() {
#if defined(_WIN32)
    return ::IsDebuggerPresent() != FALSE;
#else
    return false;
#endif
}

bool assertFailed(const char *expression, const char *file, int line, std::string message,
                  bool isVerify) {
    const char *kind = isVerify ? "VERIFY" : "ASSERT";
    // file:line is part of the message so it shows up even if a sink drops the source location
    logWrite(stokLogCategoryAssert, LogLevel::Critical, file, line,
             std::format("{} failed: {}({}): ({}) {}", kind, file, line, expression, message));
    logFlush();

    if (const AssertHandler handler = g_handler.load()) {
        handler(AssertFailure{expression, file, line, std::move(message), isVerify});
        return false;
    }
    if (isDebuggerAttached()) {
        return true; // the macro breaks at the failing line
    }
#if defined(_WIN32)
    // no message box or error-reporting dialog: just terminate
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    std::abort();
}

} // namespace stok
