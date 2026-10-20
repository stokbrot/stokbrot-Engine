#include "stok/core/assert.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/jobs.hpp"
#include "stok/core/log.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

using stok::JobGroup;
using stok::JobSystem;
using namespace std::chrono_literals;

// 0 + 1 + ... + (n-1)
constexpr uint64_t sumBelow(uint64_t n) { return n * (n - 1) / 2; }

struct RangeLog {
    std::mutex mutex;
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    std::set<uint32_t> threads;
    void add(uint32_t begin, uint32_t end, uint32_t thread) {
        std::lock_guard lock(mutex);
        ranges.emplace_back(begin, end);
        threads.insert(thread);
    }
};

// true if the ranges are disjoint, non-empty and exactly cover [0, count)
bool coversExactly(std::vector<std::pair<uint32_t, uint32_t>> ranges, uint32_t count) {
    std::sort(ranges.begin(), ranges.end());
    uint32_t next = 0;
    for (const auto &[begin, end] : ranges) {
        if (begin != next || end <= begin) {
            return false;
        }
        next = end;
    }
    return next == count;
}

// Visits [0, count): returns how many indices were visited zero or several times, and the sum.
struct VisitResult {
    int64_t wrongVisits = 0;
    uint64_t sum = 0;
};
VisitResult visitAll(JobSystem &jobs, uint32_t count, uint32_t batch) {
    std::vector<std::atomic<uint8_t>> hits(count);
    std::vector<uint64_t> partial(jobs.threadCount(), 0); // one slot per thread: no sharing
    jobs.parallelFor(count, batch, [&](uint32_t begin, uint32_t end, uint32_t thread) {
        for (uint32_t i = begin; i < end; ++i) {
            ++hits[i];
            partial[thread] += i;
        }
    });
    VisitResult result;
    for (const auto &hit : hits) {
        result.wrongVisits += hit.load() == 1 ? 0 : 1;
    }
    for (const uint64_t p : partial) {
        result.sum += p;
    }
    return result;
}

std::vector<std::string> g_failures;
void recordFailure(const stok::AssertFailure &failure) { g_failures.push_back(failure.message); }

} // namespace

TEST_CASE("Jobs: a million items are each visited exactly once and sum correctly") {
    JobSystem jobs;
    const VisitResult result = visitAll(jobs, 1'000'000, 4096);
    CHECK(result.wrongVisits == 0);
    CHECK(result.sum == sumBelow(1'000'000));
}

TEST_CASE("Jobs: threaded and single-threaded results are identical, for many sizes and batch sizes") {
    JobSystem threaded;
    JobSystem inlineJobs(1);
    inlineJobs.setSingleThreaded(true);
    for (const uint32_t count : {0u, 1u, 2u, 3u, 255u, 256u, 257u, 1000u, 4097u, 99'999u, 1'000'000u}) {
        for (const uint32_t batch : {0u, 1u, 7u, 64u, 4096u, 5'000'000u}) {
            CAPTURE(count);
            CAPTURE(batch);
            const VisitResult a = visitAll(threaded, count, batch);
            const VisitResult b = visitAll(inlineJobs, count, batch);
            CHECK(a.wrongVisits == 0);
            CHECK(b.wrongVisits == 0);
            CHECK(a.sum == b.sum);
            CHECK(a.sum == (count == 0 ? 0 : sumBelow(count)));
        }
    }
}

TEST_CASE("Jobs: the ranges are disjoint, cover everything, and thread indices are in range") {
    JobSystem jobs;
    for (const uint32_t count : {1u, 10u, 1000u, 123'457u}) {
        RangeLog log;
        jobs.parallelFor(count, 16, [&](uint32_t begin, uint32_t end, uint32_t thread) { log.add(begin, end, thread); });
        CAPTURE(count);
        CHECK(coversExactly(log.ranges, count));
        for (const uint32_t thread : log.threads) {
            CHECK(thread < jobs.threadCount());
        }
        // batchSize is only a grain-size hint (enkiTS may split a range smaller), so the sizes are not
        // checked; what matters is the exact cover above and that no range is empty or reversed
        for (const auto &[begin, end] : log.ranges) {
            CHECK(end > begin);
            CHECK(end <= count);
        }
    }
}

TEST_CASE("Jobs: single-threaded mode runs in order, exact batch sizes, on thread 0, on the caller") {
    JobSystem jobs;
    jobs.setSingleThreaded(true);
    CHECK(jobs.singleThreaded());

    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    std::set<std::thread::id> callers;
    std::set<uint32_t> indices;
    jobs.parallelFor(10, 4, [&](uint32_t begin, uint32_t end, uint32_t thread) {
        ranges.emplace_back(begin, end);
        callers.insert(std::this_thread::get_id());
        indices.insert(thread);
    });
    using Range = std::pair<uint32_t, uint32_t>;
    CHECK(ranges == std::vector<Range>{{0, 4}, {4, 8}, {8, 10}});
    CHECK(callers == std::set<std::thread::id>{std::this_thread::get_id()});
    CHECK(indices == std::set<uint32_t>{0});

    ranges.clear();
    jobs.parallelFor(5, 100, [&](uint32_t b, uint32_t e, uint32_t) { ranges.emplace_back(b, e); }); // batch > count
    CHECK(ranges == std::vector<Range>{{0, 5}});
    ranges.clear();
    jobs.parallelFor(3, 0, [&](uint32_t b, uint32_t e, uint32_t) { ranges.emplace_back(b, e); }); // batch 0 acts as 1
    CHECK(ranges == std::vector<Range>{{0, 1}, {1, 2}, {2, 3}});
    ranges.clear();
    jobs.parallelFor(0, 4, [&](uint32_t b, uint32_t e, uint32_t) { ranges.emplace_back(b, e); }); // nothing to do
    CHECK(ranges.empty());
}

TEST_CASE("Jobs: an empty parallelFor never calls the function, in both modes") {
    JobSystem jobs;
    int calls = 0;
    jobs.parallelFor(0, 8, [&](uint32_t, uint32_t, uint32_t) { ++calls; });
    jobs.setSingleThreaded(true);
    jobs.parallelFor(0, 8, [&](uint32_t, uint32_t, uint32_t) { ++calls; });
    CHECK(calls == 0);
}

TEST_CASE("Jobs: ranges really run at the same time on different threads") {
    JobSystem jobs;
    if (jobs.threadCount() < 2) {
        MESSAGE("only one hardware thread here: the parallelism check was skipped");
        return;
    }
    // Two ranges that can only both finish if they overlap in time: each waits for the other to start.
    std::atomic<int> started{0};
    std::atomic<bool> timedOut{false};
    RangeLog log;
    jobs.parallelFor(64, 1, [&](uint32_t begin, uint32_t end, uint32_t thread) {
        log.add(begin, end, thread);
        if (begin >= 2) {
            return;
        }
        ++started;
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while (started.load() < 2) {
            if (std::chrono::steady_clock::now() > deadline) {
                timedOut = true;
                return;
            }
            std::this_thread::yield();
        }
    });
    CHECK_FALSE(timedOut);
    CHECK(started == 2);
    CHECK(log.threads.size() >= 2);
}

TEST_CASE("Jobs: a JobGroup runs jobs, can be waited on, and reports its state") {
    JobSystem jobs;
    std::atomic<int> done{0};
    JobGroup group(jobs);
    CHECK(group.isDone()); // nothing added yet
    CHECK(group.pending() == 0);
    group.wait();          // waiting on an empty group returns at once

    for (int i = 0; i < 100; ++i) {
        group.run([&] {
            std::this_thread::sleep_for(100us);
            ++done;
        });
    }
    group.wait();
    CHECK(done == 100);
    CHECK(group.isDone());
    CHECK(group.pending() == 0);

    group.run([&] { ++done; }); // a group can be reused after a wait
    group.wait();
    CHECK(done == 101);
    group.wait(); // and waited on again
}

TEST_CASE("Jobs: pending drops to zero as jobs finish") {
    JobSystem jobs;
    JobGroup group(jobs);
    std::atomic<bool> release{false};
    for (int i = 0; i < 3; ++i) {
        group.run([&] {
            while (!release) {
                std::this_thread::yield();
            }
        });
    }
    if (jobs.threadCount() > 1) {
        CHECK(group.pending() > 0);
        CHECK_FALSE(group.isDone());
    }
    release = true;
    group.wait();
    CHECK(group.pending() == 0);
    CHECK(group.isDone());
}

TEST_CASE("Jobs: a JobGroup destructor waits, so jobs never outlive what they use") {
    JobSystem jobs;
    std::atomic<int> done{0};
    {
        JobGroup group(jobs);
        for (int i = 0; i < 50; ++i) {
            group.run([&] {
                std::this_thread::sleep_for(200us);
                ++done;
            });
        }
        group.parallelFor(1000, 10, [&](uint32_t b, uint32_t e, uint32_t) { done += static_cast<int>(e - b); });
    } // destructor
    CHECK(done == 50 + 1000);
}

TEST_CASE("Jobs: jobs can add more jobs to their own group and wait() covers them") {
    JobSystem jobs;
    std::atomic<int> leaves{0};
    JobGroup group(jobs);
    for (int i = 0; i < 20; ++i) {
        group.run([&] {
            for (int j = 0; j < 10; ++j) {
                group.run([&] { ++leaves; });
            }
        });
    }
    group.wait();
    CHECK(leaves == 200);
}

TEST_CASE("Jobs: a parallelFor inside a job (waiting inside a job) does not deadlock") {
    JobSystem jobs;
    std::vector<uint64_t> sums(64, 0);
    jobs.parallelFor(64, 1, [&](uint32_t begin, uint32_t end, uint32_t) {
        for (uint32_t outer = begin; outer < end; ++outer) {
            std::atomic<uint64_t> inner{0};
            jobs.parallelFor(10'000, 64, [&](uint32_t b, uint32_t e, uint32_t) {
                uint64_t local = 0;
                for (uint32_t i = b; i < e; ++i) {
                    local += i;
                }
                inner += local;
            });
            sums[outer] = inner;
        }
    });
    for (const uint64_t s : sums) {
        CHECK(s == sumBelow(10'000));
    }

    // and three levels deep
    std::atomic<uint64_t> total{0};
    jobs.parallelFor(8, 1, [&](uint32_t, uint32_t, uint32_t) {
        jobs.parallelFor(8, 1, [&](uint32_t, uint32_t, uint32_t) {
            jobs.parallelFor(100, 10, [&](uint32_t b, uint32_t e, uint32_t) { total += e - b; });
        });
    });
    CHECK(total == 8u * 8u * 100u);
}

TEST_CASE("Jobs: stress with random sizes, batch sizes and nesting") {
    JobSystem jobs;
    std::mt19937 random(2024);
    int64_t wrong = 0;
    for (int iteration = 0; iteration < 1000; ++iteration) {
        const uint32_t count = random() % 5000;
        const uint32_t batch = 1 + random() % 100;
        VisitResult result;
        if (iteration % 7 == 0) { // some iterations run inside a job themselves
            jobs.parallelFor(1, 1, [&](uint32_t, uint32_t, uint32_t) { result = visitAll(jobs, count, batch); });
        } else {
            result = visitAll(jobs, count, batch);
        }
        if (result.wrongVisits != 0 || result.sum != (count == 0 ? 0 : sumBelow(count))) {
            ++wrong;
        }
    }
    CHECK(wrong == 0);
}

TEST_CASE("Jobs: the thread count can be chosen, and every count gives the same answer") {
    for (const uint32_t threads : {1u, 2u, 3u, 8u}) {
        JobSystem jobs(threads);
        CAPTURE(threads);
        CHECK(jobs.threadCount() == threads);
        const VisitResult result = visitAll(jobs, 200'000, 100);
        CHECK(result.wrongVisits == 0);
        CHECK(result.sum == sumBelow(200'000));
    }
    JobSystem automatic;
    CHECK(automatic.threadCount() >= 1);
}

TEST_CASE("Jobs: JobGroup works in single-threaded mode too") {
    JobSystem jobs;
    jobs.setSingleThreaded(true);
    JobGroup group(jobs);
    std::vector<int> order;
    group.run([&] { order.push_back(1); });
    group.run([&] { order.push_back(2); });
    group.parallelFor(3, 1, [&](uint32_t b, uint32_t, uint32_t) { order.push_back(10 + static_cast<int>(b)); });
    CHECK(group.isDone()); // everything already ran, inline, in order
    CHECK(order == std::vector<int>{1, 2, 10, 11, 12});
    group.wait();
}

TEST_CASE("Jobs: the single-thread cvar switches the mode at runtime") {
    stok::CVarRegistry registry;
    stok::registerCoreCVars(registry);
    JobSystem jobs;
    stok::bindJobSystemToCVars(jobs, registry);
    CHECK_FALSE(jobs.singleThreaded());

    CHECK(registry.setFromString("jobs.single_threaded", "true", stok::CVarLayer::Runtime, nullptr));
    CHECK(jobs.singleThreaded());
    std::set<std::thread::id> callers;
    jobs.parallelFor(1000, 10, [&](uint32_t, uint32_t, uint32_t thread) {
        callers.insert(std::this_thread::get_id());
        CHECK(thread == 0);
    });
    CHECK(callers.size() == 1);

    CHECK(registry.setFromString("jobs.single_threaded", "false", stok::CVarLayer::Runtime, nullptr));
    CHECK_FALSE(jobs.singleThreaded());
    CHECK(visitAll(jobs, 50'000, 128).wrongVisits == 0);

    // a system bound later picks up the value that is already set
    registry.setFromString("jobs.single_threaded", "true", stok::CVarLayer::Runtime, nullptr);
    JobSystem later;
    stok::bindJobSystemToCVars(later, registry);
    CHECK(later.singleThreaded());
    registry.setFromString("jobs.single_threaded", "false", stok::CVarLayer::Runtime, nullptr);

    CHECK_FALSE(registry.setFromString("jobs.threads", "4", stok::CVarLayer::Runtime, nullptr)); // read-only
    CHECK_FALSE(registry.setFromString("jobs.threads", "-1", stok::CVarLayer::Project, nullptr)); // validated
}

TEST_CASE("Jobs: statistics count parallelFor calls, jobs and batches") {
    JobSystem jobs(2);
    const auto before = jobs.stats();
    CHECK(before.threadCount == 2);
    CHECK_FALSE(before.singleThreaded);

    jobs.parallelFor(100, 100, [](uint32_t, uint32_t, uint32_t) {});
    {
        JobGroup group(jobs);
        group.run([] {});
        group.run([] {});
    }
    jobs.setSingleThreaded(true);
    jobs.parallelFor(10, 5, [](uint32_t, uint32_t, uint32_t) {}); // exactly two ranges, inline
    const auto after = jobs.stats();
    CHECK(after.parallelForCalls - before.parallelForCalls == 2);
    CHECK(after.jobsRun - before.jobsRun == 2);
    CHECK(after.batches - before.batches >= 1 + 2 + 2); // >= 1 range for the first call, 2 jobs, 2 inline ranges
    CHECK(after.singleThreaded);
}

TEST_CASE("Jobs: using the system from a foreign thread is reported, and the work still gets done") {
    JobSystem jobs;
    if (jobs.threadCount() < 2) {
        MESSAGE("single hardware thread: nothing to check");
        return;
    }
    stok::logSetConsoleEnabled(false);
    g_failures.clear();
    const stok::AssertHandler previous = stok::setAssertHandler(recordFailure);

    VisitResult result;
    std::thread foreign([&] { result = visitAll(jobs, 10'000, 100); });
    foreign.join();

    stok::setAssertHandler(previous);
    stok::logSetConsoleEnabled(true);
    CHECK(result.wrongVisits == 0); // fell back to running inline
    CHECK(result.sum == sumBelow(10'000));
    REQUIRE_FALSE(g_failures.empty());
    CHECK(g_failures[0].find("neither its creating thread nor a job") != std::string::npos);
}
