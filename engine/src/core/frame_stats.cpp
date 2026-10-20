#include "stok/core/frame_stats.hpp"

#include "stok/core/profile.hpp"
#include "stok/core/version.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <numeric>

namespace stok {

void FrameStats::addFrame(double milliseconds) { frameTimesMs_.push_back(milliseconds); }

void FrameStats::setCounter(std::string_view name, int64_t value) {
    counters_[std::string(name)] = value;
}

void FrameStats::setRunValue(std::string_view name, RunValue value) {
    run_[std::string(name)] = std::move(value);
}

double FrameStats::totalMs() const {
    return std::accumulate(frameTimesMs_.begin(), frameTimesMs_.end(), 0.0);
}

FrameStats::Summary FrameStats::summary() const {
    Summary result;
    if (frameTimesMs_.empty()) {
        return result;
    }
    std::vector<double> sorted = frameTimesMs_;
    std::sort(sorted.begin(), sorted.end());
    result.minMs = sorted.front();
    result.maxMs = sorted.back();
    result.avgMs = totalMs() / static_cast<double>(sorted.size());
    // nearest rank: the smallest value with at least 95% of the samples at or below it
    const auto rank = static_cast<size_t>(std::ceil(0.95 * static_cast<double>(sorted.size())));
    result.p95Ms = sorted[rank - 1];
    return result;
}

bool FrameStats::writeJson(const std::filesystem::path &path, std::string *error) const {
    STOK_PROFILE_ZONE("FrameStats::writeJson");
    auto fail = [&](const std::string &message) {
        if (error) {
            *error = message;
        }
        return false;
    };

    nlohmann::json run = nlohmann::json::object();
    for (const auto &[name, value] : run_) {
        std::visit([&](const auto &v) { run[name] = v; }, value);
    }
    const Summary s = summary();
    const nlohmann::json document = {
        {"schemaVersion", 1},
        {"engineVersion", engineVersion()},
        {"run", run},
        {"frames", frameCount()},
        {"totalTimeMs", totalMs()},
        {"frameTimeMs", {{"min", s.minMs}, {"avg", s.avgMs}, {"max", s.maxMs}, {"p95", s.p95Ms}}},
        {"counters", counters_},
    };

    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return fail("cannot create folder " + path.parent_path().string() + ": " + ec.message());
        }
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        return fail("cannot open " + path.string() + " for writing");
    }
    file << document.dump(2) << '\n';
    file.flush();
    if (!file) {
        return fail("failed while writing " + path.string());
    }
    return true;
}

} // namespace stok
