// Measures what the job system buys. Not a unit test: timings vary from machine to machine.
//   stok_jobs_benchmark [--items N] [--repeat R] [--quick]
// Every threaded result is checked against a plain single-threaded loop; the exit code is 1 if
// any result differs. In a build with Tracy, each run is a zone and a frame, so a connected
// profiler shows all cores busy during a parallelFor.

#include "stok/core/jobs.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

// Integer work, so every ordering of the additions gives exactly the same sum.
uint64_t workItem(uint32_t index, uint32_t rounds) {
    uint64_t x = index * 2654435761u + 12345u;
    for (uint32_t r = 0; r < rounds; ++r) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
    }
    return x >> 11;
}

struct Workload {
    const char *name;
    uint32_t rounds;    // work per item
    uint32_t batchSize;
};

double medianMs(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

} // namespace

int main(int argc, char **argv) {
    uint32_t items = 1'000'000;
    int repeat = 5;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--items") == 0 && i + 1 < argc) {
            items = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--repeat") == 0 && i + 1 < argc) {
            repeat = std::max(1, std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--quick") == 0) {
            items = 20'000;
            repeat = 1;
        } else {
            std::fprintf(stderr, "usage: stok_jobs_benchmark [--items N] [--repeat R] [--quick]\n");
            return 2;
        }
    }

    stok::logSetCategoryLevel("jobs", stok::LogLevel::Warn, nullptr); // keep mode-switch messages out of the table
    const uint32_t hardwareThreads = [] { stok::JobSystem probe(0); return probe.threadCount(); }();
    std::printf("job system benchmark: %u items, median of %d run(s), %u hardware thread(s)\n\n", items, repeat,
                hardwareThreads);

    const Workload workloads[] = {{"light (4 rounds/item)", 4, 4096}, {"heavy (200 rounds/item)", 200, 256}};
    bool allCorrect = true;

    for (const Workload &workload : workloads) {
        // the reference: a plain loop, no job system at all
        uint64_t expected = 0;
        std::vector<double> plainTimes;
        for (int run = 0; run < repeat; ++run) {
            const auto start = Clock::now();
            uint64_t sum = 0;
            for (uint32_t i = 0; i < items; ++i) {
                sum += workItem(i, workload.rounds);
            }
            plainTimes.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
            expected = sum;
        }
        const double plainMs = medianMs(plainTimes);

        std::printf("%s\n  %-22s %9s %9s %11s %9s\n", workload.name, "configuration", "ms", "speedup", "efficiency",
                    "correct");
        std::printf("  %-22s %9.2f %9s %11s %9s\n", "plain loop (no jobs)", plainMs, "1.00x", "-", "-");

        std::vector<uint32_t> threadCounts = {1, 2, 4, 6, 8, hardwareThreads};
        std::sort(threadCounts.begin(), threadCounts.end());
        threadCounts.erase(std::unique(threadCounts.begin(), threadCounts.end()), threadCounts.end());

        for (const bool singleThreadedMode : {true, false}) {
            for (const uint32_t threads : threadCounts) {
                if (singleThreadedMode && threads != 1) {
                    continue; // the inline fallback does not depend on the thread count
                }
                if (threads > hardwareThreads) {
                    continue;
                }
                stok::JobSystem jobs(threads);
                jobs.setSingleThreaded(singleThreadedMode);
                bool correct = true;
                std::vector<double> times;
                for (int run = 0; run < repeat + 1; ++run) { // the first run warms the thread pool up
                    std::vector<uint64_t> partial(jobs.threadCount(), 0);
                    const auto start = Clock::now();
                    {
                        STOK_PROFILE_ZONE("benchmark run");
                        jobs.parallelFor(items, workload.batchSize, [&](uint32_t begin, uint32_t end, uint32_t thread) {
                            uint64_t local = 0;
                            for (uint32_t i = begin; i < end; ++i) {
                                local += workItem(i, workload.rounds);
                            }
                            partial[thread] += local;
                        });
                    }
                    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
                    STOK_PROFILE_FRAME();
                    uint64_t sum = 0;
                    for (const uint64_t p : partial) {
                        sum += p;
                    }
                    correct = correct && sum == expected;
                    if (run > 0) {
                        times.push_back(ms);
                    }
                }
                allCorrect = allCorrect && correct;
                const double ms = medianMs(times);
                char label[64];
                std::snprintf(label, sizeof label, singleThreadedMode ? "jobs, single-threaded mode" : "jobs, %u thread(s)", threads);
                char speedup[16];
                std::snprintf(speedup, sizeof speedup, "%.2fx", plainMs / ms);
                char efficiency[16];
                std::snprintf(efficiency, sizeof efficiency, "%.0f%%", singleThreadedMode ? 100.0 * plainMs / ms : 100.0 * plainMs / ms / threads);
                std::printf("  %-22s %9.2f %9s %11s %9s\n", label, ms, speedup, efficiency, correct ? "yes" : "NO");
            }
        }
        std::printf("\n");
    }

    std::printf(allCorrect ? "all results match the plain loop\n" : "MISMATCH: a threaded result differs from the plain loop\n");
    return allCorrect ? 0 : 1;
}
