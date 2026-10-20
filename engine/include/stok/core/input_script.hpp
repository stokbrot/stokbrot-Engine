#pragma once

#include "stok/core/export.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>

namespace stok {

// A scripted input file for headless runs: `{ "events": [ ... ] }`.
// For now it is only loaded and validated; executing the events is Task 1.8.
class STOK_API InputScript {
  public:
    // Returns nullopt and fills `error` (file path included) if the file is missing, is not
    // valid JSON, or has no "events" array.
    static std::optional<InputScript> load(const std::filesystem::path &path, std::string *error);

    size_t eventCount() const { return eventCount_; }

  private:
    size_t eventCount_ = 0;
};

} // namespace stok
