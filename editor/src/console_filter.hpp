#pragma once

#include "stok/core/cvar.hpp"
#include "stok/core/log.hpp"

#include <string_view>
#include <vector>

namespace stok::editor {

// True if `haystack` contains `needle`, ignoring case; an empty needle matches everything.
bool containsNoCase(std::string_view haystack, std::string_view needle);

// The indices of the entries that are at least `minimum`, in `category` (empty = every category) and whose category or message contains `text`
// (case-insensitive; empty = all), in the order they are in.
std::vector<size_t> filterLog(const std::vector<LogEntry> &entries, LogLevel minimum, std::string_view category, std::string_view text);

// The cvars whose name or description contains `text`, in the order they are in.
std::vector<const CVarInfo *> filterCVars(const std::vector<CVarInfo> &cvars, std::string_view text);

} // namespace stok::editor
