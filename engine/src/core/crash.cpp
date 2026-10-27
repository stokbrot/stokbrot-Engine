#include "stok/core/crash.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
// dbghelp.h must come after windows.h
#include <dbghelp.h>
#include <crtdbg.h>
#include <eh.h>
#include <fstream>
#endif

namespace stok {

STOK_DEFINE_LOG_CATEGORY(Crash, "crash")

namespace {

constexpr size_t REPORT_LOG_LINES = 200;

std::mutex g_configMutex;
CrashConfig g_config;
std::atomic<int64_t> g_handlers{0};
std::atomic<int64_t> g_reports{0};
std::atomic_flag g_crashing = ATOMIC_FLAG_INIT; // a crash inside the crash handler ends the process at once

std::filesystem::path configuredDirectory() {
    std::lock_guard<std::mutex> lock(g_configMutex);
    return g_config.directory;
}

} // namespace

std::filesystem::path crashDirectory() {
    return configuredDirectory();
}

void setCrashDirectory(const std::filesystem::path &directory) {
    std::lock_guard<std::mutex> lock(g_configMutex);
    g_config.directory = directory;
}

void publishCrashStats(FrameStats &out) {
    out.setCounter("crash.handlers", g_handlers.load());
    out.setCounter("crash.reports", g_reports.load());
}

#if defined(_WIN32)

namespace {

LPTOP_LEVEL_EXCEPTION_FILTER g_previousFilter = nullptr; // for example Tracy's own crash handler

std::string utcStamp() {
    SYSTEMTIME t;
    GetSystemTime(&t);
    char text[32];
    std::snprintf(text, sizeof(text), "%04d%02d%02d_%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return text;
}

std::string executableName() {
    wchar_t buffer[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    return std::filesystem::path(buffer).stem().string();
}

std::filesystem::path executableFolder() {
    wchar_t buffer[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    return std::filesystem::path(buffer).parent_path();
}

void writeLogTail(const std::filesystem::path &path, const std::string &reason) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return;
    }
    out << "crash: " << reason << "\n";
    std::vector<LogEntry> entries;
    logHistory(0, entries);
    const size_t first = entries.size() > REPORT_LOG_LINES ? entries.size() - REPORT_LOG_LINES : 0;
    for (size_t i = first; i < entries.size(); ++i) {
        const LogEntry &e = entries[i];
        char time[32];
        std::snprintf(time, sizeof(time), "[%9.3f] ", e.seconds);
        out << time << logLevelName(e.level) << " " << e.category << ": " << e.message << "\n";
    }
}

// Logs, writes the report and ends the process. `info` may be null (terminate, abort, ...): the context of
// this very call is captured instead, which still shows the stack of the code that caused the crash.
[[noreturn]] void reportAndExit(const std::string &reason, EXCEPTION_POINTERS *info, unsigned exitCode) {
    if (g_crashing.test_and_set()) {
        std::_Exit(static_cast<int>(exitCode));
    }
    logWrite(stokLogCategoryCrash, LogLevel::Critical, __FILE__, __LINE__, reason);
    logFlush();

    CrashConfig config;
    {
        std::lock_guard<std::mutex> lock(g_configMutex);
        config = g_config;
    }
    std::error_code ec;
    std::filesystem::create_directories(config.directory, ec);
    const std::string stem = config.programName + "_" + utcStamp();
    const std::filesystem::path dumpPath = config.directory / (stem + ".dmp");

    CONTEXT context = {};
    EXCEPTION_RECORD record = {};
    EXCEPTION_POINTERS fallback = {&record, &context};
    if (!info) {
        RtlCaptureContext(&context);
        record.ExceptionCode = exitCode;
        info = &fallback;
    }
    bool dumped = false;
    HANDLE file = CreateFileW(dumpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION exception = {GetCurrentThreadId(), info, FALSE};
        dumped = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
                                   static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory),
                                   &exception, nullptr, nullptr) != FALSE;
        CloseHandle(file);
    }
    writeLogTail(config.directory / (stem + ".log"), reason);
    if (dumped) {
        g_reports.fetch_add(1);
    }
    std::fprintf(stderr, "%s crashed: %s\nreport: %s\n", config.programName.c_str(), reason.c_str(), dumped ? dumpPath.string().c_str() : "(could not write the dump)");
    std::fflush(stderr);
    if (config.showMessageBox) {
        showFatalMessage(config.programName + " crashed",
                         reason + "\n\nA crash report was saved to:\n" + config.directory.string() + "\n\nPlease send the .dmp and .log files when you report the problem.");
    }
    std::_Exit(static_cast<int>(exitCode));
}

LONG WINAPI onUnhandledException(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record = info->ExceptionRecord;
    const std::string reason = std::format("unhandled exception 0x{:08X} at address {}", record->ExceptionCode,
                                           static_cast<const void *>(record->ExceptionAddress));
    if (g_previousFilter) { // chain first: it may only observe (Tracy) and returns
        g_previousFilter(info);
    }
    reportAndExit(reason, info, record->ExceptionCode);
}

void onTerminate() {
    std::string reason = "std::terminate called";
    if (std::current_exception()) {
        try {
            throw;
        } catch (const std::exception &e) {
            reason = std::string("uncaught C++ exception: ") + e.what();
        } catch (...) {
            reason = "uncaught C++ exception of an unknown type";
        }
    }
    reportAndExit(reason, nullptr, 0xE0000001u);
}

void onAbortSignal(int) {
    reportAndExit("abort() called", nullptr, 0xE0000002u);
}

void onInvalidParameter(const wchar_t *, const wchar_t *, const wchar_t *, unsigned, uintptr_t) {
    reportAndExit("invalid parameter passed to a C runtime function", nullptr, 0xE0000003u);
}

void onPureCall() {
    reportAndExit("pure virtual function called", nullptr, 0xE0000004u);
}

} // namespace

void installCrashHandler(const CrashConfig &config) {
    STOK_PROFILE_ZONE("crash.install");
    {
        std::lock_guard<std::mutex> lock(g_configMutex);
        g_config = config;
        if (g_config.programName.empty()) {
            g_config.programName = executableName();
        }
        if (g_config.directory.empty()) {
            g_config.directory = executableFolder() / "crashes";
        }
    }
    const LPTOP_LEVEL_EXCEPTION_FILTER previous = SetUnhandledExceptionFilter(onUnhandledException);
    if (previous != onUnhandledException) { // calling it twice must not chain to ourselves
        g_previousFilter = previous;
    }
    std::set_terminate(onTerminate);
    std::signal(SIGABRT, onAbortSignal);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT); // our hook reports; no second Windows dialog
    _set_invalid_parameter_handler(onInvalidParameter);
    _set_purecall_handler(onPureCall);
    g_handlers.store(5);
    STOK_LOG_INFO(Crash, "crash reports go to {}", crashDirectory().string());
}

void showFatalMessage(std::string_view title, std::string_view text) {
    char* env = nullptr;
    size_t size = 0;
    _dupenv_s(&env, &size, "STOK_NO_MESSAGEBOX");
    const bool disabled = env && env[0] == '1';
    std::free(env);
    if (disabled) {
        return;
    }
    MessageBoxA(nullptr, std::string(text).c_str(), std::string(title).c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND | MB_TOPMOST);
}

#else

void installCrashHandler(const CrashConfig &config) {
    std::lock_guard<std::mutex> lock(g_configMutex);
    g_config = config;
}

void showFatalMessage(std::string_view, std::string_view) {}

#endif

void installCrashHandler() {
    installCrashHandler(CrashConfig{});
}

namespace {

// noinline and distinct names, so a symbolized stack names the kind
#if defined(_MSC_VER)
#define STOK_NOINLINE __declspec(noinline)
#else
#define STOK_NOINLINE
#endif

STOK_NOINLINE void crashTestAccessViolation() {
    volatile int *nothing = nullptr;
    *nothing = 42;
}

STOK_NOINLINE void crashTestAbort() {
    std::abort();
}

STOK_NOINLINE void crashTestUncaughtException() {
    throw std::runtime_error("crash test: uncaught exception");
}

} // namespace

bool triggerTestCrash(std::string_view kind) {
    if (kind == "access") {
        crashTestAccessViolation();
    } else if (kind == "abort") {
        crashTestAbort();
    } else if (kind == "exception") {
        crashTestUncaughtException();
    }
    return false;
}

} // namespace stok
