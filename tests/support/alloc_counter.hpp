#pragma once

#include <cstdint>

// Counts heap allocations (global operator new) made by the CALLING THREAD. Other threads, such as
// the Tracy profiler thread, do not disturb the count. Only the test executable replaces
// operator new; the engine itself does not.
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
