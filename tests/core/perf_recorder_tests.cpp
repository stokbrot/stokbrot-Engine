#include "stok/core/frame_stats.hpp"
#include "stok/core/perf_recorder.hpp"

#include <doctest/doctest.h>

using stok::PerfRecorder;

namespace {
PerfRecorder::Sample sample(double cpu, double gpu) {
    PerfRecorder::Sample s;
    s.cpuMs = cpu;
    s.gpuMs = gpu;
    s.draws = 10;
    s.triangles = 100;
    s.passes = {{"scene", gpu}};
    return s;
}
} // namespace

TEST_CASE("PerfRecorder percentiles use the nearest rank") {
    PerfRecorder rec(200);
    for (int i = 1; i <= 100; ++i) {
        rec.addFrame(sample(i, i * 2.0));
    }
    const PerfRecorder::Percentiles cpu = rec.cpu();
    CHECK(cpu.p50 == doctest::Approx(50.0));
    CHECK(cpu.p95 == doctest::Approx(95.0));
    CHECK(cpu.p99 == doctest::Approx(99.0));
    CHECK(cpu.max == doctest::Approx(100.0));
    CHECK(rec.gpu().max == doctest::Approx(200.0));
    CHECK(rec.pass("scene").p50 == doctest::Approx(100.0));
    CHECK(PerfRecorder::percentiles({}).max == 0.0);
}

TEST_CASE("PerfRecorder keeps only the newest frames") {
    PerfRecorder rec(4);
    for (int i = 1; i <= 10; ++i) {
        rec.addFrame(sample(i, 0.0));
    }
    CHECK(rec.size() == 4);
    CHECK(rec.totalFrames() == 10);
    CHECK(rec.at(0).cpuMs == doctest::Approx(7.0));
    CHECK(rec.at(3).cpuMs == doctest::Approx(10.0));
    CHECK(rec.cpu().max == doctest::Approx(10.0));
}

TEST_CASE("PerfRecorder publishes perf counters in microseconds") {
    PerfRecorder rec(8);
    rec.addFrame(sample(2.0, 4.0));
    stok::FrameStats stats;
    rec.publishStats(stats);
    CHECK(stats.counters().at("perf.cpu.p50Us") == 2000);
    CHECK(stats.counters().at("perf.gpu.maxUs") == 4000);
    CHECK(stats.counters().at("perf.pass.scene.p95Us") == 4000);
    CHECK(stats.counters().at("perf.frames") == 1);
    CHECK(stats.counters().at("perf.draws") == 10);
}
