#include "stok/core/perf_recorder.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>

namespace stok {

PerfRecorder::PerfRecorder(size_t capacity) : samples_(std::max<size_t>(capacity, 1)) {}

void PerfRecorder::addFrame(Sample sample) {
    STOK_PROFILE_ZONE("PerfRecorder::addFrame");
    for (const PassSample &pass : sample.passes) {
        if (std::find(passNames_.begin(), passNames_.end(), pass.name) == passNames_.end()) {
            passNames_.push_back(pass.name);
        }
    }
    samples_[head_] = std::move(sample);
    head_ = (head_ + 1) % samples_.size();
    count_ = std::min(count_ + 1, samples_.size());
    ++total_;
}

void PerfRecorder::clear() {
    head_ = 0;
    count_ = 0;
    total_ = 0;
    passNames_.clear();
}

const PerfRecorder::Sample &PerfRecorder::at(size_t index) const {
    const size_t oldest = (head_ + samples_.size() - count_) % samples_.size();
    return samples_[(oldest + index) % samples_.size()];
}

PerfRecorder::Percentiles PerfRecorder::percentiles(std::vector<double> values) {
    Percentiles result;
    if (values.empty()) {
        return result;
    }
    std::sort(values.begin(), values.end());
    const auto rank = [&](double fraction) {
        const auto r = static_cast<size_t>(std::ceil(fraction * static_cast<double>(values.size())));
        return values[std::clamp<size_t>(r, 1, values.size()) - 1];
    };
    result.p50 = rank(0.50);
    result.p95 = rank(0.95);
    result.p99 = rank(0.99);
    result.max = values.back();
    result.avg = std::accumulate(values.begin(), values.end(), 0.0) / static_cast<double>(values.size());
    return result;
}

PerfRecorder::Percentiles PerfRecorder::cpu() const {
    std::vector<double> values;
    for (size_t i = 0; i < count_; ++i) {
        values.push_back(at(i).cpuMs);
    }
    return percentiles(std::move(values));
}

PerfRecorder::Percentiles PerfRecorder::gpu() const {
    std::vector<double> values;
    for (size_t i = 0; i < count_; ++i) {
        values.push_back(at(i).gpuMs);
    }
    return percentiles(std::move(values));
}

PerfRecorder::Percentiles PerfRecorder::pass(const std::string &name) const {
    std::vector<double> values;
    for (size_t i = 0; i < count_; ++i) {
        double ms = 0.0;
        for (const PassSample &p : at(i).passes) {
            if (p.name == name) {
                ms = p.ms;
            }
        }
        values.push_back(ms);
    }
    return percentiles(std::move(values));
}

std::vector<std::string> PerfRecorder::passNames() const { return passNames_; }

double PerfRecorder::averageDraws() const {
    double sum = 0.0;
    for (size_t i = 0; i < count_; ++i) {
        sum += static_cast<double>(at(i).draws);
    }
    return count_ > 0 ? sum / static_cast<double>(count_) : 0.0;
}

double PerfRecorder::averageTriangles() const {
    double sum = 0.0;
    for (size_t i = 0; i < count_; ++i) {
        sum += static_cast<double>(at(i).triangles);
    }
    return count_ > 0 ? sum / static_cast<double>(count_) : 0.0;
}

void PerfRecorder::publishStats(FrameStats &stats) const {
    const auto put = [&](const std::string &prefix, const Percentiles &p) {
        const auto us = [](double ms) { return static_cast<int64_t>(std::llround(ms * 1000.0)); };
        stats.setCounter(prefix + ".p50Us", us(p.p50));
        stats.setCounter(prefix + ".p95Us", us(p.p95));
        stats.setCounter(prefix + ".p99Us", us(p.p99));
        stats.setCounter(prefix + ".maxUs", us(p.max));
        stats.setCounter(prefix + ".avgUs", us(p.avg));
    };
    stats.setCounter("perf.frames", static_cast<int64_t>(count_));
    stats.setCounter("perf.draws", static_cast<int64_t>(std::llround(averageDraws())));
    stats.setCounter("perf.triangles", static_cast<int64_t>(std::llround(averageTriangles())));
    put("perf.cpu", cpu());
    put("perf.gpu", gpu());
    for (const std::string &name : passNames_) {
        put(std::format("perf.pass.{}", name), pass(name));
    }
}

} // namespace stok
