#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace stok {

class PerfRecorder;

// Task 10.0: a named benchmark (`stok_player --benchmark NAME`), read from engine_assets/bench/NAME.json:
//   { "description", "scene" (optional, a project:// path), "input_script" (optional, a file next to the benchmark),
//     "frames", "warmup", "fixed_dt" (seconds, default 1/60), "cvars": { "render.width": 1920, ... } }
// `frames` counts the warmup frames too; the recorder is cleared when the warmup ends, so the results cover frames - warmup frames.
struct BenchmarkSpec {
    std::string name;
    std::string description;
    std::string scene;
    std::filesystem::path inputScript; // absolute, empty = none
    int64_t frames = 600;
    int64_t warmup = 60;
    double fixedDt = 1.0 / 60.0;
    std::vector<std::pair<std::string, std::string>> cvars; // as --set strings, in file order
};

STOK_API bool loadBenchmark(const std::filesystem::path &file, BenchmarkSpec *spec, std::string *error);

// Writes the result (schemaVersion 1): { "benchmark", "device", "frames" (measured), "warmup", "width", "height", "cpuMs": {p50,p95,p99,max,avg},
// "gpuMs": {...}, "passesMs": { name: {...} }, "draws", "triangles" }, all times in milliseconds.
STOK_API bool writeBenchmarkResult(const std::filesystem::path &file, const BenchmarkSpec &spec, const PerfRecorder &recorder,
                                   const std::string &device, uint32_t width, uint32_t height, std::string *error);

} // namespace stok
