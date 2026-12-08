// Measures speedup as threads are added, with an optional shared lock.
//
// Work done under one mutex can't overlap with other work under that mutex, so if a fraction
// f of all work holds the lock, wall time is at least f x (single-thread time). That caps the
// speedup at 1/f however many threads you add: the same limit Amdahl's law gives for a serial
// fraction f. The "bound" column prints min(threads, 1/f).
//
//   taskrt_bench                       # defaults: 64 tasks, no lock
//   taskrt_bench --lock 0.2            # each task spends 20% of its work holding one mutex
//   taskrt_bench --tasks 128 --work 4000000 --max-threads 16

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <mutex>
#include <string>
#include <vector>

#include "taskrt/thread_pool.hpp"

namespace {

struct Options {
    int tasks = 64;
    std::uint64_t work = 2'000'000;  // loop iterations per task
    double lock_fraction = 0.0;      // share of each task done while holding the global mutex
    int max_threads = 0;             // 0 means hardware threads
};

std::uint64_t spin(std::uint64_t iterations, std::uint64_t seed) {
    std::uint64_t x = seed;
    for (std::uint64_t i = 0; i < iterations; ++i) {
        x = x * 6364136223846793005ULL + 1442695040888963407ULL;  // LCG step: cheap, not optimizable away
    }
    return x;
}

double run(int threads, const Options& opt) {
    std::mutex shared;
    const auto locked = static_cast<std::uint64_t>(static_cast<double>(opt.work) * opt.lock_fraction);
    const std::uint64_t unlocked = opt.work - locked;

    const auto start = std::chrono::steady_clock::now();
    {
        taskrt::ThreadPool pool(static_cast<std::size_t>(threads));
        std::vector<std::future<std::uint64_t>> results;
        results.reserve(static_cast<std::size_t>(opt.tasks));
        for (int t = 0; t < opt.tasks; ++t) {
            results.push_back(pool.submit([&, t] {
                std::uint64_t v = spin(unlocked, static_cast<std::uint64_t>(t) + 1);
                if (locked > 0) {
                    std::lock_guard<std::mutex> guard(shared);
                    v ^= spin(locked, v);
                }
                return v;
            }));
        }
        std::uint64_t checksum = 0;
        for (auto& r : results) {
            checksum ^= r.get();
        }
        if (checksum == 42) {
            std::puts("");  // keeps the result observable so the work can't be optimized out
        }
    }
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

Options parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--tasks") {
            o.tasks = std::atoi(next());
        } else if (a == "--work") {
            o.work = std::strtoull(next(), nullptr, 10);
        } else if (a == "--lock") {
            o.lock_fraction = std::atof(next());
        } else if (a == "--max-threads") {
            o.max_threads = std::atoi(next());
        } else {
            std::fprintf(stderr, "usage: %s [--tasks N] [--work ITER] [--lock 0..1] [--max-threads N]\n", argv[0]);
            std::exit(a == "--help" ? 0 : 2);
        }
    }
    if (o.tasks < 1 || o.lock_fraction < 0 || o.lock_fraction > 1) {
        std::fprintf(stderr, "tasks must be >= 1 and --lock between 0 and 1\n");
        std::exit(2);
    }
    if (o.max_threads <= 0) {
        o.max_threads = static_cast<int>(taskrt::ThreadPool::default_thread_count());
    }
    return o;
}

}  // namespace

int main(int argc, char** argv) {
    const Options opt = parse(argc, argv);
    std::printf("%d tasks x %llu iterations, %.0f%% of each task under one shared lock\n\n", opt.tasks,
                static_cast<unsigned long long>(opt.work), opt.lock_fraction * 100);
    std::printf("threads   time (ms)   speedup   efficiency   bound\n");

    run(1, opt);  // warm up caches and the CPU clock
    double base = 0;
    for (int n = 1; n <= opt.max_threads; ++n) {
        const double ms = run(n, opt);
        if (n == 1) {
            base = ms;
        }
        const double speedup = base / ms;
        const double bound = opt.lock_fraction > 0 ? std::min(static_cast<double>(n), 1.0 / opt.lock_fraction) : n;
        std::printf("%7d   %9.1f   %6.2fx   %9.0f%%   %4.2fx\n", n, ms, speedup, speedup / n * 100, bound);
    }
    return 0;
}
