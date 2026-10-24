#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace stok {

class FrameStats;

// Task 10.0: a ring buffer of the newest frames' timings (CPU frame, GPU per pass, draws, triangles) with percentiles.
// Feeds `perf.*` in --stats, the in-game overlay and the editor's Performance panel. Not thread safe: call from the main loop.
class STOK_API PerfRecorder {
  public:
    struct PassSample {
        std::string name;
        double ms = 0.0;
    };
    struct Sample {
        double cpuMs = 0.0;
        double gpuMs = 0.0; // sum of the passes
        int64_t draws = 0;
        int64_t triangles = 0;
        std::vector<PassSample> passes;
    };
    struct Percentiles {
        double p50 = 0.0;
        double p95 = 0.0;
        double p99 = 0.0;
        double max = 0.0;
        double avg = 0.0;
    };

    explicit PerfRecorder(size_t capacity = 600);

    void addFrame(Sample sample);
    void clear();
    size_t size() const { return count_; }
    size_t capacity() const { return samples_.size(); }
    int64_t totalFrames() const { return total_; }
    const Sample &at(size_t index) const; // 0 = oldest kept

    Percentiles cpu() const;
    Percentiles gpu() const;
    Percentiles pass(const std::string &name) const;
    std::vector<std::string> passNames() const; // in the order first seen
    double averageDraws() const;
    double averageTriangles() const;

    // perf.frames, perf.draws, perf.triangles (averages) and perf.cpu / perf.gpu / perf.pass.<name> with .p50Us .p95Us .p99Us .maxUs .avgUs
    void publishStats(FrameStats &stats) const;

    static Percentiles percentiles(std::vector<double> values); // nearest rank; all zero when empty

  private:
    std::vector<Sample> samples_;
    size_t head_ = 0; // next slot to write
    size_t count_ = 0;
    int64_t total_ = 0;
    std::vector<std::string> passNames_;
};

} // namespace stok
