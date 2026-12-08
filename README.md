# Multithreaded Task Execution Runtime

[![CI](https://github.com/sslatchi/task-runtime-cpp/actions/workflows/ci.yml/badge.svg)](https://github.com/sslatchi/task-runtime-cpp/actions/workflows/ci.yml)

A C++17 thread pool: a fixed set of worker threads that pull tasks from one shared queue and hand results back through `std::future`. Built with CMake and the standard library only, no third-party dependencies.

```cpp
#include "taskrt/thread_pool.hpp"

taskrt::ThreadPool pool(4);                       // 4 workers

auto sum = pool.submit([](int a, int b) { return a + b; }, 2, 3);
std::cout << sum.get();                           // 5

auto bad = pool.submit([]() -> int { throw std::runtime_error("boom"); });
try { bad.get(); } catch (const std::exception& e) { /* "boom" arrives here */ }

taskrt::parallel_for(pool, 0, 1'000'000, [&](int i) { out[i] = f(in[i]); });
```

## Features

- **Futures for every task.** `submit(f, args...)` returns `std::future<R>` with the result, or the exception the task threw. Arguments are copied or moved in, like `std::thread`, so move-only types such as `std::unique_ptr` work.
- **Move-only tasks.** A small type-erased `UniqueTask` holds each task, because `std::function` can't store a callable that owns a `std::promise`.
- **Backpressure.** Give the pool a queue capacity and `submit()` blocks while the queue is full, instead of letting memory grow without limit.
- **Clean shutdown.** The destructor drains the queue and joins every worker. `shutdown(ShutdownMode::Cancel)` drops queued tasks instead; their futures report `broken_promise`, and running tasks always finish. Producers blocked on a full queue are woken and get `PoolClosedError`.
- **`wait_idle()`** blocks until the queue is empty and no task is running.
- **`parallel_for`** splits an index range into chunks, waits for all of them, and rethrows the first exception after every chunk has finished, so nothing is left running with a dangling reference.
- **Stats:** tasks submitted, completed, failed, cancelled, and the peak queue depth.

## How it works

```
 submit() ──► [ mutex-protected deque of UniqueTask ] ──► worker 1 ─┐
 submit() ──►            │           ▲                ──► worker 2 ─┼─► promise.set_value / set_exception
 submit() ──►   has_work ┘  has_room ┘                ──► worker N ─┘
```

One mutex guards the queue and counters. Three condition variables coordinate the threads:

| Condition variable | Who waits | Who signals |
|---|---|---|
| `has_work_` | idle workers | `submit()`, and `shutdown()` to wake everyone |
| `has_room_` | producers on a full bounded queue | a worker that takes a task, and `shutdown()` |
| `idle_` | `wait_idle()` | the worker that finishes the last task |

Each wait uses a predicate, so spurious wakeups are harmless. Tasks run outside the lock. The worker destroys the finished task before reporting completion, so anything the task captured is released by the time `wait_idle()` returns.

## Build and test

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Sanitizer builds (all run in CI, along with Valgrind):

```bash
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DTASKRT_SANITIZE=thread     # data races
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DTASKRT_SANITIZE=address    # memory errors
valgrind --leak-check=full ./build/taskrt_tests                                 # leaks
```

The 15 tests cover results and exceptions through futures, move-only arguments, 40,000 tasks from 8 producer threads each running exactly once, real concurrency, FIFO order, draining on destruction, cancellation, submit after shutdown, backpressure on a bounded queue, waking blocked producers on shutdown, `wait_idle`, and `parallel_for` coverage and error handling. They use a small built-in harness (`tests/check.hpp`), so there is nothing to download.

## Benchmark

`taskrt_bench` runs CPU-bound tasks on 1 to N threads and reports speedup. `--lock F` makes each task spend a fraction F of its work holding one shared mutex.

```bash
./build/taskrt_bench --tasks 64 --max-threads 8
./build/taskrt_bench --tasks 64 --max-threads 8 --lock 0.2
```

Work under a single lock can't overlap with other work under the same lock. If a fraction *f* of all work holds it, wall time can't drop below *f* × the one-thread time, so speedup is capped at 1/*f* no matter how many threads you add. That is the limit Amdahl's law gives for a serial fraction *f*, and the `bound` column prints min(threads, 1/*f*) next to the measured result.

There is also a small example, `taskrt_count_primes 5000000`, that counts primes with `parallel_for`.

## Layout

```
include/taskrt/thread_pool.hpp   ThreadPool, submit(), parallel_for
include/taskrt/unique_task.hpp   move-only type-erased task
src/thread_pool.cpp              workers, queue, shutdown, stats
tests/                           unit tests and the test harness
bench/                           speedup benchmark
examples/                        prime counter
```

## Use it in another CMake project

```cmake
add_subdirectory(task-runtime-cpp)
target_link_libraries(my_app PRIVATE taskrt::taskrt)
```

## Limits

- One shared queue, no work stealing. That's simple and fair, but with many very short tasks the single mutex becomes the bottleneck; per-worker queues with stealing would scale further.
- A task that blocks on a future from the same pool can deadlock if every worker does the same. Call `parallel_for` and `wait_idle` from outside the pool's own tasks.
