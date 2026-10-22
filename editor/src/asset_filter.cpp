#include "asset_filter.hpp"

#include <algorithm>
#include <cctype>

namespace stok::editor {

namespace {

std::string lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

} // namespace

std::string assetFileName(std::string_view path) {
    const size_t slash = path.find_last_of('/');
    return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

std::vector<const AssetRecord *> filterAssets(const std::vector<AssetRecord> &records, std::string_view text, std::optional<AssetType> type) {
    const std::string needle = lower(text);
    std::vector<const AssetRecord *> out;
    for (const AssetRecord &record : records) {
        if (type && record.type != *type) {
            continue;
        }
        if (!needle.empty() && lower(assetFileName(record.path)).find(needle) == std::string::npos) {
            continue;
        }
        out.push_back(&record);
    }
    return out;
}

} // namespace stok::editor
