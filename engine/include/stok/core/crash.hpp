#pragma once

#include "stok/core/export.hpp"

namespace stok {

// Installs a handler for unhandled exceptions (access violations, ...) that logs the exception
// code and address at critical level and flushes the log before the process dies. Call once at
// program start. Minidumps are added in Task 12.3.
STOK_API void installCrashHandler();

} // namespace stok
