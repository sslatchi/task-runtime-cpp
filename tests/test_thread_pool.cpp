#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "taskrt/thread_pool.hpp"

using namespace std::chrono_literals;
using taskrt::ShutdownMode;
using taskrt::ThreadPool;

namespace {

/// A one-shot gate: wait() blocks until open() is called. (std::latch is C++20.)
class Gate {
public:
    void open() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            open_ = true;
        }
        cv_.notify_all();
    }
    void wait() {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [this] { return open_; });
    }

private:
    std::mutex mu_;
    std::condition_variable cv_;
    bool open_ = false;
};

}  // namespace

TEST(returns_values_through_futures) {
    ThreadPool pool(4);
    auto a = pool.submit([] { return 6 * 7; });
    auto b = pool.submit([](int x, int y) { return x + y; }, 2, 3);
    auto c = pool.submit([](const std::string& s) { return s + "!"; }, std::string("hi"));
    CHECK_EQ(a.get(), 42);
    CHECK_EQ(b.get(), 5);
    CHECK(c.get() == "hi!");
}

TEST(accepts_move_only_arguments_and_callables) {
    ThreadPool pool(2);
    auto p = std::make_unique<int>(9);
    auto f = pool.submit([](std::unique_ptr<int> v) { return *v * 2; }, std::move(p));
    CHECK_EQ(f.get(), 18);

    auto owned = std::make_unique<int>(5);
    auto g = pool.submit([v = std::move(owned)] { return *v + 1; });
    CHECK_EQ(g.get(), 6);
}

TEST(exceptions_reach_the_future_and_the_pool_keeps_working) {
    ThreadPool pool(2);
    auto bad = pool.submit([]() -> int { throw std::runtime_error("boom"); });
    CHECK_THROWS_AS(bad.get(), std::runtime_error);
    auto good = pool.submit([] { return 1; });
    CHECK_EQ(good.get(), 1);
    pool.wait_idle();
    CHECK_EQ(pool.stats().failed, std::size_t{1});
    CHECK_EQ(pool.stats().completed, std::size_t{2});
}

TEST(every_task_runs_exactly_once_with_many_producers) {
    ThreadPool pool(4);
    constexpr int producers = 8;
    constexpr int per_producer = 5000;
    std::atomic<int> runs{0};
    std::vector<std::thread> threads;
    for (int p = 0; p < producers; ++p) {
        threads.emplace_back([&] {
            for (int i = 0; i < per_producer; ++i) {
                pool.submit([&runs] { runs.fetch_add(1, std::memory_order_relaxed); });
            }
        });
    }
    for (auto& t : threads) {
        t.join();
    }
    pool.wait_idle();
    CHECK_EQ(runs.load(), producers * per_producer);
    CHECK_EQ(pool.stats().submitted, std::size_t{producers * per_producer});
}

TEST(tasks_run_on_several_threads_at_once) {
    ThreadPool pool(4);
    std::mutex mu;
    std::set<std::thread::id> ids;
    std::atomic<int> concurrent{0};
    std::atomic<int> peak{0};
    std::vector<std::future<void>> fs;
    for (int i = 0; i < 16; ++i) {
        fs.push_back(pool.submit([&] {
            const int now = concurrent.fetch_add(1) + 1;
            int seen = peak.load();
            while (now > seen && !peak.compare_exchange_weak(seen, now)) {
            }
            {
                std::lock_guard<std::mutex> lock(mu);
                ids.insert(std::this_thread::get_id());
            }
            std::this_thread::sleep_for(20ms);
            concurrent.fetch_sub(1);
        }));
    }
    for (auto& f : fs) {
        f.get();
    }
    CHECK(ids.size() > 1);
    CHECK(peak.load() > 1);
    CHECK(peak.load() <= 4);
}

TEST(tasks_start_in_fifo_order_on_one_thread) {
    ThreadPool pool(1);
    std::vector<int> order;
    for (int i = 0; i < 100; ++i) {
        pool.submit([&order, i] { order.push_back(i); });
    }
    pool.wait_idle();
    std::vector<int> expected(100);
    std::iota(expected.begin(), expected.end(), 0);
    CHECK(order == expected);
}

TEST(destructor_drains_the_queue) {
    std::atomic<int> runs{0};
    {
        ThreadPool pool(2);
        for (int i = 0; i < 200; ++i) {
            pool.submit([&runs] {
                std::this_thread::sleep_for(100us);
                runs.fetch_add(1);
            });
        }
    }  // ~ThreadPool runs every queued task before joining
    CHECK_EQ(runs.load(), 200);
}

TEST(cancel_drops_queued_tasks_and_breaks_their_promises) {
    ThreadPool pool(1);
    Gate started, release;
    auto running = pool.submit([&] {
        started.open();
        release.wait();
        return 1;
    });
    started.wait();  // the only worker is now busy
    auto queued = pool.submit([] { return 2; });

    std::thread stopper([&] { pool.shutdown(ShutdownMode::Cancel); });
    while (pool.queued() != 0) {
        std::this_thread::sleep_for(1ms);  // wait until shutdown has taken the queued task
    }
    release.open();
    stopper.join();

    CHECK_EQ(running.get(), 1);  // a running task always finishes
    bool broken = false;
    try {
        queued.get();
    } catch (const std::future_error& e) {
        broken = e.code() == std::future_errc::broken_promise;
    }
    CHECK(broken);
    CHECK_EQ(pool.stats().cancelled, std::size_t{1});
}

TEST(submit_after_shutdown_throws) {
    ThreadPool pool(2);
    pool.shutdown();
    CHECK_THROWS_AS(pool.submit([] {}), taskrt::PoolClosedError);
    pool.shutdown();  // a second call is harmless
}

TEST(bounded_queue_blocks_producers_until_there_is_room) {
    ThreadPool pool(1, /*queue_capacity=*/1);
    Gate started, release;
    pool.submit([&] {
        started.open();
        release.wait();
    });
    started.wait();
    pool.submit([] {});  // fills the single queue slot

    std::atomic<bool> third_accepted{false};
    std::thread producer([&] {
        pool.submit([] {});  // must wait for room
        third_accepted = true;
    });
    std::this_thread::sleep_for(50ms);
    CHECK(!third_accepted.load());
    CHECK_EQ(pool.queued(), std::size_t{1});

    release.open();
    producer.join();
    CHECK(third_accepted.load());
    pool.wait_idle();
    CHECK_EQ(pool.stats().peak_queued, std::size_t{1});
}

TEST(shutdown_wakes_producers_blocked_on_a_full_queue) {
    ThreadPool pool(1, 1);
    Gate started, release;
    pool.submit([&] {
        started.open();
        release.wait();
    });
    started.wait();
    pool.submit([] {});

    std::atomic<bool> got_closed{false};
    std::thread producer([&] {
        try {
            pool.submit([] {});
        } catch (const taskrt::PoolClosedError&) {
            got_closed = true;
        }
    });
    std::this_thread::sleep_for(20ms);
    std::thread stopper([&] { pool.shutdown(ShutdownMode::Drain); });
    producer.join();
    release.open();
    stopper.join();
    CHECK(got_closed.load());
}

TEST(wait_idle_waits_for_running_tasks) {
    ThreadPool pool(3);
    std::atomic<int> done{0};
    for (int i = 0; i < 9; ++i) {
        pool.submit([&done] {
            std::this_thread::sleep_for(10ms);
            done.fetch_add(1);
        });
    }
    pool.wait_idle();
    CHECK_EQ(done.load(), 9);
    CHECK_EQ(pool.running(), std::size_t{0});
}

TEST(parallel_for_covers_every_index_once) {
    ThreadPool pool(4);
    std::vector<std::atomic<int>> hits(10'007);
    taskrt::parallel_for(pool, std::size_t{0}, hits.size(), [&](std::size_t i) { hits[i].fetch_add(1); });
    for (const auto& h : hits) {
        CHECK_EQ(h.load(), 1);
    }

    std::vector<long long> squares(1000);
    taskrt::parallel_for(pool, 0, 1000, [&](int i) { squares[static_cast<std::size_t>(i)] = 1LL * i * i; }, 7);
    CHECK_EQ(std::accumulate(squares.begin(), squares.end(), 0LL), 332'833'500LL);
}

TEST(parallel_for_rethrows_after_all_chunks_finish) {
    ThreadPool pool(4);
    std::atomic<int> visited{0};
    CHECK_THROWS_AS(taskrt::parallel_for(pool, 0, 1000,
                                         [&](int i) {
                                             visited.fetch_add(1);
                                             if (i == 500) {
                                                 throw std::out_of_range("bad index");
                                             }
                                         }),
                    std::out_of_range);
    pool.wait_idle();
    CHECK(visited.load() >= 501);
}

TEST(rejects_zero_threads) {
    CHECK_THROWS_AS(ThreadPool(0), std::invalid_argument);
}

int main() { return check::run_all(); }
