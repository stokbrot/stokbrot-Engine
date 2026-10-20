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

LONG WINAPI onUnhandledException(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record = info->ExceptionRecord;
    // logging itself may fail in a corrupted process; this is best effort
    logWrite(stokLogCategoryCore, LogLevel::Critical, __FILE__, __LINE__,
             std::format("unhandled exception 0x{:08X} at address {}", record->ExceptionCode,
                         static_cast<const void *>(record->ExceptionAddress)));
    logFlush();
    return EXCEPTION_CONTINUE_SEARCH; // let Windows terminate the process as usual
}

} // namespace

void installCrashHandler() { SetUnhandledExceptionFilter(onUnhandledException); }

#else

void installCrashHandler() {}

#endif

} // namespace stok
