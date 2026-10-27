#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace stok {

class FrameStats;

struct CrashConfig {
    std::filesystem::path directory; // where reports go; empty = "crashes" next to the executable
    std::string programName;         // names the report files; empty = the executable's name
    bool showMessageBox = true;      // tell the user where the report is (off for headless and test runs)
};

// Installs the crash hooks (Task 12.3): unhandled SEH exceptions (access violations, ...), uncaught C++
// exceptions (std::terminate), abort(), invalid CRT parameters and pure virtual calls. Each one logs, then
// writes <directory>/<program>_<UTC time>.dmp (a minidump) and a .log with the last log lines, shows a
// message box (if enabled) and ends the process. Call once at program start; calling again replaces the
// configuration.
STOK_API void installCrashHandler(const CrashConfig &config);
STOK_API void installCrashHandler(); // default configuration

// Moves the report folder once the user mount exists (before that the executable's folder is used).
STOK_API void setCrashDirectory(const std::filesystem::path &directory);
STOK_API std::filesystem::path crashDirectory();

// Shows an error box (Windows only; a no-op elsewhere and when message boxes are disabled with the environment variable STOK_NO_MESSAGEBOX=1).
STOK_API void showFatalMessage(std::string_view title, std::string_view text);

// Test hook (`stok_player --crash-test`): provokes a crash of the given kind: "access", "abort" or "exception".
// Returns false for an unknown kind; otherwise it does not return.
STOK_API bool triggerTestCrash(std::string_view kind);

STOK_API void publishCrashStats(FrameStats &out); // crash.handlers (number of hooks installed), crash.reports (reports written)

} // namespace stok
