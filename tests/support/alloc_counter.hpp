#pragma once

#include <cstdint>

// Counts heap allocations (global operator new) made by the CALLING THREAD. Other threads, such as
// the Tracy profiler thread, do not disturb the count. The test executable replaces operator new for
// its own calls and the engine library does the same for its own (STOK_COUNT_ALLOCATIONS, decision 060);
// the count is the sum of both.
//
//   AllocationScope scope;
//   ...code under test...
//   CHECK(scope.count() == 0);

namespace stok::test {

int64_t threadAllocationCount(); // allocations by this thread since it started

class AllocationScope {
  public:
    AllocationScope() : start_(threadAllocationCount()) {}
    int64_t count() const { return threadAllocationCount() - start_; }

  private:
    int64_t start_;
};

} // namespace stok::test
