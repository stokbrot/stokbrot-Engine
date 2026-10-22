#include "console_filter.hpp"

#include <algorithm>
#include <cctype>

namespace stok::editor {

bool containsNoCase(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) {
        return true;
    }
    const auto found = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                                   [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
    return found != haystack.end();
}

std::vector<size_t> filterLog(const std::vector<LogEntry> &entries, LogLevel minimum, std::string_view category, std::string_view text) {
    std::vector<size_t> result;
    for (size_t i = 0; i < entries.size(); ++i) {
        const LogEntry &entry = entries[i];
        if (entry.level < minimum || (!category.empty() && entry.category != category)) {
            continue;
        }
        if (containsNoCase(entry.message, text) || containsNoCase(entry.category, text)) {
            result.push_back(i);
        }
    }
    return result;
}

std::vector<const CVarInfo *> filterCVars(const std::vector<CVarInfo> &cvars, std::string_view text) {
    std::vector<const CVarInfo *> result;
    for (const CVarInfo &info : cvars) {
        if (containsNoCase(info.name, text) || containsNoCase(info.description, text)) {
            result.push_back(&info);
        }
    }
    return result;
}

} // namespace stok::editor
