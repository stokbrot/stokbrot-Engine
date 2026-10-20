#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <functional>
#include <memory>

// Job system: a thread pool (one worker per hardware thread minus one; the calling thread works
// too while it waits), parallelFor, and groups of jobs you can wait on. Built on enkiTS, which stays
// out of this header.
//
//   stok::JobSystem jobs;                                    // once, on the main thread
//   jobs.parallelFor(1'000'000, 4096, [&](uint32_t begin, uint32_t end, uint32_t thread) {
//       for (uint32_t i = begin; i < end; ++i) { ... }       // each index is visited exactly once
//   });                                                      // returns when everything is done
//
//   stok::JobGroup group(jobs);                              // a counter you can wait on
//   group.run([] { loadSomething(); });
//   group.parallelFor(count, 256, [&](uint32_t b, uint32_t e, uint32_t t) { ... });
//   group.wait();                                            // helps run jobs while it waits
//
// Rules:
//  * Create the JobSystem on the thread that will mostly use it (the main thread). Call run,
//    parallelFor and wait only from that thread or from inside a job; any other thread is a
//    STOK_VERIFY failure (the work then runs inline on the caller, so nothing is lost).
//  * A job may start more jobs and wait for them (nested parallelFor is fine), but should only
//    wait for jobs it started itself. Jobs must not throw.
//  * `batchSize` is a grain-size hint, not a promise: the scheduler tries to hand out ranges at least
//    that large, but may split them smaller to keep every thread busy, and may hand out larger ones.
//    Only the guarantee that the ranges are disjoint and cover [0, count) can be relied on. (In
//    single-threaded mode the ranges are exactly batchSize long, in order.) The `thread` argument
//    is below threadCount(); use it to index per-thread scratch data, never to change what is computed.
//  * Single-thread fallback: setSingleThreaded(true) (or the cvar jobs.single_threaded) runs every
//    job inline, in order, on the calling thread. Results must be identical; if they are not,
//    the code has a threading bug.

namespace stok {

class CVarRegistry;
class JobSystem;

using JobFn = std::function<void()>;
// Processes the half-open index range [begin, end).
using JobRangeFn = std::function<void(uint32_t begin, uint32_t end, uint32_t threadIndex)>;

struct JobStats {
    int64_t parallelForCalls = 0; // parallelFor calls on the system or on groups
    int64_t jobsRun = 0;          // JobGroup::run calls
    int64_t batches = 0;          // ranges handed to parallelFor functions
    uint32_t threadCount = 1;
    bool singleThreaded = false;
};

class STOK_API JobGroup {
  public:
    explicit JobGroup(JobSystem &system);
    ~JobGroup(); // waits for everything that was added
    JobGroup(const JobGroup &) = delete;
    JobGroup &operator=(const JobGroup &) = delete;

    void run(JobFn job);
    // Like JobSystem::parallelFor but returns at once; wait() or the destructor collects it.
    void parallelFor(uint32_t count, uint32_t batchSize, JobRangeFn fn);

    // Returns when every job added so far (including jobs added by jobs) has finished.
    void wait();
    bool isDone() const;
    int64_t pending() const; // jobs not finished yet (a parallelFor counts as one)

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class STOK_API JobSystem {
  public:
    // threadCount = total threads that run jobs, including the calling thread; 0 = all hardware threads.
    explicit JobSystem(uint32_t threadCount = 0);
    ~JobSystem();
    JobSystem(const JobSystem &) = delete;
    JobSystem &operator=(const JobSystem &) = delete;

    uint32_t threadCount() const;
    bool singleThreaded() const;
    void setSingleThreaded(bool singleThreaded);

    // Runs fn over [0, count) in batches and returns when all of it is done.
    void parallelFor(uint32_t count, uint32_t batchSize, const JobRangeFn &fn);

    JobStats stats() const;

    struct Impl;

  private:
    friend class JobGroup;
    std::unique_ptr<Impl> impl_;
};

// Connects jobs.single_threaded (a cvar of `registry`) to the job system: applies the current value
// and follows every change. The JobSystem must outlive any later change of the cvar.
STOK_API void bindJobSystemToCVars(JobSystem &system, CVarRegistry &registry);

} // namespace stok
