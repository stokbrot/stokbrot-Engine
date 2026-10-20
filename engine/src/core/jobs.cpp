#include "stok/core/jobs.hpp"

#include "stok/core/assert.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <TaskScheduler.h> // enkiTS

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

STOK_DEFINE_LOG_CATEGORY(Jobs, "jobs")

namespace stok {

struct JobSystem::Impl {
    enki::TaskScheduler scheduler;
    uint32_t threadCount = 1;
    std::atomic<bool> singleThreaded{false};
    std::atomic<int64_t> parallelForCalls{0};
    std::atomic<int64_t> jobsRun{0};
    std::atomic<int64_t> batches{0};

    // enkiTS only allows the thread that created the scheduler, and its own worker threads, to add and wait
    bool callerMaySubmit() const { return scheduler.GetThreadNum() != enki::NO_THREAD_NUM; }
};

namespace {

// One enkiTS task set running a std::function over index ranges (count 1 = a single job).
class FunctionTask final : public enki::ITaskSet {
  public:
    FunctionTask(uint32_t count, uint32_t batchSize, JobRangeFn fn, std::atomic<int64_t> *batchCounter)
        : enki::ITaskSet(count, batchSize), fn_(std::move(fn)), batchCounter_(batchCounter) {}

    void ExecuteRange(enki::TaskSetPartition range, uint32_t threadIndex) override {
        STOK_PROFILE_ZONE("job batch");
        ++*batchCounter_;
        fn_(range.start, range.end, threadIndex);
    }

  private:
    JobRangeFn fn_;
    std::atomic<int64_t> *batchCounter_;
};

// In single-thread mode (or when the caller must not talk to the scheduler): ranges in order, here.
void runInline(JobSystem::Impl &system, uint32_t count, uint32_t batchSize, const JobRangeFn &fn) {
    for (uint32_t begin = 0; begin < count;) {
        const uint32_t end = (count - begin > batchSize) ? begin + batchSize : count;
        ++system.batches;
        fn(begin, end, 0);
        begin = end;
    }
}

// Checks the calling thread; a foreign thread gets the inline fallback after a reported failure.
bool canDispatch(JobSystem::Impl &system) {
    const bool allowed = system.callerMaySubmit();
    STOK_VERIFY(allowed, "the job system was used from a thread that is neither its creating thread nor a job; "
                         "running the work inline instead");
    return allowed;
}

} // namespace

// --- JobGroup -----------------------------------------------------------------------------------

struct JobGroup::Impl {
    explicit Impl(JobSystem::Impl &s) : system(s) {}
    JobSystem::Impl &system;
    mutable std::mutex mutex; // jobs may add to their own group from worker threads
    std::vector<std::unique_ptr<FunctionTask>> tasks;
};

JobGroup::JobGroup(JobSystem &system) : impl_(std::make_unique<Impl>(*system.impl_)) {}

JobGroup::~JobGroup() { wait(); }

void JobGroup::run(JobFn job) {
    JobSystem::Impl &system = impl_->system;
    ++system.jobsRun;
    if (system.singleThreaded || !canDispatch(system)) {
        STOK_PROFILE_ZONE("job (inline)");
        job();
        return;
    }
    auto task = std::make_unique<FunctionTask>(
        1, 1, [job = std::move(job)](uint32_t, uint32_t, uint32_t) { job(); }, &system.batches);
    FunctionTask *raw = task.get();
    {
        std::lock_guard lock(impl_->mutex);
        impl_->tasks.push_back(std::move(task));
    }
    system.scheduler.AddTaskSetToPipe(raw);
}

void JobGroup::parallelFor(uint32_t count, uint32_t batchSize, JobRangeFn fn) {
    if (count == 0) {
        return;
    }
    batchSize = std::max<uint32_t>(batchSize, 1);
    JobSystem::Impl &system = impl_->system;
    ++system.parallelForCalls;
    if (system.singleThreaded || !canDispatch(system)) {
        runInline(system, count, batchSize, fn);
        return;
    }
    auto task = std::make_unique<FunctionTask>(count, batchSize, std::move(fn), &system.batches);
    FunctionTask *raw = task.get();
    {
        std::lock_guard lock(impl_->mutex);
        impl_->tasks.push_back(std::move(task));
    }
    system.scheduler.AddTaskSetToPipe(raw);
}

void JobGroup::wait() {
    JobSystem::Impl &system = impl_->system;
    size_t next = 0;
    for (;;) {
        FunctionTask *task = nullptr;
        {
            std::lock_guard lock(impl_->mutex);
            if (next >= impl_->tasks.size()) {
                impl_->tasks.clear(); // everything is finished: release the task objects
                return;
            }
            task = impl_->tasks[next].get();
        }
        if (system.callerMaySubmit()) {
            system.scheduler.WaitforTask(task); // this thread runs jobs while it waits
        } else {
            STOK_VERIFY(false, "JobGroup::wait() was called from a thread that is neither the job system's "
                               "creating thread nor a job");
            while (!task->GetIsComplete()) {
                std::this_thread::yield();
            }
        }
        ++next; // jobs added meanwhile (by jobs) are picked up by the next loop round
    }
}

bool JobGroup::isDone() const { return pending() == 0; }

int64_t JobGroup::pending() const {
    std::lock_guard lock(impl_->mutex);
    int64_t pending = 0;
    for (const auto &task : impl_->tasks) {
        pending += task->GetIsComplete() ? 0 : 1;
    }
    return pending;
}

// --- JobSystem ----------------------------------------------------------------------------------

JobSystem::JobSystem(uint32_t threadCount) : impl_(std::make_unique<Impl>()) {
    impl_->threadCount = std::max<uint32_t>(1, threadCount != 0 ? threadCount : enki::GetNumHardwareThreads());
    impl_->scheduler.Initialize(impl_->threadCount); // the calling thread is thread 0
    STOK_LOG_DEBUG(Jobs, "job system started with {} thread(s) (hardware: {})", impl_->threadCount,
                   enki::GetNumHardwareThreads());
}

JobSystem::~JobSystem() { impl_->scheduler.WaitforAllAndShutdown(); }

uint32_t JobSystem::threadCount() const { return impl_->threadCount; }

bool JobSystem::singleThreaded() const { return impl_->singleThreaded.load(); }

void JobSystem::setSingleThreaded(bool singleThreaded) {
    if (impl_->singleThreaded.exchange(singleThreaded) != singleThreaded) {
        STOK_LOG_INFO(Jobs, "single-threaded job mode {}", singleThreaded ? "on" : "off");
    }
}

void JobSystem::parallelFor(uint32_t count, uint32_t batchSize, const JobRangeFn &fn) {
    JobGroup group(*this);
    group.parallelFor(count, batchSize, fn);
    group.wait();
}

JobStats JobSystem::stats() const {
    return {impl_->parallelForCalls.load(), impl_->jobsRun.load(), impl_->batches.load(), impl_->threadCount,
            impl_->singleThreaded.load()};
}

void bindJobSystemToCVars(JobSystem &system, CVarRegistry &registry) {
    const std::optional<CVarInfo> cvar = registry.info("jobs.single_threaded");
    STOK_VERIFY(cvar.has_value(), "jobs.single_threaded is not registered (call registerCoreCVars first)");
    if (!cvar) {
        return;
    }
    system.setSingleThreaded(std::get<bool>(cvar->value));
    registry.onChange("jobs.single_threaded",
                      [&system](const CVarValue &value) { system.setSingleThreaded(std::get<bool>(value)); });
}

} // namespace stok
