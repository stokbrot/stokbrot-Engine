#include "stok/core/crash.hpp"

#include "stok/core/log.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace stok {

#if defined(_WIN32)

namespace {

LPTOP_LEVEL_EXCEPTION_FILTER g_previousFilter = nullptr; // for example Tracy's own crash handler

LONG WINAPI onUnhandledException(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record = info->ExceptionRecord;
    // logging itself may fail in a corrupted process; this is best effort
    logWrite(stokLogCategoryCore, LogLevel::Critical, __FILE__, __LINE__,
             std::format("unhandled exception 0x{:08X} at address {}", record->ExceptionCode,
                         static_cast<const void *>(record->ExceptionAddress)));
    logFlush();
    if (g_previousFilter) {
        return g_previousFilter(info);
    }
    return EXCEPTION_CONTINUE_SEARCH; // let Windows terminate the process as usual
}

} // namespace

void installCrashHandler() {
    const LPTOP_LEVEL_EXCEPTION_FILTER previous = SetUnhandledExceptionFilter(onUnhandledException);
    if (previous != onUnhandledException) { // calling it twice must not chain to ourselves
        g_previousFilter = previous;
    }
}

#else

void installCrashHandler() {}

#endif

} // namespace stok
