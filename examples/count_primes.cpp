// Counts primes below a limit by splitting the range across the pool.
//   taskrt_count_primes 5000000

#include <atomic>
#include <cstdio>
#include <cstdlib>

#include "taskrt/thread_pool.hpp"

namespace {

bool is_prime(long n) {
    if (n < 2) {
        return false;
    }
    if (n % 2 == 0) {
        return n == 2;
    }
    for (long d = 3; d * d <= n; d += 2) {
        if (n % d == 0) {
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    const long limit = argc > 1 ? std::atol(argv[1]) : 2'000'000;
    taskrt::ThreadPool pool;
    std::atomic<long> count{0};

    taskrt::parallel_for(pool, 0L, limit, [&](long n) {
        if (is_prime(n)) {
            count.fetch_add(1, std::memory_order_relaxed);
        }
    });

    const auto s = pool.stats();
    std::printf("%ld primes below %ld, using %zu threads and %zu tasks\n", count.load(), limit,
                pool.thread_count(), s.completed);
    return 0;
}
