#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace stok {

// Collects per-frame timings, counters and run metadata, and writes them as a JSON file
// (`player --stats out.json`) so a run can be inspected without a screen.
// Schema (schemaVersion 1):
//   { "schemaVersion", "engineVersion", "run": {...metadata}, "frames", "totalTimeMs",
//     "frameTimeMs": { "min", "avg", "max", "p95" }, "counters": {...} }
class STOK_API FrameStats {
  public:
    using RunValue = std::variant<bool, int64_t, double, std::string>;

    struct Summary {
        double minMs = 0.0;
        double avgMs = 0.0;
        double maxMs = 0.0;
        double p95Ms = 0.0; // nearest-rank 95th percentile
    };

    void addFrame(double milliseconds);
    void setCounter(std::string_view name, int64_t value);
    void setRunValue(std::string_view name, RunValue value);

    const std::map<std::string, int64_t> &counters() const { return counters_; }
    int64_t frameCount() const { return static_cast<int64_t>(frameTimesMs_.size()); }
    double totalMs() const;
    Summary summary() const; // all zero when no frame was recorded

    // Writes the JSON file (creating parent folders). Returns false and fills `error` on failure.
    bool writeJson(const std::filesystem::path &path, std::string *error) const;

  private:
    std::vector<double> frameTimesMs_;
    std::map<std::string, int64_t> counters_;
    std::map<std::string, RunValue> run_;
};

} // namespace stok
