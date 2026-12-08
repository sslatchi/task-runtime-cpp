#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "taskrt/unique_task.hpp"

namespace taskrt {

/// What happens to tasks still in the queue when the pool shuts down.
enum class ShutdownMode {
    Drain,   ///< run every queued task, then stop
    Cancel,  ///< drop queued tasks; their futures report std::future_errc::broken_promise
};

/// Thrown by submit() once the pool is shutting down.
class PoolClosedError : public std::runtime_error {
public:
    PoolClosedError() : std::runtime_error("taskrt::ThreadPool is shut down") {}
};

struct PoolStats {
    std::size_t submitted = 0;   ///< tasks accepted by submit()
    std::size_t completed = 0;   ///< tasks that finished, successfully or not
    std::size_t failed = 0;      ///< tasks that threw (the exception went to their future)
    std::size_t cancelled = 0;   ///< tasks dropped by ShutdownMode::Cancel
    std::size_t peak_queued = 0; ///< deepest the queue has been
};

/// A fixed set of worker threads pulling tasks from one shared FIFO queue.
///
/// - submit() returns a std::future for the task's result or exception.
/// - With a queue capacity, submit() blocks while the queue is full (backpressure).
/// - The destructor drains the queue and joins every worker.
///
/// Thread-safe: any thread may call submit(), wait_idle(), stats() and shutdown().
/// Don't block inside a task on a future from the same pool when every worker could
/// be doing the same; that can deadlock, as with any fixed-size pool.
class ThreadPool {
public:
    /// @param threads        number of workers; must be at least 1
    /// @param queue_capacity max queued (not yet running) tasks; 0 means unbounded
    explicit ThreadPool(std::size_t threads = default_thread_count(), std::size_t queue_capacity = 0);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;
    ThreadPool(ThreadPool&&) = delete;
    ThreadPool& operator=(ThreadPool&&) = delete;

    /// Queues `f(args...)`. Arguments are copied or moved into the task, like std::thread.
    template <class F, class... Args>
    auto submit(F&& f, Args&&... args)
        -> std::future<std::invoke_result_t<std::decay_t<F>, std::decay_t<Args>...>>;

    /// Blocks until the queue is empty and no task is running.
    void wait_idle();

    /// Stops accepting work. Drain runs what is queued; Cancel drops it. Joins all workers.
    /// Safe to call more than once; later calls do nothing.
    void shutdown(ShutdownMode mode = ShutdownMode::Drain);

    std::size_t thread_count() const noexcept { return workers_.size(); }
    std::size_t queued() const;
    std::size_t running() const;
    PoolStats stats() const;

    static std::size_t default_thread_count() noexcept;

private:
    void enqueue(UniqueTask task);
    void worker_loop();

    mutable std::mutex mu_;
    std::condition_variable has_work_;   // signalled when a task is queued or on shutdown
    std::condition_variable has_room_;   // signalled when a bounded queue frees a slot
    std::condition_variable idle_;       // signalled when the pool goes idle
    std::deque<UniqueTask> queue_;
    std::vector<std::thread> workers_;
    std::size_t capacity_;
    std::size_t active_ = 0;
    bool accepting_ = true;
    bool stopping_ = false;
    PoolStats stats_;
    std::atomic<std::size_t> failed_{0};
    std::mutex shutdown_mu_;  // serializes shutdown() callers
};

// ---------- template implementation ----------

template <class F, class... Args>
auto ThreadPool::submit(F&& f, Args&&... args)
    -> std::future<std::invoke_result_t<std::decay_t<F>, std::decay_t<Args>...>> {
    using R = std::invoke_result_t<std::decay_t<F>, std::decay_t<Args>...>;

    std::promise<R> promise;
    std::future<R> future = promise.get_future();

    UniqueTask task([this, p = std::move(promise), fn = std::forward<F>(f),
                     bound = std::make_tuple(std::forward<Args>(args)...)]() mutable {
        try {
            if constexpr (std::is_void_v<R>) {
                std::apply(fn, std::move(bound));
                p.set_value();
            } else {
                p.set_value(std::apply(fn, std::move(bound)));
            }
        } catch (...) {
            failed_.fetch_add(1, std::memory_order_relaxed);
            p.set_exception(std::current_exception());
        }
    });

    enqueue(std::move(task));
    return future;
}

/// Runs body(i) for every i in [begin, end) on the pool, in chunks of `grain`
/// (0 picks about 4 chunks per thread). Blocks until done and rethrows the first
/// exception a chunk threw. Call it from outside the pool's own tasks.
template <class Index, class Body>
void parallel_for(ThreadPool& pool, Index begin, Index end, Body&& body, Index grain = 0) {
    static_assert(std::is_integral_v<Index>, "parallel_for needs an integer index");
    if (end <= begin) {
        return;
    }
    const Index total = end - begin;
    if (grain <= 0) {
        const auto chunks = static_cast<Index>(pool.thread_count() * 4);
        grain = total / chunks + (total % chunks != 0 ? 1 : 0);
        if (grain < 1) {
            grain = 1;
        }
    }
    std::vector<std::future<void>> parts;
    std::exception_ptr first;
    try {
        for (Index lo = begin; lo < end; lo = (end - lo > grain) ? lo + grain : end) {
            const Index hi = (end - lo > grain) ? lo + grain : end;
            parts.push_back(pool.submit([&body, lo, hi] {
                for (Index i = lo; i < hi; ++i) {
                    body(i);
                }
            }));
        }
    } catch (...) {
        // Submission failed (the pool closed). Chunks already queued still hold a
        // reference to `body`, so wait for them below before rethrowing.
        first = std::current_exception();
    }
    for (auto& part : parts) {
        try {
            part.get();  // wait for every chunk even after one fails
        } catch (...) {
            if (!first) {
                first = std::current_exception();
            }
        }
    }
    if (first) {
        std::rethrow_exception(first);
    }
}

}  // namespace taskrt
