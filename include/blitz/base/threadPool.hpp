#pragma once

#include "blitz/base/functionRef.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace blitz
{

// Lets a host program stop long-running work. Safe to use from any thread.
class CancellationToken
{
public:
    void cancel() { cancelled.store(true, std::memory_order_relaxed); }

    [[nodiscard]] bool isCancelled() const { return cancelled.load(std::memory_order_relaxed); }

private:
    std::atomic<bool> cancelled = false;
};

// Runs jobs, possibly on other threads. A host program can supply its own.
class Executor
{
public:
    using Job = std::function<void()>;

    virtual ~Executor() = default;

    // How many jobs can run at the same time, not counting the calling thread.
    [[nodiscard]] virtual std::size_t workerCount() const = 0;
    // Must eventually run the job. It may run it before returning.
    virtual void submit(Job job) = 0;
};

// Calls `body(index)` once for every index below `count` and waits for all of them. The calling
// thread helps, so nested calls cannot deadlock. After cancellation, remaining indexes are
// skipped. Returns false if any index was skipped.
bool parallelFor(Executor& executor, std::size_t count, FunctionRef<void(std::size_t)> body,
                 const CancellationToken* cancellation = nullptr);

class ThreadPool final : public Executor
{
public:
    // Zero means one worker for every hardware thread except the caller's.
    explicit ThreadPool(std::size_t workers = 0);
    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;
    // Finishes all submitted jobs first.
    ~ThreadPool() override;

    [[nodiscard]] std::size_t workerCount() const override { return threads.size(); }

    void submit(Job job) override;

private:
    void work();

    std::mutex mutex;
    std::condition_variable jobReady;
    std::deque<Job> jobs;
    bool stopping = false;
    std::vector<std::thread> threads;
};

} // namespace blitz
