#include "taskrt/thread_pool.hpp"

#include <algorithm>

namespace taskrt {

std::size_t ThreadPool::default_thread_count() noexcept {
    const unsigned hw = std::thread::hardware_concurrency();
    return hw == 0 ? 2 : hw;  // hardware_concurrency may return 0 when unknown
}

ThreadPool::ThreadPool(std::size_t threads, std::size_t queue_capacity) : capacity_(queue_capacity) {
    if (threads == 0) {
        throw std::invalid_argument("ThreadPool needs at least one thread");
    }
    workers_.reserve(threads);
    try {
        for (std::size_t i = 0; i < threads; ++i) {
            workers_.emplace_back([this] { worker_loop(); });
        }
    } catch (...) {
        shutdown(ShutdownMode::Cancel);  // don't leak the threads that did start
        throw;
    }
}

ThreadPool::~ThreadPool() { shutdown(ShutdownMode::Drain); }

void ThreadPool::enqueue(UniqueTask task) {
    std::unique_lock<std::mutex> lock(mu_);
    if (capacity_ > 0) {
        // Backpressure: producers wait for room instead of growing the queue without limit.
        has_room_.wait(lock, [this] { return !accepting_ || queue_.size() < capacity_; });
    }
    if (!accepting_) {
        throw PoolClosedError();
    }
    queue_.push_back(std::move(task));
    ++stats_.submitted;
    stats_.peak_queued = std::max(stats_.peak_queued, queue_.size());
    lock.unlock();
    has_work_.notify_one();
}

void ThreadPool::worker_loop() {
    for (;;) {
        UniqueTask task;
        {
            std::unique_lock<std::mutex> lock(mu_);
            has_work_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (queue_.empty()) {
                return;  // stopping and nothing left to run
            }
            task = std::move(queue_.front());
            queue_.pop_front();
            ++active_;
        }
        has_room_.notify_one();

        task();  // exceptions are caught inside the task and stored in its promise

        // Destroy the task (and anything it captured) before reporting completion,
        // so wait_idle() returns only after captured resources are released.
        task = UniqueTask();
        {
            std::lock_guard<std::mutex> lock(mu_);
            --active_;
            ++stats_.completed;
            if (active_ == 0 && queue_.empty()) {
                idle_.notify_all();
            }
        }
    }
}

void ThreadPool::wait_idle() {
    std::unique_lock<std::mutex> lock(mu_);
    idle_.wait(lock, [this] { return queue_.empty() && active_ == 0; });
}

void ThreadPool::shutdown(ShutdownMode mode) {
    std::lock_guard<std::mutex> serial(shutdown_mu_);
    std::deque<UniqueTask> dropped;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (stopping_) {
            return;
        }
        accepting_ = false;
        stopping_ = true;
        if (mode == ShutdownMode::Cancel) {
            stats_.cancelled += queue_.size();
            dropped.swap(queue_);
        }
    }
    has_work_.notify_all();
    has_room_.notify_all();  // wake producers blocked on a full queue so they can fail fast

    for (auto& t : workers_) {
        if (t.joinable()) {
            t.join();
        }
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        idle_.notify_all();
    }
    // `dropped` is destroyed here, outside the lock. Each dropped task's promise is
    // destroyed unfulfilled, so its future reports broken_promise.
}

std::size_t ThreadPool::queued() const {
    std::lock_guard<std::mutex> lock(mu_);
    return queue_.size();
}

std::size_t ThreadPool::running() const {
    std::lock_guard<std::mutex> lock(mu_);
    return active_;
}

PoolStats ThreadPool::stats() const {
    std::lock_guard<std::mutex> lock(mu_);
    PoolStats s = stats_;
    s.failed = failed_.load(std::memory_order_relaxed);
    return s;
}

}  // namespace taskrt
